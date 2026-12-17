#pragma once
#include "collector.hpp"
#include "delivery.hpp"
namespace tg {
// Serialize poll, receive, policy and stop on the account loop.
// Submit queues requests only. Never receive inline from a submission.
class AccountDelivery {
public:
  struct Time {
    Id unixSeconds, grantSeconds, continuousMs;
  };
  using Clock = std::function<Time()>;

private:
  Id client;
  Clock clock;
  Collector collector;
  struct Check {
    Outbox *box;
    Task task;
    Id expires, grantStart;
  };
  std::optional<Check> check;
  Delivery worker;
  static Id grantTime(const Task &task, Time t) {
    return task.id > INT64_MAX ? t.unixSeconds : t.grantSeconds;
  }
  Preflight take(const Task &task) {
    auto now = clock();
    auto grant = grantTime(task, now);
    if (!check || task != check->task || grant < check->grantStart ||
        grant >= check->expires)
      return {};
    return collector.take(task, now.continuousMs);
  }

public:
  AccountDelivery(Id client, Id account, std::string staging, Clock time,
                  Delivery::Submit submit)
      : client(client), clock(std::move(time)),
        collector(client, account, submit),
        worker(account, std::move(staging), std::move(submit),
               [this](const Task &t) { return take(t); }) {}
  // One pre-send check runs per account at a time.
  bool busy() const { return check.has_value(); }
  bool creates(Id ticket) const { return worker.creates(ticket); }
  bool begin(Outbox &box, const Task &t, Id expires) {
    auto now = clock();
    auto grant = grantTime(t, now);
    if (!client || check || !grant || grant >= expires ||
        !collector.begin(t, now.unixSeconds, now.continuousMs))
      return false;
    check = Check{&box, t, expires, grant};
    return true;
  }
  Status dispatch(Outbox &box, const Action &a) {
    if (!check || check->box != &box || check->task != a.task)
      return {State::failed};
    return worker.submit(box, a, clock().unixSeconds);
  }
  void poll() {
    auto now = clock();
    worker.expire(now.unixSeconds);
    if (!check)
      return;
    auto &c = *check;
    auto grant = grantTime(c.task, now);
    collector.poll(now.continuousMs);
    if (grant < c.grantStart || grant >= c.expires ||
        !c.box->isChecking(c.task))
      collector.invalidate();
    if (collector.collecting())
      return;
    c.box->resume(c.task, grant, collector.ready());
    collector.invalidate();
    check.reset();
  }
  bool receive(Id from, Id ticket, Collector::Result &o) {
    if (!client || from != client)
      return false;
    poll();
    auto handled = collector.receive(from, ticket, o, clock().continuousMs);
    poll();
    return handled || (o && worker.receive(ticket, *o));
  }
  void closed() {
    collector.invalidate();
    poll();
    worker.closed();
    client = 0;
  }
};
} // namespace tg
