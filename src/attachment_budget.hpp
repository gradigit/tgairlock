#pragma once
#include <atomic>
#include <cstddef>
#include <utility>

namespace tg {
// A process-wide allowance for one class of retained attachment bytes.
// No allocation or blocking on the text-only path.
template <std::size_t Capacity> class AttachmentReservation {
  inline static std::atomic_size_t used{};
  std::size_t held = 0;

public:
  static constexpr std::size_t limit = Capacity;
  AttachmentReservation() = default;
  AttachmentReservation(const AttachmentReservation &) = delete;
  AttachmentReservation &operator=(const AttachmentReservation &) = delete;
  AttachmentReservation(AttachmentReservation &&other) noexcept
      : held(std::exchange(other.held, 0)) {}
  ~AttachmentReservation() {
    if (held)
      used.fetch_sub(held, std::memory_order_relaxed);
  }
  bool acquire(std::size_t bytes) noexcept {
    if (held)
      return false;
    if (!bytes)
      return true;
    auto n = used.load(std::memory_order_relaxed);
    while (bytes <= Capacity - n) {
      if (used.compare_exchange_weak(n, n + bytes, std::memory_order_relaxed)) {
        held = bytes;
        return true;
      }
    }
    return false;
  }
};
using StagedBytes = AttachmentReservation<64 * 1024 * 1024>;
using QueuedBytes = AttachmentReservation<128 * 1024 * 1024>;
} // namespace tg
