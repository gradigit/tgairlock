#pragma once
#include "policy.hpp"
#include <mutex>
#include <vector>

namespace tg {
// One instance per account/principal/peer/topic. M0 reservations are volatile.
// Caller serializes policy changes with dispatch. Only ready submissions may
// reach the transport. A failed transport must not silently release a
// reservation.
class Ledger {
  const Scope identity;
  std::mutex lock;
  struct Reservation {
    Id task;
    Id reaction_target;
  };
  std::vector<Reservation> spent;

public:
  explicit Ledger(Scope scope) : identity(scope) {}
  [[nodiscard]] Decision reserve(const Rules &current, const Action &action,
                                 const Evidence &trusted, Id now) {
    std::lock_guard guard(lock);
    auto scope = current.scope;
    scope.revision = identity.revision;
    if (scope != identity)
      return Decision::deny;
    auto result = decide(current, action, trusted, now);
    if (result != Decision::ready || action.task.op == Op::read)
      return result;
    const auto &task = action.task;
    const Id target = task.op == Op::react ? task.target : 0;
    for (const auto &entry : spent)
      if (entry.task == task.id || (target && entry.reaction_target == target))
        return Decision::deny;
    // One insertion commits both the instruction and the event dedup key.
    spent.push_back({task.id, target});
    return Decision::ready;
  }
};
} // namespace tg
