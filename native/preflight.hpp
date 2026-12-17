#pragma once
#include "projection.hpp"
namespace tg {
// Worker-owned, action-specific TDLib results. Correlate replies to the
// originating requests before assembling this snapshot. Never accept a tool
// argument as a substitute for a missing result.
struct Preflight {
  Task task{};
  Id observed = 0;
  api::object_ptr<api::user> me, peer;
  api::object_ptr<api::CanSendMessageToUserResult> direct;
  api::object_ptr<api::chat> chat;
  api::object_ptr<api::basicGroup> basic;
  api::object_ptr<api::supergroup> group;
  api::object_ptr<api::supergroupFullInfo> details;
  api::object_ptr<api::forumTopicInfo> topic;
  api::object_ptr<api::message> target;
  api::object_ptr<api::messageProperties> properties;
  api::object_ptr<api::availableReactions> reactions;

private:
  friend class Collector;
  bool rights(const api::chatPermissions &p) const {
    if (task.op == Op::react)
      return p.can_react_to_messages_;
    if (!p.can_send_basic_messages_)
      return false;
    if (sticker)
      return p.can_send_other_messages_;
    if (!task.upload)
      return true;
    if (task.photo)
      return p.can_send_photos_;
    switch (task.media) {
    case Media::video:
      return p.can_send_videos_;
    case Media::voice:
      return p.can_send_voice_notes_;
    case Media::audio:
      return p.can_send_audios_;
    case Media::animation:
      return p.can_send_other_messages_;
    default:
      return p.can_send_documents_;
    }
  }
  bool sticker = false; // set from the action before the rights check
  bool member(const api::ChatMemberStatus *status) const {
    if (!status)
      return false;
    switch (status->get_id()) {
    case api::chatMemberStatusMember::ID:
      return !static_cast<const api::chatMemberStatusMember &>(*status)
                  .member_until_date_;
    case api::chatMemberStatusRestricted::ID: {
      auto &r = static_cast<const api::chatMemberStatusRestricted &>(*status);
      return r.is_member_ && r.permissions_ && rights(*r.permissions_);
    }
    case api::chatMemberStatusAdministrator::ID: {
      auto &a =
          static_cast<const api::chatMemberStatusAdministrator &>(*status);
      return a.rights_ && !a.rights_->is_anonymous_;
    }
    case api::chatMemberStatusCreator::ID: {
      auto &c = static_cast<const api::chatMemberStatusCreator &>(*status);
      return c.is_member_ && !c.is_anonymous_;
    }
    default:
      return false;
    }
  }
  bool destination() const {
    auto &s = task.scope;
    if (!chat || !chat->type_ || chat->block_list_ ||
        chat->is_marked_as_spam_ || chat->has_protected_content_ ||
        chat->message_auto_delete_time_ || !chat->permissions_ ||
        !rights(*chat->permissions_))
      return false;
    auto sender = chat->message_sender_id_.get();
    if (sender &&
        (sender->get_id() != api::messageSenderUser::ID ||
         static_cast<const api::messageSenderUser &>(*sender).user_id_ !=
             me->id_))
      return false;
    if (s.kind == Kind::user) {
      return !s.topic && chat->id_ > 0 && Id(chat->id_) == s.peer &&
             s.peer != s.account && s.peer != 777000 &&
             chat->type_->get_id() == api::chatTypePrivate::ID &&
             static_cast<const api::chatTypePrivate &>(*chat->type_).user_id_ ==
                 chat->id_ &&
             peer && peer->id_ == chat->id_ && peer->have_access_ &&
             !peer->is_support_ && !peer->restriction_info_ &&
             !peer->paid_message_star_count_ && peer->type_ &&
             peer->type_->get_id() == api::userTypeRegular::ID && direct &&
             direct->get_id() == api::canSendMessageToUserResultOk::ID;
    }
    if (s.kind != Kind::group || chat->id_ >= 0 || chat->id_ == INT64_MIN ||
        Id(-chat->id_) != s.peer)
      return false;
    if (chat->type_->get_id() == api::chatTypeBasicGroup::ID) {
      return !s.topic && basic && basic->id_ > 0 &&
             basic->id_ ==
                 static_cast<const api::chatTypeBasicGroup &>(*chat->type_)
                     .basic_group_id_ &&
             basic->is_active_ && !basic->upgraded_to_supergroup_id_ &&
             member(basic->status_.get());
    }
    if (chat->type_->get_id() != api::chatTypeSupergroup::ID || !group ||
        !details)
      return false;
    auto &type = static_cast<const api::chatTypeSupergroup &>(*chat->type_);
    if (type.is_channel_ || type.supergroup_id_ <= 0 ||
        group->id_ != type.supergroup_id_ || group->is_channel_ ||
        group->is_broadcast_group_ || group->is_direct_messages_group_ ||
        group->restriction_info_ || group->paid_message_star_count_ ||
        details->outgoing_paid_message_star_count_ ||
        details->slow_mode_delay_expires_in_ != 0 ||
        !member(group->status_.get()))
      return false;
    if (!s.topic)
      return !group->is_forum_;
    return group->is_forum_ && topic && topic->chat_id_ == chat->id_ &&
           topic->forum_topic_id_ > 0 &&
           Id(topic->forum_topic_id_) == s.topic && !topic->is_closed_ &&
           !topic->is_hidden_;
  }
  bool freeReaction(const std::string &emoji) const {
    if (!reactions || reactions->are_tags_ || reactions->unavailability_reason_)
      return false;
    // Avoid replacing an existing choice on a non-Premium account.
    if (target->interaction_info_ && target->interaction_info_->reactions_) {
      auto &current = *target->interaction_info_->reactions_;
      if (current.are_tags_)
        return false;
      for (auto &entry : current.reactions_)
        if (!entry || entry->is_chosen_)
          return false;
    }
    bool found = false;
    for (auto list : {&reactions->top_reactions_, &reactions->recent_reactions_,
                      &reactions->popular_reactions_})
      for (auto &r : *list)
        if (r && r->type_ && r->type_->get_id() == api::reactionTypeEmoji::ID &&
            static_cast<const api::reactionTypeEmoji &>(*r->type_).emoji_ ==
                emoji) {
          if (r->needs_premium_)
            return false;
          found = true;
        }
    return found;
  }

public:
  bool permits(const Action &a, Id now) {
    sticker = !a.sticker.empty();
    if (task != a.task || !observed || observed > now || now - observed > 1 ||
        !me || me->id_ <= 0 || Id(me->id_) != task.scope.account ||
        !me->type_ || me->type_->get_id() != api::userTypeRegular::ID ||
        !destination())
      return false;
    const bool automatic = task.id > INT64_MAX;
    const Id source = automatic ? task.id & Id(INT64_MAX) : task.target;
    if (!source)
      return !automatic && task.op == Op::send;
    // The target is in this chat, except for a forward (its source chat).
    const bool forward = task.op == Op::forward;
    const auto from = forward ? sourceChat() : chat->id_;
    if (!target || target->chat_id_ != from || target->id_ <= 0 ||
        Id(target->id_) != source ||
        !Projection::eligible(forward ? task.source : task.scope, from,
                              *target) ||
        !properties || properties->has_protected_content_by_current_user_ ||
        properties->has_protected_content_by_other_user_)
      return false;
    // Text or caption, whatever the content type.
    auto text = Projection::text(*target);
    if (!text)
      return false;
    if (automatic) {
      if (target->content_->get_id() != api::messageText::ID ||
          static_cast<const api::messageText &>(*target->content_)
              .link_preview_ ||
          target->is_outgoing_ || target->edit_date_ ||
          target->is_from_offline_ || target->reply_to_ ||
          target->via_bot_user_id_ || target->sender_business_bot_user_id_ ||
          target->is_channel_post_ || target->date_ <= 0 ||
          Id(target->date_) > now || now - Id(target->date_) >= 30 ||
          !target->sender_id_ ||
          target->sender_id_->get_id() != api::messageSenderUser::ID ||
          !a.triggerSender || a.triggerSender > INT64_MAX ||
          static_cast<const api::messageSenderUser &>(*target->sender_id_)
                  .user_id_ != api::int53(a.triggerSender) ||
          *text != (task.op == Op::react   ? "/like"
                    : task.op == Op::reply ? "/ack"
                                           : "/status"))
        return false;
    } else if (!a.replyContext || *a.replyContext != *text)
      return false;
    if (task.op == Op::send)
      return automatic && !task.target;
    if (source != task.target)
      return false;
    switch (task.op) {
    case Op::reply:
      return properties->can_be_replied_;
    case Op::react:
      return freeReaction(a.text);
    // Edit and delete: only this account's own messages.
    case Op::edit:
      return target->is_outgoing_ && properties->can_be_edited_ &&
             editable(*target->content_);
    case Op::remove:
      return target->is_outgoing_ &&
             properties->can_be_deleted_for_all_users_;
    case Op::forward:
      return properties->can_be_forwarded_;
    default:
      return false;
    }
  }
  // Text messages are edited with editMessageText; these with a caption.
  static bool editable(const api::MessageContent &c) {
    switch (c.get_id()) {
    case api::messageText::ID:
    case api::messagePhoto::ID:
    case api::messageVideo::ID:
    case api::messageDocument::ID:
    case api::messageAudio::ID:
    case api::messageAnimation::ID:
    case api::messageVoiceNote::ID:
      return true;
    default:
      return false;
    }
  }
  api::int53 sourceChat() const {
    auto &s = task.source;
    return s.kind == Kind::group ? -api::int53(s.peer) : api::int53(s.peer);
  }
};
} // namespace tg
