#pragma once
#include "dispatch.hpp"
#include "preflight.hpp"
#include "shutdown.hpp"
#include <chrono>
#include <memory>

namespace tg {
// One instance per authenticated TDLib client. The account event loop
// serializes submission and receive. Keep the participating outboxes alive
// through client shutdown. Never call receive inline from a submission.
class Delivery {
public:
  using Request = td::td_api::object_ptr<td::td_api::Function>;
  using Submit = std::function<void(Id, Request)>;
  using Inspect = std::function<Preflight(const Task &)>;

private:
  struct Flight {
    Outbox *box;
    Task task;
    Id deadline;
    std::unique_ptr<Dispatch> payload;
    std::int64_t temporary = 0;
    bool timedOut = false;
    bool scheduled = false; // the new message is a scheduled one
    bool creates = true;    // send, reply or forward (a new message)
  };
  Id account, serial = 0;
  std::string root;
  Submit send;
  Inspect inspect;
  std::map<Id, Flight> flights;
  static constexpr Id base = Id{1} << 61;
  static bool matches(const Task &t, const td::td_api::message &m,
                      bool scheduled = false) {
    namespace api = td::td_api;
    auto &s = t.scope;
    auto chat = api::int53(s.peer) * (s.kind == Kind::group ? -1 : 1);
    if (!m.is_outgoing_ || m.chat_id_ != chat || !m.id_ ||
        bool(m.scheduling_state_) != scheduled)
      return false;
    if (!m.topic_id_)
      return !s.topic;
    return s.topic && m.topic_id_->get_id() == api::messageTopicForum::ID &&
           static_cast<const api::messageTopicForum &>(*m.topic_id_)
                   .forum_topic_id_ == int(s.topic);
  }
  bool finish(Id token, Status status) {
    auto &f = flights.at(token);
    bool applied = f.box->reconcile(f.task.scope, f.task.id, token, status);
    flights.erase(token);
    return applied;
  }

public:
  Delivery(Id authenticated, std::string staging, Submit submit, Inspect check)
      : account(authenticated), root(std::move(staging)),
        send(std::move(submit)), inspect(std::move(check)) {
    StagedFile::recover(root);
  }
  Status submit(Outbox &box, const Action &a, Id now) {
    namespace api = td::td_api;
    if (!now || now > INT64_MAX - 120 || !account ||
        a.task.scope.account != account || flights.size() >= 32 ||
        serial >= INT32_MAX || !send || !inspect)
      return {State::failed};
    const auto started = std::chrono::steady_clock::now();
    std::unique_ptr<Dispatch> payload;
    try {
      payload = std::make_unique<Dispatch>(a, fingerprint(a), root);
      auto check = inspect(a.task);
      if (!check.permits(a, now))
        return {State::failed};
      // An edit of a photo, file or other media message changes its caption
      // (edits never carry a file, so nothing is staged twice).
      if (a.task.op == Op::edit && check.target && check.target->content_ &&
          check.target->content_->get_id() != td::td_api::messageText::ID)
        payload = std::make_unique<Dispatch>(a, fingerprint(a), root, true);
      payload->verifyAttachment(root, a);
      if (Shutdown::stopping() ||
          std::chrono::steady_clock::now() - started >= std::chrono::seconds(1))
        return {State::failed};
    } catch (...) {
      return {State::failed};
    }
    auto token = base + (++serial);
    bool creates = payload->createsMessage();
    if (creates)
      payload->setSendingId(int(serial));
    auto &flight =
        flights
            .emplace(token, Flight{&box, a.task, now + 120, std::move(payload)})
            .first->second;
    flight.scheduled = a.scheduleAt != 0;
    flight.creates = creates;
    try {
      send(token, std::move(flight.payload->request));
    } catch (...) {
      flight.timedOut = true;
      return {State::unknown, token};
    }
    return {State::pending, token};
  }
  void expire(Id now) {
    for (auto &[token, f] : flights)
      if (!f.timedOut && now >= f.deadline) {
        f.box->uncertain(f.task.scope, f.task.id, token);
        f.timedOut = true;
      }
  }
  // A timeout never releases staged bytes or authorizes another submission.
  // Only call this after the TDLib client has stopped accessing local files.
  void closed() {
    expire(UINT64_MAX);
    flights.clear();
    account = 0;
  }
  bool receive(Id token, const td::td_api::Object &object) {
    namespace api = td::td_api;
    if (token) {
      auto it = flights.find(token);
      if (it == flights.end() || it->second.temporary)
        return false;
      auto &f = it->second;
      if (object.get_id() == api::error::ID) {
        auto code = static_cast<const api::error &>(object).code_;
        if (code >= 400 && code < 500 && code != 408)
          return finish(token, {State::failed});
        f.box->uncertain(f.task.scope, f.task.id, token);
        f.timedOut = true;
        return true;
      }
      // Reactions and deletions answer ok; the receipt is the target.
      if (f.task.op == Op::react || f.task.op == Op::remove)
        return object.get_id() == api::ok::ID &&
               finish(token, {State::sent, f.task.target});
      // An edit answers with the edited message itself.
      if (f.task.op == Op::edit) {
        if (object.get_id() != api::message::ID)
          return false;
        auto &m = static_cast<const api::message &>(object);
        return matches(f.task, m) && Id(m.id_) == f.task.target &&
               !m.sending_state_ &&
               finish(token, {State::sent, f.task.target});
      }
      // A forward answers with a list holding the one new message.
      const api::message *found = nullptr;
      if (object.get_id() == api::messages::ID && f.task.op == Op::forward) {
        auto &list = static_cast<const api::messages &>(object).messages_;
        if (list.size() != 1 || !list.front())
          return false;
        found = list.front().get();
      } else if (object.get_id() == api::message::ID &&
                 f.task.op != Op::forward)
        found = static_cast<const api::message *>(&object);
      if (!found)
        return false;
      auto &m = *found;
      if (!matches(f.task, m, f.scheduled))
        return false;
      if (!m.sending_state_)
        return m.id_ > 0 && finish(token, {State::sent, Id(m.id_)});
      if (m.sending_state_->get_id() != api::messageSendingStatePending::ID ||
          static_cast<const api::messageSendingStatePending &>(
              *m.sending_state_)
                  .sending_id_ != int(token - base))
        return false;
      for (auto &[id, other] : flights)
        if (other.temporary == m.id_ && matches(other.task, m, other.scheduled))
          return false;
      f.temporary = m.id_;
      return true;
    }
    const api::message *m = nullptr;
    api::int53 old = 0;
    Status status;
    if (object.get_id() == api::updateMessageSendSucceeded::ID) {
      auto &u = static_cast<const api::updateMessageSendSucceeded &>(object);
      m = u.message_.get();
      old = u.old_message_id_;
      if (!m || m->sending_state_ || m->id_ <= 0)
        return false;
      status = {State::sent, Id(m->id_)};
    } else if (object.get_id() == api::updateMessageSendFailed::ID) {
      auto &u = static_cast<const api::updateMessageSendFailed &>(object);
      m = u.message_.get();
      old = u.old_message_id_;
      if (!m || !u.error_)
        return false;
      status = {State::failed};
    } else
      return false;
    if (!old)
      return false;
    for (auto &[id, f] : flights)
      if (f.temporary == old && matches(f.task, *m, f.scheduled))
        return finish(id, status);
    return false;
  }
  // Whether the request sent with this ticket makes a new message (the
  // agent-sent ledger records only those).
  bool creates(Id token) const {
    auto it = flights.find(token);
    return it != flights.end() && it->second.creates;
  }
};
} // namespace tg
