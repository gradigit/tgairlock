#pragma once
#include "ipc.hpp"
#include "owner_key.hpp"
#include "telemetry.hpp"
#include <list>
#include <mutex>
#include <thread>
#include <vector>
namespace owner::server {
using namespace std;
using Clock = uint64_t (*)();
using Responder = string (*)(string, Verifier *);
inline void check(bool ok) {
  if (!ok)
    throw runtime_error("owner connection unavailable");
}
// Slots. A connection that has not yet proved the owner key ("opening")
// must never keep the owner out: anything running as the owner's user can
// connect, so it could otherwise hold every slot by never answering.
// - Opened connections have their own limit; openings cannot take them.
// - Each process may hold four openings. Past the opening limit one is
//   closed to make room: from the process holding the most, at random among
//   equals, so a slow owner (waiting for Touch ID) is rarely the one.
// A same-user agent starting many processes can still delay the owner; a
// separate agent user cannot connect here at all (the UID check).
inline constexpr unsigned openedLimit = 16, openingLimit = 16,
                          openingsPerProcess = 4;
struct Opening {
  int fd;
  pid_t pid;
};
inline mutex slots;
inline list<Opening> openings;
inline unsigned opened = 0;

inline size_t openingsOf(pid_t pid) {
  return size_t(count_if(openings.begin(), openings.end(),
                         [&](auto &o) { return o.pid == pid; }));
}
// Caller holds `slots`. Shutting down (not closing) wakes the session's
// blocked read; the session closes its own descriptor under the lock, so
// the number can never be reused by another connection meanwhile.
inline void evictOpening() {
  size_t most = 0;
  for (auto &o : openings)
    most = max(most, openingsOf(o.pid));
  vector<list<Opening>::iterator> busiest;
  for (auto it = openings.begin(); it != openings.end(); ++it)
    if (openingsOf(it->pid) == most)
      busiest.push_back(it);
  if (busiest.empty())
    return;
  uint32_t pick;
  platform::randomBytes(&pick, sizeof pick);
  auto it = busiest[pick % busiest.size()];
  telemetry::Event("owner_evicted").num("pid", it->pid).num("held", most);
  shutdown(it->fd, SHUT_RDWR);
  openings.erase(it);
}
inline void ownerSession(int fd, string key, Clock now, Responder respond) {
  bool counted = false; // holds an opened slot
  pid_t pid = 0;
  platform::peerPid(fd, pid);
  auto start = std::chrono::steady_clock::now();
  uint64_t commands = 0;
  string ended = "not_opened";
  try {
    // An unauthenticated connection holds a slot only while the owner can
    // plausibly be answering a Touch ID prompt; then the idle limit applies.
    timeval opening{20, 0}, timeout{65, 0}, output{3, 0};
    check(!setsockopt(fd, SOL_SOCKET, SO_RCVTIMEO, &opening, sizeof opening) &&
          !setsockopt(fd, SOL_SOCKET, SO_SNDTIMEO, &output, sizeof output));
    owner::Verifier verifier(key);
    auto nonce = verifier.challenge(now());
    check(ipc::sendFrame(fd, nonce));
    auto proof = ipc::frame(fd, owner::signatureHexLimit);
    check(proof && verifier.verify("open", *proof, now()));
    {
      lock_guard g(slots);
      auto it = find_if(openings.begin(), openings.end(),
                        [&](auto &o) { return o.fd == fd; });
      check(it != openings.end() && opened < openedLimit); // evicted or full
      openings.erase(it);
      ++opened;
      counted = true;
    }
    ended = "closed";
    ++telemetry::ownerSessions;
    telemetry::Event("owner_opened")
        .num("pid", pid)
        .num("ms", telemetry::since(start));
    check(!setsockopt(fd, SOL_SOCKET, SO_RCVTIMEO, &timeout, sizeof timeout));
    for (;;) {
      // Room for a multi-chat roster change (about 40 bytes per chat).
      auto line = ipc::frame(fd, 65536);
      if (!line)
        break;
      auto response = respond(*line, &verifier);
      ++commands;
      if (!ipc::sendFrame(fd, response, 2 * ipc::limit)) {
        ended = "reply_not_delivered";
        break;
      }
    }
  } catch (...) {
    if (counted)
      ended = "error";
  }
  if (counted)
    --telemetry::ownerSessions;
  telemetry::Event("owner_closed")
      .num("pid", pid)
      .num("commands", commands)
      .num("seconds", telemetry::since(start) / 1000)
      .str("how", ended);
  {
    lock_guard g(slots);
    if (counted)
      --opened;
    else
      erase_if(openings, [&](auto &o) { return o.fd == fd; });
    close(fd);
  }
}
// `owner` is the only UID allowed on the owner channel. It defaults to the
// worker UID; a separate-user deployment may name the human operator.
inline void listenOwner(int fd, string key, Clock now, Responder respond,
                        uid_t owner = geteuid()) {
  for (;;) {
    auto peer = accept(fd, nullptr, nullptr);
    if (peer < 0) {
      if (errno == EINTR)
        continue;
      _exit(1);
    }
    pid_t pid = 0;
    if (!ipc::peerIs(peer, owner) || !platform::peerPid(peer, pid)) {
      close(peer);
      continue;
    }
    {
      lock_guard g(slots);
      if (openingsOf(pid) >= openingsPerProcess) {
        telemetry::Event("owner_refused").num("pid", pid).str("why", "per_process_limit");
        close(peer);
        continue;
      }
      if (openings.size() >= openingLimit)
        evictOpening();
      openings.push_back({peer, pid});
    }
    try {
      thread(ownerSession, peer, key, now, respond).detach();
    } catch (...) {
      lock_guard g(slots);
      erase_if(openings, [&](auto &o) { return o.fd == peer; });
      close(peer);
    }
  }
}
} // namespace owner::server
