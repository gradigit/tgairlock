#pragma once
#include "preflight.hpp"
#include <functional>
#include <map>
#include <stdexcept>
namespace tg {
// One collector per client, driven on the account event loop. The caller
// supplies an already policy-checked task and a continuous millisecond clock.
// Submit queues requests only. Never wait for network I/O under the outbox
// lock.
class Collector {
public:
  using Request = api::object_ptr<api::Function>;
  using Result = api::object_ptr<api::Object>;
  using Submit = std::function<void(Id, Request)>;

private:
  enum class Step {
    auth,
    me,
    chat,
    peer,
    direct,
    basic,
    group,
    details,
    topic,
    target,
    properties,
    reactions
  };
  static constexpr Id base = Id(1) << 60;
  Id serial = base, started = 0, client, account;
  Submit send;
  Preflight p;
  std::map<Id, Step> pending;
  bool active = false;
  void issue(Step step, Request q) {
    if (serial >= base + INT32_MAX)
      throw std::runtime_error("preflight ticket exhaustion");
    pending.emplace(++serial, step);
    send(serial, std::move(q));
  }
  template <class T> static bool read(Result &o, api::object_ptr<T> &out) {
    if (o->get_id() != T::ID)
      return false;
    out = api::move_object_as<T>(std::move(o));
    return true;
  }
  api::int53 chatId() const {
    auto &s = p.task.scope;
    return s.kind == Kind::user ? api::int53(s.peer) : -api::int53(s.peer);
  }
  bool expand() {
    auto &s = p.task.scope;
    auto &c = *p.chat;
    if (!c.type_ || c.id_ != chatId() || c.has_protected_content_ ||
        c.message_auto_delete_time_ || c.block_list_ || c.is_marked_as_spam_)
      return false;
    if (s.kind == Kind::user) {
      if (c.type_->get_id() != api::chatTypePrivate::ID ||
          static_cast<api::chatTypePrivate &>(*c.type_).user_id_ != c.id_)
        return false;
      issue(Step::peer, api::make_object<api::getUser>(c.id_));
      issue(Step::direct,
            api::make_object<api::canSendMessageToUser>(c.id_, false));
    } else if (c.type_->get_id() == api::chatTypeSupergroup::ID) {
      auto &g = static_cast<api::chatTypeSupergroup &>(*c.type_);
      if (g.is_channel_ || g.supergroup_id_ <= 0)
        return false;
      issue(Step::group,
            api::make_object<api::getSupergroup>(g.supergroup_id_));
      issue(Step::details,
            api::make_object<api::getSupergroupFullInfo>(g.supergroup_id_));
      if (s.topic)
        issue(Step::topic,
              api::make_object<api::getForumTopic>(c.id_, int(s.topic)));
    } else if (c.type_->get_id() == api::chatTypeBasicGroup::ID && !s.topic) {
      auto g = static_cast<api::chatTypeBasicGroup &>(*c.type_).basic_group_id_;
      if (g <= 0)
        return false;
      issue(Step::basic, api::make_object<api::getBasicGroup>(g));
    } else
      return false;
    return true;
  }
  Id source() const {
    return p.task.id > INT64_MAX ? p.task.id & Id(INT64_MAX) : p.task.target;
  }
  // The chat the target message is in: a forward's source, otherwise this.
  api::int53 targetChat() const {
    return p.task.op == Op::forward ? p.sourceChat() : chatId();
  }
  bool advance() {
    if (!pending.empty())
      return true;
    if (!p.destination())
      return false;
    if (source() && !p.target)
      issue(Step::target,
            api::make_object<api::getMessage>(targetChat(), source()));
    return true;
  }
  bool accept(Step step, Result &o) {
    switch (step) {
    case Step::auth:
      if (o->get_id() != api::authorizationStateReady::ID)
        return false;
      issue(Step::me, api::make_object<api::getMe>());
      return true;
    case Step::me:
      if (!read(o, p.me) || p.me->id_ <= 0 || Id(p.me->id_) != account ||
          !p.me->type_ || p.me->type_->get_id() != api::userTypeRegular::ID)
        return false;
      issue(Step::chat, api::make_object<api::getChat>(chatId()));
      return true;
    case Step::chat:
      return read(o, p.chat) && expand();
    case Step::peer:
      return read(o, p.peer);
    case Step::direct:
      if (o->get_id() != api::canSendMessageToUserResultOk::ID)
        return false;
      p.direct =
          api::move_object_as<api::canSendMessageToUserResultOk>(std::move(o));
      return true;
    case Step::basic:
      return read(o, p.basic);
    case Step::group:
      return read(o, p.group);
    case Step::details:
      return read(o, p.details);
    case Step::topic:
      if (o->get_id() != api::forumTopic::ID)
        return false;
      p.topic = std::move(static_cast<api::forumTopic &>(*o).info_);
      return bool(p.topic);
    case Step::target:
      if (!read(o, p.target) || p.target->chat_id_ != targetChat() ||
          p.target->id_ <= 0 || Id(p.target->id_) != source() ||
          !Projection::eligible(p.task.op == Op::forward ? p.task.source
                                                         : p.task.scope,
                                targetChat(), *p.target))
        return false;
      issue(Step::properties, api::make_object<api::getMessageProperties>(
                                  targetChat(), source()));
      if (p.task.op == Op::react)
        issue(Step::reactions,
              api::make_object<api::getMessageAvailableReactions>(chatId(),
                                                                  source(), 8));
      return true;
    case Step::properties:
      return read(o, p.properties);
    case Step::reactions:
      return read(o, p.reactions);
    }
    return false;
  }

public:
  Collector(Id client, Id account, Submit submit)
      : client(client), account(account), send(std::move(submit)) {}
  Collector(const Collector &) = delete;
  void invalidate() {
    pending.clear();
    active = false;
    p = Preflight{};
  }
  void poll(Id ms) {
    if (active && (ms < started || ms - started >= 1000))
      invalidate();
  }
  bool begin(const Task &t, Id now, Id ms) {
    poll(ms);
    auto &s = t.scope;
    if (active || !client || !account || s.account != account || !s.principal ||
        !s.revision || !s.peer || s.peer > INT64_MAX || s.topic > INT32_MAX ||
        !now || !t.id || t.target > INT64_MAX ||
        (s.kind != Kind::group && (s.kind != Kind::user || s.peer == account ||
                                   s.peer == 777000 || s.topic)) ||
        (t.op != Op::send && t.op != Op::reply && t.op != Op::react &&
         t.op != Op::edit && t.op != Op::remove && t.op != Op::forward) ||
        ((t.op == Op::send) != (t.target == 0)) ||
        ((t.op == Op::forward) !=
         (t.source.account == account && t.source.peer &&
          t.source.peer <= INT64_MAX && t.source.topic <= INT32_MAX)))
      return false;
    p.task = t;
    p.observed = now;
    started = ms;
    active = true;
    try {
      issue(Step::auth, api::make_object<api::getAuthorizationState>());
    } catch (...) {
      invalidate();
      return false;
    }
    return true;
  }
  // Unknown tickets remain available to the reader or delivery queue.
  bool receive(Id from, Id ticket, Result &object, Id ms) {
    if (from != client)
      return false;
    poll(ms);
    if (!ticket) {
      invalidate();
      return false;
    }
    auto item = pending.extract(ticket);
    if (!item)
      return false;
    try {
      if (!object || !accept(item.mapped(), object) || !advance())
        invalidate();
    } catch (...) {
      invalidate();
    }
    return true;
  }
  bool collecting() const { return active && !pending.empty(); }
  bool ready() const { return active && pending.empty(); }
  Preflight take(const Task &t, Id ms) {
    poll(ms);
    Preflight result;
    if (ready() && p.task == t)
      result = std::move(p);
    invalidate();
    return result;
  }
};
} // namespace tg
