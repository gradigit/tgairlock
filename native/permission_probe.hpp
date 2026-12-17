#pragma once
#include "collector.hpp"
#include "feed.hpp"

namespace tg {
// Explicit operator diagnostic. Never construct a Delivery or grant any rights.
// Only metadata queries can reach the client. Results stay off the MCP socket.
class PermissionProbe {
  Action sample;
  Collector collector;
  bool started = false, finished = false;
  bool visible(const Feed &feed, Id ms) const {
    if (!feed.fresh(ms))
      return false;
    for (auto &e : feed.scopes())
      if (e.rules.scope == sample.task.scope && feed.visible(e))
        return true;
    return false;
  }

public:
  PermissionProbe(Id client, Scope scope, Collector::Submit send)
      : sample{{scope, 1, Op::send, 0, false}, "probe", {}, {}},
        collector(client, scope.account,
                  [send = std::move(send)](Id id, Collector::Request q) {
                    switch (q->get_id()) {
                    case api::getAuthorizationState::ID:
                    case api::getMe::ID:
                    case api::getChat::ID:
                    case api::getUser::ID:
                    case api::canSendMessageToUser::ID:
                    case api::getBasicGroup::ID:
                    case api::getSupergroup::ID:
                    case api::getSupergroupFullInfo::ID:
                    case api::getForumTopic::ID:
                      send(id, std::move(q));
                      return;
                    default:
                      throw std::runtime_error(
                          "unsupported diagnostic request");
                    }
                  }) {}
  bool receive(Id client, Id ticket, Collector::Result &object,
               const Feed &feed, Id ms) {
    if (!started || finished)
      return false;
    if (!visible(feed, ms))
      collector.invalidate();
    return collector.receive(client, ticket, object, ms);
  }
  std::optional<bool> poll(const Feed &feed, Id now, Id ms) {
    if (finished)
      return {};
    if (!started) {
      if (!visible(feed, ms))
        return {};
      started = true;
      if (!collector.begin(sample.task, now, ms)) {
        finished = true;
        return false;
      }
    }
    if (!visible(feed, ms))
      collector.invalidate();
    collector.poll(ms);
    if (collector.collecting())
      return {};
    finished = true;
    return collector.take(sample.task, ms).permits(sample, now);
  }
};
} // namespace tg
