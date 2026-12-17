#pragma once
#include "policy.hpp"
#include <functional>
#include <map>
#include <memory>
#include <mutex>
#include <vector>
struct sqlite3;
namespace tg {
enum class State {
  unavailable = 0,
  conflict = 1,
  instruction = 2,
  confirmation = 3,
  cancelled = 4,
  expired = 5,
  dispatching = 6,
  unknown = 7,
  sent = 8,
  failed = 9,
  pending = 10,
  checking = 11,
};
struct Status {
  State state{};
  Id receipt{};
  bool operator==(const Status &) const = default;
};
std::string fingerprint(const Action &);
// Serialize policy replacement, emergency stop and submission through a single
// worker. The transport must return after handoff and never call back inline.
class Outbox {
public:
  using Transport = std::function<Status(const Action &)>;
  using BeginCheck = std::function<bool(const Task &, Id expires)>;
  enum class Store { standard, newPilot, existingPilot };
  Outbox(const char *path, Rules, Transport, BeginCheck = {},
         bool coordinator = false, Store = Store::standard,
         std::string_view pilotOwner = {});
  // Account loop only. The queued action never returns to the agent.
  void invalidateSource(Scope, Id message);
  bool isChecking(const Task &);
  Status resume(const Task &, Id now, bool verified);
  ~Outbox();
  Outbox(const Outbox &) = delete;
  Outbox &operator=(const Outbox &) = delete;
  // Worker only. Sender allowlist and incoming metadata must never come from an
  // agent.
  struct Incoming {
    Scope scope;
    Id message, sender, created;
    bool outgoing;
    std::string_view body;
  };
  Status automate(const Incoming &, Id allowedSender, Id unixSeconds);
  Status propose(Action, Id now);
  Status inspect(Scope, Id, Id now, bool cancel = false);
  // Trusted interfaces only. Owner must identify the exact proposal displayed.
  Status authorize(const Action &, Id now, bool confirm);
  // Only a trusted transport update can resolve a pending or uncertain handoff.
  bool uncertain(Scope, Id action, Id expectedTemporary);
  bool reconcile(Scope, Id action, Id expectedTemporary, Status final);
  struct HistoryEntry {
    Id sequence, time;
    std::string action;
    Status status;
  };
  std::vector<HistoryEntry> pilotHistory();
  // Action ID of a delivered action whose receipt is `message`, if any.
  std::optional<std::string> actionForReceipt(Id message);
  struct Review {
    std::shared_ptr<const Action> action;
    std::string fingerprint, fileHash;
    State stage;
    Id remaining;
  };
  std::vector<Review> reviews(Id now);
  void sweep(Id now);
  bool paused();
  void stop();
  // Owner-only: lift a stop. Refused while a global revocation is pending.
  bool resumeSending();
  // Only the account pilot's first outbox coordinates multi-file revocation.
  void beginRevocation();
  bool revocationPending();
  void finishRevocation();
  Rules current();
  bool replace(const Rules &next);

private:
  struct Proposal {
    std::shared_ptr<const Action> action;
    std::string fingerprint, fileHash;
    Evidence evidence;
    Id expires;
  };
  std::mutex mutex;
  Rules rules;
  sqlite3 *db = nullptr;
  sqlite3 *quota = nullptr;
  void openQuota(const char *);
  bool reserveQuota(Id message, Id now);
  Transport dispatch;
  BeginCheck beginCheck;
  std::shared_ptr<const Action> checking;
  Id checkExpiry = 0;
  Status prepare(std::shared_ptr<const Action>, Id expires);
  std::map<Id, Proposal> waiting;
  bool stopped = false;
  const bool coordinator;
  const std::string ownerBinding;
  bool revoking = false;
  void stopLocked(bool revoke);
  Status submit(const Action &);
  Status lookup(Id, std::string_view digest = {});
  void transition(Id, State, Status);
  void expire(Id);
};
} // namespace tg
