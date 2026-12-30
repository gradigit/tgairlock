#include "worker_peer.hpp"
#include <csignal>
#include <ctime>
#include <iostream>
#include <thread>
// MCP clients keep a server's stderr in their own logs (Claude Code: its
// MCP log for "tgk"), so every exit and reconnect says why, with the time.
static void note(const char *what) {
  char when[32];
  auto t = time(nullptr);
  std::tm tm{};
  gmtime_r(&t, &tm);
  strftime(when, sizeof when, "%Y-%m-%dT%H:%M:%SZ", &tm);
  std::cerr << when << " tgk-mcp: " << what << std::endl;
}
static int fail(const char *why) {
  note(why);
  return 1;
}
int main(int argc, char **argv) {
  uid_t service = geteuid();
  std::string_view digest;
  if (argc >= 4 && std::string_view(argv[argc - 2]) == "--worker-cdhash") {
    digest = argv[argc - 1];
    if (!ipc::canPinBuild || !ipc::validHash(digest))
      return 2;
    argc -= 2;
  }
  if (argc == 4 && std::string_view(argv[2]) == "--service-uid") {
    auto uid = ipc::parseUid(argv[3]);
    if (!uid)
      return 2;
    service = *uid;
  } else if (argc != 2)
    return 2;
  signal(SIGPIPE, SIG_IGN);
  auto addr = ipc::address(argv[1]);
  if (!addr)
    return fail("invalid socket path");
  int fd = -1;
  auto openChannel = [&] {
    if (fd >= 0)
      close(fd);
    fd = socket(AF_UNIX, SOCK_STREAM, 0);
    // Above the worker's longest on-demand query (media download, 60 s).
    timeval timeout{75, 0};
    if (fd < 0 ||
        setsockopt(fd, SOL_SOCKET, SO_RCVTIMEO, &timeout, sizeof timeout) ||
        setsockopt(fd, SOL_SOCKET, SO_SNDTIMEO, &timeout, sizeof timeout))
      return ipc::Connection::rejected;
    return ipc::connectWorker(fd, *addr, service, digest);
  };
  if (auto state = openChannel(); state != ipc::Connection::ready)
    return fail(state == ipc::Connection::rejected
                    ? "the worker refused this connection (wrong user, build or socket)"
                    : "the worker is not running or not reachable");
  bool ready = false;
  ipc::ReplyLine reply;
  std::string s;
  char buffer[16384];
  for (;;) {
    auto n = read(STDIN_FILENO, buffer, sizeof buffer);
    if (n < 0 && errno == EINTR)
      continue;
    if (n < 0)
      return fail("reading the client's input failed");
    if (!n)
      break;
    std::string_view input(buffer, n);
    while (!input.empty()) {
      auto newline = input.find(char(10));
      auto piece = input.substr(0, newline);
      if (s.size() + piece.size() > ipc::limit)
        return fail("a request was larger than 1 MiB");
      s += piece;
      if (newline == input.npos)
        break;
      input.remove_prefix(newline + 1);
      if (s.empty())
        continue;
      // Restore protocol state only. Never replay an in-flight tool call.
      if (ready && !ipc::idleChannel(fd)) {
        note("the worker connection closed (worker restarted?); reconnecting");
        int attempts = 0;
        for (;;) {
          auto state = openChannel();
          if (state == ipc::Connection::ready)
            break;
          if (state == ipc::Connection::rejected)
            return fail("reconnect refused by the worker");
          if (++attempts >= 50)
            return fail("the worker did not come back within 2.5 s");
          std::this_thread::sleep_for(std::chrono::milliseconds(50));
        }
        std::string hello =
            R"({"jsonrpc":"2.0","id":0,"method":"initialize","params":{"protocolVersion":"2025-11-25","capabilities":{},"clientInfo":{"name":"bridge","version":"1"}}})";
        std::string ack =
            R"({"jsonrpc":"2.0","method":"notifications/initialized"})";
        if (!ipc::sendFrame(fd, hello) || !ipc::frame(fd) ||
            !ipc::sendFrame(fd, ack) || ipc::frame(fd) != "+ready")
          return fail("the worker did not accept the restored session");
        note("reconnected");
      }
      if (!ipc::sendFrame(fd, s))
        return fail("sending a request to the worker failed");
      s.clear();
      auto output = reply.read(fd);
      if (output.empty())
        return fail("no reply from the worker (timeout after 75 s, or it "
                    "closed the connection)");
      if (output == "+ready\n")
        ready = true;
      else if (output != "-\n") {
        while (!output.empty()) {
          auto sent = write(STDOUT_FILENO, output.data(), output.size());
          if (sent < 0 && errno == EINTR)
            continue;
          if (sent <= 0)
            return fail("writing to the client failed");
          output.remove_prefix(sent);
        }
      }
    }
  }
  close(fd);
  return s.empty() ? 0 : 1;
}
