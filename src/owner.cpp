#include "owner_key.hpp"
#include <filesystem>
#include <iostream>
#include <simdjson.h>
#include <spawn.h>
#include <sys/wait.h>
#include <unistd.h>
using namespace std;
namespace {
struct Session {
  pid_t child;
  FILE *in, *out;
  ~Session() {
    if (out)
      fclose(out);
    if (in)
      fclose(in);
    while (waitpid(child, nullptr, 0) < 0 && errno == EINTR) {
    }
  }
  void send(const string &value) {
    if (fprintf(out, "%s\n", value.c_str()) < 0 || fflush(out))
      throw runtime_error("write");
  }
  string receive() {
    size_t size = 0;
    char *data = nullptr;
    auto length = ::getline(&data, &size, in);
    unique_ptr<char, decltype(&free)> buffer(data, free);
    if (length <= 0 || data[length - 1] != '\n')
      throw runtime_error("read");
    return string(data, length - 1);
  }
};
void review(Session &session) {
  if (session.receive() != "ready")
    throw runtime_error("startup");
  auto key = owner::signingKey();
  session.send(owner::encodePublic(key.get()));
  session.send("list");
  cout << "Simulation only. Enter list, preview ID OFFSET, instruct ID, "
          "confirm ID, reject ID, "
          "policy CHAT REV MODES, stop or quit.\n";
  for (;;) {
    auto line = session.receive();
    simdjson::dom::parser parser;
    auto snapshot = parser.parse(line).value();
    // Render controls and non-ASCII bytes literally to prevent terminal
    // spoofing.
    for (unsigned char c : line) {
      if (c >= 32 && c < 127)
        cout << c;
      else
        cout << "\\x" << "0123456789abcdef"[c >> 4]
             << "0123456789abcdef"[c & 15];
    }
    cout << endl;
    string cmd;
    if (!getline(cin, cmd) || cmd == "quit")
      return;
    if (cmd == "list" ||
        (cmd.starts_with("preview ") && cmd.size() <= 100 &&
         cmd.find_first_not_of("0123456789abcdef ", 8) == cmd.npos)) {
      session.send(cmd);
      continue;
    }
    bool valid = cmd == "stop";
    auto items = snapshot["items"].get_array().value();
    for (auto item : items) {
      string id(item["id"].get_string().value());
      valid |= cmd == "reject " + id ||
               cmd == string(item["stage"].get_string().value()) + " " + id;
    }
    auto policies = snapshot["policies"].get_array().value();
    for (auto p : policies) {
      string prefix = "policy " + string(p["id"].get_string().value()) + " " +
                      to_string(p["revision"].get_uint64().value()) + " ";
      valid |= cmd.starts_with(prefix) && cmd.size() == prefix.size() + 5 &&
               cmd.find_first_not_of("01234", prefix.size()) == cmd.npos;
    }
    if (!valid) {
      cout << "Invalid or stale command\n";
      session.send("list");
      continue;
    }
    cout << "Type yes to sign " << cmd << endl;
    string answer;
    if (!getline(cin, answer))
      return;
    if (answer != "yes") {
      session.send("list");
      continue;
    }
    auto sig =
        owner::sign(key.get(), snapshot["nonce"].get_string().value(), cmd);
    session.send(sig + ":" + cmd);
  }
}
} // namespace
int main(int argc, char **argv) try {
  if (argc != 3 || string_view(argv[1]) != "--simulation") {
    cerr << "Usage: tg-owner --simulation /private/directory/service.sock\n";
    return 2;
  }
#ifndef TG_OWNER_SOFTWARE_TEST
  for (int fd = 0; fd < 3; ++fd)
    if (!isatty(fd))
      return 2;
#endif
  signal(SIGPIPE, SIG_IGN);
  auto exe = filesystem::canonical(argv[0]).parent_path() / "tgairlockd";
  int requests[2], responses[2];
  if (pipe(requests) || pipe(responses))
    return 1;
  pid_t child;
  posix_spawnattr_t attr;
  posix_spawn_file_actions_t actions;
  // Only stdin, stdout and stderr reach the worker.
#ifdef __APPLE__
  if (posix_spawnattr_init(&attr) ||
      posix_spawnattr_setflags(&attr, POSIX_SPAWN_CLOEXEC_DEFAULT) ||
      posix_spawn_file_actions_init(&actions) ||
      posix_spawn_file_actions_adddup2(&actions, requests[0], 0) ||
      posix_spawn_file_actions_adddup2(&actions, responses[1], 1) ||
      posix_spawn_file_actions_addinherit_np(&actions, 2))
    return 1;
#else
  if (posix_spawnattr_init(&attr) || posix_spawn_file_actions_init(&actions) ||
      posix_spawn_file_actions_adddup2(&actions, requests[0], 0) ||
      posix_spawn_file_actions_adddup2(&actions, responses[1], 1) ||
      posix_spawn_file_actions_addclosefrom_np(&actions, 3))
    return 1;
#endif
  char mode[] = "--signed-simulation";
  char *args[] = {argv[0], mode, argv[2], nullptr}, *env[] = {nullptr};
  int error = posix_spawn(&child, exe.c_str(), &actions, &attr, args, env);
  posix_spawn_file_actions_destroy(&actions);
  posix_spawnattr_destroy(&attr);
  if (error)
    return 1;
  close(requests[0]);
  close(responses[1]);
  Session session{child, fdopen(responses[0], "r"), fdopen(requests[1], "w")};
  if (!session.in || !session.out)
    _exit(1);
  review(session);
  return 0;
} catch (...) {
  cerr
      << "Owner session failed. Check socket directory and key availability.\n";
  return 1;
}
