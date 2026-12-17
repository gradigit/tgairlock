#pragma once
#include <atomic>
#include <cerrno>
#include <chrono>
#include <csignal>
#include <fcntl.h>
#include <stdexcept>
#include <thread>
#include <unistd.h>

namespace tg {
// Process lifetime. Install only after the foreground login prompts.
// A stalled TDLib receive, delivery lock or destructor must not prevent exit.
class Shutdown {
  inline static std::atomic<bool> requested{};
  inline static std::atomic<int> notify{-1};
  static_assert(std::atomic<bool>::is_always_lock_free &&
                std::atomic<int>::is_always_lock_free);
  bool started = false;

  static void request(int) noexcept {
    if (requested.exchange(true))
      return;
    // A single writer puts one byte into an otherwise empty pipe. Never
    // acquire locks, call TDLib or reset the timeout on repeated signals.
    const int saved = errno;
    while (write(notify.load(), "x", 1) != 1)
      if (errno != EINTR)
        _exit(1);
    errno = saved;
  }
  static void watchdog(int fd) {
    char byte;
    ssize_t n;
    do {
      n = read(fd, &byte, 1);
    } while (n < 0 && errno == EINTR);
    if (n == 1)
      std::this_thread::sleep_for(std::chrono::seconds(10));
    // Keep staging and the ledger intact for normal crash recovery.
    _exit(1);
  }

public:
  static void install() {
    if (notify.load() >= 0)
      return;
    int fds[2];
    if (pipe(fds) || fcntl(fds[0], F_SETFD, FD_CLOEXEC) ||
        fcntl(fds[1], F_SETFD, FD_CLOEXEC))
      throw std::runtime_error("cannot initialize shutdown watchdog");
    std::thread(watchdog, fds[0]).detach();
    notify.store(fds[1]);
    if (std::signal(SIGINT, request) == SIG_ERR ||
        std::signal(SIGTERM, request) == SIG_ERR)
      throw std::runtime_error("cannot install shutdown handlers");
  }
  static bool stopping() { return requested.load(); }
  bool begin() {
    if (!stopping() || started)
      return false;
    started = true;
    return true;
  }
};
} // namespace tg
