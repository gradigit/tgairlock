#pragma once
#include "test_preflight.hpp"
namespace tg {
// Offline input source, constructed without a ClientManager.
class PilotReplay {
  std::map<Id, Collector::Request> pending;
  Id token = 0;
  bool document = false, photo = false;
  int peer = -3, topic = 4;
  bool automatic = false;
  bool reply = false, react = false;
  // Phase C fixtures: '1' edit, '2' delete, '3' forward, '4' sticker,
  // '5' any reaction (🔥), '7' scheduled send. 0 for the older cases.
  char extra = 0;
  // The newer actions: check the exact request, then wait for 'y'.
  bool newer(Id id, Collector::Request &q) {
    if (!extra)
      return false;
    auto fail = [] { throw std::runtime_error("unexpected request"); };
    switch (q->get_id()) {
    case api::editMessageText::ID: {
      auto &e = static_cast<api::editMessageText &>(*q);
      if (extra != '1' || e.chat_id_ != -3 || e.message_id_ != 17 ||
          static_cast<api::inputMessageText &>(*e.input_message_content_)
                  .text_->text_ != "QA edit")
        fail();
      break;
    }
    case api::deleteMessages::ID: {
      auto &d = static_cast<api::deleteMessages &>(*q);
      if (extra != '2' || d.chat_id_ != -3 || !d.revoke_ ||
          d.message_ids_ != std::vector<api::int53>{17})
        fail();
      break;
    }
    case api::forwardMessages::ID: {
      auto &f = static_cast<api::forwardMessages &>(*q);
      if (extra != '3' || f.chat_id_ != -3 || f.from_chat_id_ != -3 ||
          f.message_ids_ != std::vector<api::int53>{17} || f.send_copy_)
        fail();
      break;
    }
    case api::addMessageReaction::ID: {
      auto &r = static_cast<api::addMessageReaction &>(*q);
      if (extra != '5' || r.message_id_ != 17 ||
          static_cast<api::reactionTypeEmoji &>(*r.reaction_type_).emoji_ !=
              "🔥")
        fail();
      break;
    }
    case api::sendMessage::ID: {
      auto &m = static_cast<api::sendMessage &>(*q);
      auto &body = *m.input_message_content_;
      if (extra == '4') {
        if (body.get_id() != api::inputMessageSticker::ID ||
            static_cast<api::inputFileRemote &>(
                *static_cast<api::inputMessageSticker &>(body)
                     .sticker_->sticker_)
                    .id_ != "CAACfixture")
          fail();
      } else if (extra == '7') {
        if (!m.options_->scheduling_state_ ||
            body.get_id() != api::inputMessageText::ID)
          fail();
      } else
        fail();
      break;
    }
    default:
      return false; // a pre-send check request
    }
    if (token)
      fail();
    token = id;
    return true;
  }
  void answerNewer(Pilot &pilot) {
    Collector::Result result;
    if (extra == '2' || extra == '5')
      result = api::make_object<api::ok>();
    else {
      auto m = api::make_object<api::message>();
      m->chat_id_ = -3;
      m->id_ = extra == '1' ? 17 : extra == '7' ? 6000 : extra == '4' ? 803 : 802;
      m->is_outgoing_ = true;
      m->topic_id_ = api::make_object<api::messageTopicForum>(4);
      if (extra == '7')
        m->scheduling_state_ =
            api::make_object<api::messageSchedulingStateSendAtDate>(2000000000,
                                                                    0);
      if (extra == '3') {
        auto list = api::make_object<api::messages>();
        list->messages_.push_back(std::move(m));
        result = std::move(list);
      } else
        result = std::move(m);
    }
    pilot.receive(std::exchange(token, 0), result);
  }

public:
  void submit(Id id, Collector::Request q) {
    if (newer(id, q))
      return;
    if (q->get_id() == api::addMessageReaction::ID) {
      auto &r = static_cast<api::addMessageReaction &>(*q);
      if (token || !react || r.chat_id_ != -3 ||
          r.message_id_ != (automatic ? 27 : 17) || r.is_big_ ||
          r.update_recent_reactions_ || !r.reaction_type_ ||
          r.reaction_type_->get_id() != api::reactionTypeEmoji::ID ||
          static_cast<api::reactionTypeEmoji &>(*r.reaction_type_).emoji_ !=
              "👍")
        throw std::runtime_error("unexpected reaction");
      token = id;
    } else if (q->get_id() == api::sendMessage::ID) {
      auto &m = static_cast<api::sendMessage &>(*q);
      if (token || react || m.chat_id_ != peer || !m.topic_id_ ||
          m.topic_id_->get_id() != api::messageTopicForum::ID ||
          static_cast<api::messageTopicForum &>(*m.topic_id_).forum_topic_id_ !=
              topic ||
          !m.input_message_content_ || m.options_->paid_message_star_count_ ||
          m.options_->allow_paid_broadcast_)
        throw std::runtime_error("unexpected handoff");
      auto &body = *m.input_message_content_;
      if (photo || document) {
        const api::InputFile *file = nullptr;
        const api::formattedText *caption = nullptr;
        if (photo && body.get_id() == api::inputMessagePhoto::ID) {
          auto &image = static_cast<api::inputMessagePhoto &>(body);
          if (image.photo_ && image.photo_->width_ == 1 &&
              image.photo_->height_ == 1)
            file = image.photo_->photo_.get();
          caption = image.caption_.get();
        } else if (document && body.get_id() == api::inputMessageDocument::ID) {
          auto &doc = static_cast<api::inputMessageDocument &>(body);
          if (doc.document_)
            file = doc.document_->document_.get();
          caption = doc.caption_.get();
        }
        if (!file || file->get_id() != api::inputFileLocal::ID || !caption ||
            caption->text_ != "QA sample" || m.reply_to_)
          throw std::runtime_error("unexpected attachment");
        token = id;
        return;
      }
      if (body.get_id() != api::inputMessageText::ID ||
          static_cast<api::inputMessageText &>(body).text_->text_ !=
              (automatic ? (reply ? "Received." : "Available.") : "QA sample"))
        throw std::runtime_error("unexpected content");
      auto &entities =
          static_cast<api::inputMessageText &>(*m.input_message_content_)
              .text_->entities_;
      if (reply) {
        if (!m.reply_to_ ||
            m.reply_to_->get_id() != api::inputMessageReplyToMessage::ID ||
            static_cast<api::inputMessageReplyToMessage &>(*m.reply_to_)
                    .message_id_ != (automatic ? 27 : 17) ||
            (automatic
                 ? !entities.empty()
                 : (entities.size() != 1 || entities.front()->offset_ != 0 ||
                    entities.front()->length_ != 2 ||
                    entities.front()->type_->get_id() !=
                        api::textEntityTypeBold::ID)))
          throw std::runtime_error("incorrect reply");
      } else if (m.reply_to_ || !entities.empty())
        throw std::runtime_error("unexpected reply");
      token = id;
    } else
      pending.emplace(id, std::move(q));
  }
  bool step(Pilot &pilot, char cmd) {
    if (cmd == 'y' && extra) {
      if (!token)
        return false;
      answerNewer(pilot);
      extra = 0;
      return true;
    }
    if (std::string_view("123457").find(cmd) != std::string_view::npos) {
      if (pending.empty())
        return false;
      extra = cmd;
      Op op = cmd == '1'   ? Op::edit
              : cmd == '2' ? Op::remove
              : cmd == '3' ? Op::forward
              : cmd == '5' ? Op::react
                           : Op::send;
      Task t{{1, 1, Kind::group, 3, 4, 1}, 1, op, op == Op::send ? Id(0) : 17};
      auto fixture = testPreflight(t, History::unixSeconds());
      fixture.target->is_outgoing_ = cmd == '1' || cmd == '2';
      fixture.properties->can_be_edited_ = true;
      fixture.properties->can_be_deleted_for_all_users_ = true;
      fixture.properties->can_be_forwarded_ = true;
      fixture.chat->permissions_->can_send_other_messages_ = true;
      fixture.reactions->top_reactions_.push_back(
          api::make_object<api::availableReaction>(
              api::make_object<api::reactionTypeEmoji>("🔥"), false));
      while (!pending.empty()) {
        auto node = pending.extract(std::prev(pending.end()));
        auto result = fixtureResponse(*node.mapped(), fixture);
        pilot.receive(node.key(), result);
      }
      return true;
    }
    if (cmd == 'y') {
      if (!token)
        return false;
      if (react) {
        Collector::Result result = api::make_object<api::ok>();
        return pilot.receive(std::exchange(token, 0), result);
      }
      auto m = api::make_object<api::message>();
      m->chat_id_ = peer;
      m->id_ = 801;
      m->is_outgoing_ = true;
      m->topic_id_ = api::make_object<api::messageTopicForum>(topic);
      Collector::Result result = std::move(m);
      return pilot.receive(std::exchange(token, 0), result);
    }
    if (pending.empty())
      return false;
    peer = cmd == 'K' ? -8 : -3;
    topic = cmd == 'J' ? 5 : 4;
    automatic = std::string_view("XYZB").find(cmd) != std::string_view::npos;
    photo = cmd == 'i' || cmd == 'j';
    document = cmd == 'o' || cmd == 'q';
    reply = cmd == 'Y' || cmd == 'r' || cmd == 'm';
    react = cmd == 'X' || cmd == 'B' || cmd == 'a' || cmd == 'b' ||
            cmd == 'c' || cmd == 'f';
    auto fixture = testPreflight({{1, 1, Kind::group, 3, 4, 1},
                                  1,
                                  react   ? Op::react
                                  : reply ? Op::reply
                                          : Op::send,
                                  automatic          ? Id(27)
                                  : (reply || react) ? Id(17)
                                                     : Id(0)},
                                 History::unixSeconds());
    fixture.chat->id_ = peer;
    fixture.topic->chat_id_ = peer;
    fixture.topic->forum_topic_id_ = topic;
    if (automatic) {
      static_cast<api::messageText &>(*fixture.target->content_).text_->text_ =
          react   ? "/like"
          : reply ? "/ack"
                  : "/status";
      if (cmd == 'B')
        fixture.target->sender_id_ =
            api::make_object<api::messageSenderUser>(43);
    }
    if (photo || document) {
      fixture.chat->permissions_->can_send_photos_ = cmd == 'i' || cmd == 'q';
      fixture.chat->permissions_->can_send_documents_ =
          cmd == 'o' || cmd == 'j';
    }
    if (cmd == 'b')
      fixture.reactions->top_reactions_.front()->needs_premium_ = true;
    if (cmd == 'c')
      fixture.reactions->top_reactions_.front()->type_ =
          api::make_object<api::reactionTypePaid>();
    if (cmd == 'f')
      fixture.chat->permissions_->can_react_to_messages_ = false;
    if (cmd == 'm')
      static_cast<api::messageText &>(*fixture.target->content_).text_->text_ =
          "changed";
    if (cmd == 'p')
      fixture.details->outgoing_paid_message_star_count_ = 1;
    while (!pending.empty()) {
      auto node = pending.extract(std::prev(pending.end()));
      auto result = fixtureResponse(*node.mapped(), fixture);
      pilot.receive(node.key(), result);
    }
    return true;
  }
};
} // namespace tg
