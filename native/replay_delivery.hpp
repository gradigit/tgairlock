#pragma once
#include "account_delivery.hpp"
#include "test_preflight.hpp"
namespace tg {
// Only linked to the offline integration test. No TDLib client or network.
class ReplayDelivery {
  Id token = 0;
  int sending = 0;
  AccountDelivery::Time now{1, 1, 100};
  std::map<Id, Collector::Request> queue;
  Preflight fixture;
  AccountDelivery worker;

public:
  ReplayDelivery()
      : worker(
            1, 1, "", [this] { return now; },
            [this](Id id, Delivery::Request q) {
              namespace api = td::td_api;
              if (q->get_id() != api::sendMessage::ID) {
                queue.emplace(id, std::move(q));
                return;
              }
              auto &m = static_cast<const api::sendMessage &>(*q);
              bool reply = fixture.task.op == Op::reply;
              if (bool(m.reply_to_) != reply ||
                  (reply &&
                   (m.reply_to_->get_id() !=
                        api::inputMessageReplyToMessage::ID ||
                    static_cast<const api::inputMessageReplyToMessage &>(
                        *m.reply_to_)
                            .message_id_ != 17)) ||
                  m.chat_id_ != -3 || !m.topic_id_ ||
                  m.topic_id_->get_id() != api::messageTopicForum::ID ||
                  static_cast<const api::messageTopicForum &>(*m.topic_id_)
                          .forum_topic_id_ != 4 ||
                  m.input_message_content_->get_id() !=
                      api::inputMessageText::ID ||
                  static_cast<const api::inputMessageText &>(
                      *m.input_message_content_)
                          .text_->text_ != "QA sample")
                throw std::runtime_error("Unexpected request");
              token = id;
              sending = m.options_->sending_id_;
            }) {}
  bool begin(Outbox &box, const Task &t, Id expires, Id grant) {
    if (t.upload || t.id != 101 ||
        (t.op != Op::send && !(t.op == Op::reply && t.target == 17)))
      return false;
    now.grantSeconds = grant;
    if (!worker.begin(box, t, expires))
      return false;
    fixture = testPreflight(t, now.unixSeconds);
    if (t.op == Op::reply)
      static_cast<api::messageText &>(*fixture.target->content_).text_->text_ =
          "테스트 update";
    return true;
  }
  Status submit(Outbox &box, const Action &a) {
    return worker.dispatch(box, a);
  }
  bool step(char op) {
    namespace api = td::td_api;
    if (op == 'k' || op == 'x' || op == 'z') {
      if (queue.empty())
        return false;
      if (op == 'x')
        now.grantSeconds += 301;
      if (op == 'z')
        now.continuousMs += 1000;
      while (!queue.empty()) {
        auto node = queue.extract(std::prev(queue.end()));
        auto result = fixtureResponse(*node.mapped(), fixture);
        worker.receive(1, node.key(), result);
      }
      return true;
    }
    if (!token)
      return false;
    auto m = api::make_object<api::message>();
    m->is_outgoing_ = true;
    m->chat_id_ = -3;
    m->topic_id_ = api::make_object<api::messageTopicForum>(4);
    m->id_ = 701;
    if (op == 'p') {
      m->sending_state_ =
          api::make_object<api::messageSendingStatePending>(sending);
      Collector::Result response = std::move(m);
      return worker.receive(1, token, response);
    }
    if (op == 'w') {
      now.unixSeconds = 122;
      worker.poll();
      return true;
    }
    Collector::Result response;
    if (op == 'f')
      response = api::make_object<api::updateMessageSendFailed>(
          std::move(m), 701, api::make_object<api::error>(400, "fixture"));
    else {
      m->id_ = 801;
      response =
          api::make_object<api::updateMessageSendSucceeded>(std::move(m), 701);
    }
    return worker.receive(1, 0, response);
  }
};
} // namespace tg
