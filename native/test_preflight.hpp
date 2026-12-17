#pragma once
#include "preflight.hpp"
namespace tg {
// Synthetic results only. No client or network.
inline Preflight testPreflight(Task task, Id now) {
  using namespace api;
  Preflight p;
  p.task = task;
  p.observed = now;
  p.me = make_object<user>();
  p.me->id_ = 1;
  p.me->type_ = make_object<userTypeRegular>();
  p.chat = make_object<chat>();
  p.chat->id_ = -3;
  p.chat->type_ = make_object<chatTypeSupergroup>(7, false);
  p.chat->permissions_ = make_object<chatPermissions>();
  p.chat->permissions_->can_send_basic_messages_ = true;
  p.chat->permissions_->can_send_photos_ = task.photo;
  p.chat->permissions_->can_send_documents_ = true;
  p.chat->permissions_->can_react_to_messages_ = true;
  p.group = make_object<supergroup>();
  p.group->id_ = 7;
  p.group->is_forum_ = true;
  p.group->status_ = make_object<chatMemberStatusMember>();
  p.details = make_object<supergroupFullInfo>();
  p.topic = make_object<forumTopicInfo>();
  p.topic->chat_id_ = -3;
  p.topic->forum_topic_id_ = 4;
  p.target = make_object<message>();
  p.target->id_ = task.target;
  p.target->chat_id_ = -3;
  p.target->topic_id_ = make_object<messageTopicForum>(4);
  p.target->can_be_saved_ = true;
  p.target->date_ = now;
  p.target->sender_id_ = make_object<messageSenderUser>(42);
  auto body = make_object<messageText>();
  body->text_ = make_object<formattedText>();
  body->text_->text_ = task.id > INT64_MAX ? "/like" : "original";
  p.target->content_ = std::move(body);
  p.properties = make_object<messageProperties>();
  p.properties->can_be_replied_ = true;
  p.reactions = make_object<availableReactions>();
  p.reactions->top_reactions_.push_back(make_object<availableReaction>(
      make_object<reactionTypeEmoji>("👍"), false));
  return p;
}
} // namespace tg

#include "collector.hpp"
namespace tg {
inline Collector::Result fixtureResponse(api::Function &q, Preflight &fixture) {
  using namespace api;
  auto &t = fixture.task;
  Collector::Result o;
  switch (q.get_id()) {
  case getAuthorizationState::ID:
    o = make_object<authorizationStateReady>();
    break;
  case getMe::ID:
    o = std::move(fixture.me);
    break;
  case getChat::ID:
    if (!fixture.chat ||
        static_cast<getChat &>(q).chat_id_ != fixture.chat->id_)
      return {};
    o = std::move(fixture.chat);
    break;
  case getSupergroup::ID:
    if (static_cast<getSupergroup &>(q).supergroup_id_ != 7)
      return {};
    o = std::move(fixture.group);
    break;
  case getSupergroupFullInfo::ID:
    if (static_cast<getSupergroupFullInfo &>(q).supergroup_id_ != 7)
      return {};
    o = std::move(fixture.details);
    break;
  case getForumTopic::ID: {
    auto &r = static_cast<getForumTopic &>(q);
    if (!fixture.topic || r.chat_id_ != fixture.topic->chat_id_ ||
        r.forum_topic_id_ != fixture.topic->forum_topic_id_)
      return {};
    auto topic = make_object<forumTopic>();
    topic->info_ = std::move(fixture.topic);
    o = std::move(topic);
    break;
  }
  case getMessage::ID: {
    auto &r = static_cast<getMessage &>(q);
    if (r.chat_id_ != -3 || Id(r.message_id_) != t.target)
      return {};
    o = std::move(fixture.target);
    break;
  }
  case getMessageProperties::ID: {
    auto &r = static_cast<getMessageProperties &>(q);
    if (r.chat_id_ != -3 || Id(r.message_id_) != t.target)
      return {};
    o = std::move(fixture.properties);
    break;
  }
  case getMessageAvailableReactions::ID: {
    auto &r = static_cast<getMessageAvailableReactions &>(q);
    if (r.chat_id_ != -3 || Id(r.message_id_) != t.target)
      return {};
    o = std::move(fixture.reactions);
    break;
  }
  default:
    return {};
  }
  return o;
}
// Drive the real request sequence with out-of-order synthetic responses.
inline Preflight collectFixture(Task t, Id now) {
  using namespace api;
  std::map<Id, Collector::Request> queue;
  Collector c(1, 1, [&](Id ticket, Collector::Request q) {
    queue.emplace(ticket, std::move(q));
  });
  if (!c.begin(t, now, 100))
    return {};
  auto fixture = testPreflight(t, now);
  while (!queue.empty()) {
    auto node = queue.extract(std::prev(queue.end()));
    auto &q = *node.mapped();
    auto o = fixtureResponse(q, fixture);
    if (!c.receive(1, node.key(), o, 101))
      return {};
  }
  auto result = c.take(t, 102);
  if (c.take(t, 103).observed)
    throw std::runtime_error("preflight replayed");
  return result;
}
} // namespace tg
