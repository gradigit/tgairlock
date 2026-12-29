#pragma once
#include "ipc.hpp"
#include "owner_key.hpp"
#include <atomic>
#include <thread>
namespace owner::server {
using namespace std;
using Clock = uint64_t (*)();
using Responder = string (*)(string, Verifier *);
inline void check(bool ok) {
  if (!ok)
    throw runtime_error("owner connection unavailable");
}
inline atomic<unsigned> ownerPeers{};
inline void ownerSession(int fd, string key, Clock now, Responder respond) {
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
    check(!setsockopt(fd, SOL_SOCKET, SO_RCVTIMEO, &timeout, sizeof timeout));
    for (;;) {
      // Room for a multi-chat roster change (about 40 bytes per chat).
      auto line = ipc::frame(fd, 65536);
      if (!line)
        break;
      auto response = respond(*line, &verifier);
      if (!ipc::sendFrame(fd, response, 2 * ipc::limit))
        break;
    }
  } catch (...) {
  }
  close(fd);
  --ownerPeers;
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
    if (!ipc::peerIs(peer, owner) || ownerPeers >= 16) {
      close(peer);
      continue;
    }
    ++ownerPeers;
    try {
      thread(ownerSession, peer, key, now, respond).detach();
    } catch (...) {
      close(peer);
      --ownerPeers;
    }
  }
}
} // namespace owner::server
