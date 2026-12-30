#include "worker_peer.hpp"
#include <csignal>
#include <iostream>
#include <thread>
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
    return 1;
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
  if (openChannel() != ipc::Connection::ready)
    return 1;
  bool ready = false;
  ipc::ReplyLine reply;
  std::string s;
  char buffer[16384];
  for (;;) {
    auto n = read(STDIN_FILENO, buffer, sizeof buffer);
    if (n < 0 && errno == EINTR)
      continue;
    if (n < 0)
      return 1;
    if (!n)
      break;
    std::string_view input(buffer, n);
    while (!input.empty()) {
      auto newline = input.find(char(10));
      auto piece = input.substr(0, newline);
      if (s.size() + piece.size() > ipc::limit)
        return 1;
      s += piece;
      if (newline == input.npos)
        break;
      input.remove_prefix(newline + 1);
      if (s.empty())
        continue;
      // Restore protocol state only. Never replay an in-flight tool call.
      if (ready && !ipc::idleChannel(fd)) {
        int attempts = 0;
        for (;;) {
          auto state = openChannel();
          if (state == ipc::Connection::ready)
            break;
          if (state == ipc::Connection::rejected || ++attempts >= 50)
            return 1;
          std::this_thread::sleep_for(std::chrono::milliseconds(50));
        }
        std::string hello =
            R"({"jsonrpc":"2.0","id":0,"method":"initialize","params":{"protocolVersion":"2025-11-25","capabilities":{},"clientInfo":{"name":"bridge","version":"1"}}})";
        std::string ack =
            R"({"jsonrpc":"2.0","method":"notifications/initialized"})";
        if (!ipc::sendFrame(fd, hello) || !ipc::frame(fd) ||
            !ipc::sendFrame(fd, ack) || ipc::frame(fd) != "+ready")
          return 1;
      }
      if (!ipc::sendFrame(fd, s))
        return 1;
      s.clear();
      auto output = reply.read(fd);
      if (output.empty())
        return 1;
      if (output == "+ready\n")
        ready = true;
      else if (output != "-\n") {
        while (!output.empty()) {
          auto sent = write(STDOUT_FILENO, output.data(), output.size());
          if (sent < 0 && errno == EINTR)
            continue;
          if (sent <= 0)
            return 1;
          output.remove_prefix(sent);
        }
      }
    }
  }
  close(fd);
  return s.empty() ? 0 : 1;
}
