// Owner channel slots: a process running as the owner's user cannot keep
// the owner out by opening connections and never proving the key.
#include "fixtures.hpp"
#include "owner_server.hpp"
#include <csignal>
#include <sys/un.h>
#include <sys/wait.h>
#include <vector>
using namespace std;
namespace {
string socketPath;
uint64_t seconds() { return uint64_t(time(nullptr)); }
string echo(string line, owner::Verifier *) { return "ok " + line; }
int dial() {
  int fd = socket(AF_UNIX, SOCK_STREAM, 0);
  sockaddr_un a{};
  a.sun_family = AF_UNIX;
  strcpy(a.sun_path, socketPath.c_str());
  CHECK(fd >= 0 && connect(fd, (sockaddr *)&a, sizeof a) == 0);
  timeval t{5, 0};
  setsockopt(fd, SOL_SOCKET, SO_RCVTIMEO, &t, sizeof t);
  return fd;
}
// The nonce, or nothing when the worker closed the connection unopened.
optional<string> greet(int fd) { return ipc::frame(fd, 64); }
bool closed(int fd) {
  char c;
  return recv(fd, &c, 1, 0) == 0;
}
// Holders exit when the test process ends, even when a check aborts it.
int lifeline[2];
// A separate process holding `n` openings until the test ends.
pid_t holder(int n) {
  int ready[2];
  CHECK(pipe(ready) == 0);
  pid_t pid = fork();
  CHECK(pid >= 0);
  if (pid == 0) {
    close(ready[0]);
    close(lifeline[1]); // only the test process keeps it open
    vector<int> fds;
    for (int i = 0; i < n; ++i) {
      fds.push_back(dial());
      if (!greet(fds.back()))
        _exit(1);
    }
    char ok = 1;
    if (write(ready[1], &ok, 1) != 1)
      _exit(1);
    char c;
    while (read(lifeline[0], &c, 1) != 0) {
    }
    _exit(0);
  }
  close(ready[1]);
  char ok = 0;
  CHECK(read(ready[0], &ok, 1) == 1 && ok == 1);
  close(ready[0]);
  return pid;
}
} // namespace
int main() {
  alarm(30); // never hang
  CHECK(pipe(lifeline) == 0);
  char dir[] = TG_TMP "/owner-slots-XXXXXX";
  CHECK(mkdtemp(dir));
  socketPath = string(dir) + "/s.owner";
  int listener = socket(AF_UNIX, SOCK_STREAM, 0);
  sockaddr_un a{};
  a.sun_family = AF_UNIX;
  strcpy(a.sun_path, socketPath.c_str());
  CHECK(::bind(listener, (sockaddr *)&a, sizeof a) == 0 &&
        listen(listener, 64) == 0);
  auto key = owner::signingKey();
  thread(owner::server::listenOwner, listener,
         owner::encodePublic(key.get()), seconds, echo, geteuid())
      .detach();

  // One process holds at most four openings at once.
  vector<int> mine;
  vector<string> nonces;
  for (int i = 0; i < 4; ++i) {
    mine.push_back(dial());
    auto n = greet(mine.back());
    CHECK(n);
    nonces.push_back(*n);
  }
  int fifth = dial();
  CHECK(!greet(fifth));
  close(fifth);

  // Proving the key moves a connection out of the openings: it works and
  // frees an opening for this process.
  string proof = owner::sign(key.get(), nonces[3], "open");
  CHECK(ipc::sendFrame(mine[3], proof));
  string line = "list";
  CHECK(ipc::sendFrame(mine[3], line));
  auto reply = ipc::frame(mine[3]);
  CHECK(reply && *reply == "ok list");
  int again = dial();
  CHECK(greet(again));

  // Other processes fill the remaining openings (4 here, 12 there); one
  // more closes an opening of a process holding four, never the opened
  // connection. Here only this process's one fresh opening can tell.
  vector<pid_t> holders{holder(4), holder(4), holder(4)};
  holders.push_back(holder(1));
  line = "still";
  CHECK(ipc::sendFrame(mine[3], line));
  reply = ipc::frame(mine[3]);
  CHECK(reply && *reply == "ok still");
  // The owner's app (a fresh process) gets in despite the flood. The
  // Security framework is not safe after fork, so this process signs the
  // nonce the child relays.
  int relay[2]; // frames need sockets
  CHECK(socketpair(AF_UNIX, SOCK_STREAM, 0, relay) == 0);
  pid_t app = fork();
  CHECK(app >= 0);
  if (app == 0) {
    close(lifeline[1]);
    int owner = dial();
    auto n = greet(owner);
    if (!n)
      _exit(1);
    if (!ipc::sendFrame(relay[1], *n))
      _exit(2);
    auto signed_ = ipc::frame(relay[1]);
    string list = "list";
    if (!signed_ || !ipc::sendFrame(owner, *signed_) ||
        !ipc::sendFrame(owner, list))
      _exit(3);
    auto answer = ipc::frame(owner);
    _exit(answer && *answer == "ok list" ? 0 : 4);
  }
  auto relayed = ipc::frame(relay[0], 64);
  CHECK(relayed);
  proof = owner::sign(key.get(), *relayed, "open");
  CHECK(ipc::sendFrame(relay[0], proof));
  int status = 0;
  CHECK(waitpid(app, &status, 0) == app && WIFEXITED(status) &&
        WEXITSTATUS(status) == 0);

  for (auto pid : holders) {
    kill(pid, SIGKILL);
    waitpid(pid, nullptr, 0);
  }
  unlink(socketPath.c_str());
  rmdir(dir);
  cout << "Owner channel openings: per-process limit, eviction when full, opened "
          "sessions kept, owner admitted under a flood passed"
       << endl;
}
