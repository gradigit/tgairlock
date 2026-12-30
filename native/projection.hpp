#pragma once
#include "history.hpp"
#include "outbox.hpp"
#include "quote.hpp"
#include <ctime>
#include <functional>
#include <mutex>
#include <td/telegram/td_api.h>
#include <unordered_map>
#include <unordered_set>
namespace tg {
namespace api = td::td_api;
// Display names learned from TDLib updates, owned by the feed. Only used to
// label senders of messages that already passed the read policy.
struct Names {
  std::unordered_map<api::int53, std::string> users, chats, usernames;
  // True when the ledger records (chat, message) as sent by an agent.
  std::function<bool(api::int53, api::int53)> agent;
  // Writers and the account loop share a thread; MCP threads only read
  // chat titles, under this lock.
  mutable std::mutex lock;
};
// Map signed Telegram chat IDs through the actual chat type. Never accept a
// peer classification from a tool request. Account is the authenticated user
// ID.
class Projection {
  Scope scope;
  History history;
  const api::int53 chat;
  // Messages Telegram supplied during this run (history pages, updates, ID
  // checks). TDLib forwards edits and deletions only for messages it holds,
  // and it holds nothing from before a restart; a saved message from an
  // earlier run is checked by ID before an agent receives it.
  std::unordered_set<Id> supplied;
  const Names *names;
  // Text plus the caption of common media. Returns nullopt for content that
  // agents cannot read (stickers, polls, calls, service messages, ...).
  static std::optional<std::pair<std::string_view, const char *>>
  body(const api::MessageContent &c) {
    auto caption = [](const api::object_ptr<api::formattedText> &t) {
      return t ? std::string_view(t->text_) : std::string_view();
    };
    switch (c.get_id()) {
    case api::messageText::ID: {
      auto &t = static_cast<const api::messageText &>(c).text_;
      return std::pair{caption(t), nullptr};
    }
    case api::messagePhoto::ID:
      return std::pair{
          caption(static_cast<const api::messagePhoto &>(c).caption_), "photo"};
    case api::messageVideo::ID:
      return std::pair{
          caption(static_cast<const api::messageVideo &>(c).caption_), "video"};
    case api::messageDocument::ID:
      return std::pair{
          caption(static_cast<const api::messageDocument &>(c).caption_),
          "document"};
    case api::messageAudio::ID:
      return std::pair{
          caption(static_cast<const api::messageAudio &>(c).caption_), "audio"};
    case api::messageAnimation::ID:
      return std::pair{
          caption(static_cast<const api::messageAnimation &>(c).caption_),
          "animation"};
    case api::messageVoiceNote::ID:
      return std::pair{
          caption(static_cast<const api::messageVoiceNote &>(c).caption_),
          "voice"};
    case api::messageVideoNote::ID:
      return std::pair{std::string_view(), "video_note"};
    case api::messageSticker::ID:
      return std::pair{std::string_view(), "sticker"};
    case api::messagePoll::ID: {
      auto &p = static_cast<const api::messagePoll &>(c).poll_;
      return std::pair{p && p->question_ ? std::string_view(p->question_->text_)
                                         : std::string_view(),
                       "poll"};
    }
    case api::messageLocation::ID:
      return std::pair{std::string_view(), "location"};
    case api::messageVenue::ID: {
      auto &v = static_cast<const api::messageVenue &>(c).venue_;
      return std::pair{v ? std::string_view(v->title_) : std::string_view(),
                       "venue"};
    }
    case api::messageContact::ID:
      return std::pair{std::string_view(), "contact"};
    case api::messageDice::ID:
      return std::pair{
          std::string_view(static_cast<const api::messageDice &>(c).emoji_),
          "dice"};
    default:
      return std::nullopt;
    }
  }
public:
  // The readable text or caption of a message, as stored in history (and
  // used as reply context); nullopt for content agents cannot read.
  static std::optional<std::string> text(const api::message &m) {
    if (!m.content_)
      return std::nullopt;
    auto b = body(*m.content_);
    if (!b)
      return std::nullopt;
    return std::string(b->first);
  }

private:
  static std::string isoDate(api::int32 date) {
    std::time_t t = date;
    std::tm utc{};
    gmtime_r(&t, &utc);
    char out[32];
    std::strftime(out, sizeof out, "%Y-%m-%dT%H:%M:%SZ", &utc);
    return out;
  }
  static std::string meta(const api::message &m, const char *media,
                          api::int53 chat, const Names *names) {
    std::string out = "{\"date\":" + quoteText(isoDate(m.date_));
    if (m.sender_id_) {
      std::string name;
      if (m.sender_id_->get_id() == api::messageSenderUser::ID) {
        auto user =
            static_cast<const api::messageSenderUser &>(*m.sender_id_).user_id_;
        out += ",\"sender_id\":" + quoteText(std::to_string(user));
        if (names)
          if (auto it = names->users.find(user); it != names->users.end())
            name = it->second;
      } else if (m.sender_id_->get_id() == api::messageSenderChat::ID) {
        auto from =
            static_cast<const api::messageSenderChat &>(*m.sender_id_).chat_id_;
        out += ",\"sender_id\":" + quoteText(std::to_string(from));
        if (names)
          if (auto it = names->chats.find(from); it != names->chats.end())
            name = it->second;
      }
      if (!name.empty())
        out += ",\"sender\":" + quoteText(name);
    }
    if (m.is_outgoing_) {
      out += ",\"outgoing\":true";
      // Telegram shows every outgoing message as the account owner's.
      bool byAgent = names && names->agent && names->agent(chat, m.id_);
      out += byAgent ? ",\"sent_by\":\"agent\"" : ",\"sent_by\":\"you\"";
    }
    if (m.reply_to_ &&
        m.reply_to_->get_id() == api::messageReplyToMessage::ID) {
      auto &r = static_cast<const api::messageReplyToMessage &>(*m.reply_to_);
      // Only replies inside this chat; never reveal another chat's content.
      if (r.chat_id_ == chat && r.message_id_ > 0) {
        out += ",\"reply_to\":" + quoteText(std::to_string(r.message_id_));
        if (r.quote_ && r.quote_->text_ && !r.quote_->text_->text_.empty())
          out += ",\"quote\":" + quoteText(r.quote_->text_->text_);
      }
    }
    if (m.forward_info_)
      out += ",\"forwarded\":true"; // origin withheld: may name a hidden chat
    if (m.edit_date_)
      out += ",\"edited\":true";
    if (media)
      out += ",\"media\":" + quoteText(media);
    if (m.content_)
      out += details(*m.content_);
    if (m.interaction_info_ && m.interaction_info_->reactions_) {
      std::string list;
      for (auto &r : m.interaction_info_->reactions_->reactions_) {
        if (!r || !r->type_)
          continue;
        std::string kind;
        if (r->type_->get_id() == api::reactionTypeEmoji::ID)
          kind = static_cast<const api::reactionTypeEmoji &>(*r->type_).emoji_;
        else if (r->type_->get_id() == api::reactionTypeCustomEmoji::ID)
          kind = "custom";
        else
          kind = "paid";
        if (!list.empty())
          list += ',';
        list += "{\"emoji\":" + quoteText(kind) +
                ",\"count\":" + std::to_string(r->total_count_) + "}";
      }
      if (!list.empty())
        out += ",\"reactions\":[" + list + "]";
    }
    return out + "}";
  }
  // Content-specific fields: formatting, sticker emoji, poll options,
  // locations and contacts.
  static std::string entities(const api::object_ptr<api::formattedText> &t) {
    if (!t || t->entities_.empty())
      return {};
    std::string list;
    for (auto &e : t->entities_) {
      if (!e || !e->type_)
        continue;
      std::string kind, url;
      switch (e->type_->get_id()) {
      case api::textEntityTypeBold::ID:
        kind = "bold";
        break;
      case api::textEntityTypeItalic::ID:
        kind = "italic";
        break;
      case api::textEntityTypeUnderline::ID:
        kind = "underline";
        break;
      case api::textEntityTypeStrikethrough::ID:
        kind = "strike";
        break;
      case api::textEntityTypeCode::ID:
        kind = "code";
        break;
      case api::textEntityTypePre::ID:
        kind = "pre";
        break;
      case api::textEntityTypeSpoiler::ID:
        kind = "spoiler";
        break;
      case api::textEntityTypeUrl::ID:
        kind = "url";
        break;
      case api::textEntityTypeMention::ID:
        kind = "mention";
        break;
      case api::textEntityTypeHashtag::ID:
        kind = "hashtag";
        break;
      case api::textEntityTypeCustomEmoji::ID:
        kind = "custom_emoji";
        break;
      case api::textEntityTypeTextUrl::ID:
        kind = "link";
        url = static_cast<const api::textEntityTypeTextUrl &>(*e->type_).url_;
        break;
      case api::textEntityTypeMentionName::ID:
        kind = "mention_name";
        url = std::to_string(
            static_cast<const api::textEntityTypeMentionName &>(*e->type_)
                .user_id_);
        break;
      default:
        continue;
      }
      if (!list.empty())
        list += ',';
      list += "{\"type\":" + quoteText(kind) +
              ",\"offset\":" + std::to_string(e->offset_) +
              ",\"length\":" + std::to_string(e->length_);
      if (!url.empty())
        list += ",\"target\":" + quoteText(url);
      list += "}";
    }
    return list.empty() ? std::string() : ",\"entities\":[" + list + "]";
  }
  static std::string details(const api::MessageContent &c) {
    switch (c.get_id()) {
    case api::messageText::ID:
      return entities(static_cast<const api::messageText &>(c).text_);
    case api::messagePhoto::ID:
      return entities(static_cast<const api::messagePhoto &>(c).caption_);
    case api::messageVideo::ID:
      return entities(static_cast<const api::messageVideo &>(c).caption_);
    case api::messageDocument::ID: {
      auto &d = static_cast<const api::messageDocument &>(c);
      std::string out = entities(d.caption_);
      if (d.document_)
        out += ",\"file_name\":" + quoteText(d.document_->file_name_) +
               ",\"mime_type\":" + quoteText(d.document_->mime_type_);
      return out;
    }
    case api::messageSticker::ID: {
      auto &st = static_cast<const api::messageSticker &>(c).sticker_;
      if (!st)
        return {};
      return ",\"sticker\":{\"emoji\":" + quoteText(st->emoji_) +
             ",\"set_id\":" + quoteText(std::to_string(st->set_id_)) + "}";
    }
    case api::messagePoll::ID: {
      auto &p = static_cast<const api::messagePoll &>(c).poll_;
      if (!p)
        return {};
      std::string opts;
      for (auto &o : p->options_) {
        if (!o)
          continue;
        if (!opts.empty())
          opts += ',';
        opts += "{\"text\":" + quoteText(o->text_ ? o->text_->text_ : "") +
                ",\"votes\":" + std::to_string(o->voter_count_) + "}";
      }
      return ",\"poll\":{\"options\":[" + opts +
             "],\"total_votes\":" + std::to_string(p->total_voter_count_) +
             ",\"closed\":" + (p->is_closed_ ? "true" : "false") + "}";
    }
    case api::messageLocation::ID: {
      auto &l = static_cast<const api::messageLocation &>(c).location_;
      if (!l)
        return {};
      return ",\"location\":{\"latitude\":" + std::to_string(l->latitude_) +
             ",\"longitude\":" + std::to_string(l->longitude_) + "}";
    }
    case api::messageContact::ID: {
      auto &k = static_cast<const api::messageContact &>(c).contact_;
      if (!k)
        return {};
      auto name =
          k->first_name_ + (k->last_name_.empty() ? "" : " " + k->last_name_);
      return ",\"contact\":{\"name\":" + quoteText(name) +
             ",\"phone\":" + quoteText(k->phone_number_) + "}";
    }
    default:
      return {};
    }
  }
  bool valid(const api::chat &c) const {
    if (!c.type_ || c.has_protected_content_ || c.message_auto_delete_time_ ||
        !chat || chat != c.id_)
      return false;
    switch (c.type_->get_id()) {
    case api::chatTypePrivate::ID: {
      auto user = static_cast<const api::chatTypePrivate &>(*c.type_).user_id_;
      // Saved Messages: the account's own chat, only as Kind::self.
      if (scope.kind == Kind::self)
        return user > 0 && user == chat && scope.peer == Id(user) &&
               scope.account == Id(user) && !scope.topic;
      return user > 0 && user != 777000 && user == chat &&
             scope.kind == Kind::user && scope.peer == Id(user) &&
             scope.account != Id(user);
    }
    case api::chatTypeSupergroup::ID:
    case api::chatTypeBasicGroup::ID:
      return chat < 0 && chat != INT64_MIN && scope.kind == Kind::group &&
             scope.peer == Id(-chat);
    default:
      return false;
    }
  }

public:
  static bool eligible(const Scope &scope, api::int53 chat,
                       const api::message &m) {
    // Saved Messages groups messages by source ("saved topics"); the whole
    // chat is one scope.
    if (m.topic_id_ && scope.kind == Kind::self &&
        m.topic_id_->get_id() == api::messageTopicSavedMessages::ID) {
    } else if (m.topic_id_) {
      if (m.topic_id_->get_id() != api::messageTopicForum::ID)
        return false;
      auto topic = static_cast<const api::messageTopicForum &>(*m.topic_id_)
                       .forum_topic_id_;
      if (topic <= 0 || Id(topic) != scope.topic)
        return false;
    } else if (scope.topic)
      return false;
    // Replies, quotes and forwards are readable; their foreign content and
    // origin are never copied into the projection. Copy-protected,
    // self-destructing and auto-deleting messages stay excluded.
    return m.can_be_saved_ && !m.sending_state_ && !m.scheduling_state_ &&
           !m.restriction_info_ && !m.ephemeral_content_ &&
           !m.self_destruct_type_ && !m.self_destruct_in_ &&
           !m.auto_delete_in_ && m.content_ && body(*m.content_);
  }

public:
  // `file` saves history on disk without a row cap (production pilot).
  Projection(Rules rules, Id authenticated, const api::chat &c, Id ttl = 86400,
             const Names *known = nullptr, std::string file = {})
      : scope(rules.scope),
        history(rules, ttl, file.empty() ? 10000 : 0, History::unixSeconds,
                file),
        chat(c.id_), names(known) {
    if (authenticated != scope.account || !valid(c))
      history.revoke();
  }
  void sweep() { history.sweep(); }
  bool available() const { return history.permits(scope); }
  void revoke() { history.revoke(); }
  // Synchronous callback only. Body borrows the current TDLib update.
  std::optional<Outbox::Incoming> incoming(const api::message &m) const {
    if (!available() || m.chat_id_ != chat || m.id_ <= 0 || m.date_ <= 0 ||
        m.is_outgoing_ || m.is_from_offline_ || m.is_channel_post_ ||
        m.edit_date_ || m.reply_to_ || m.via_bot_user_id_ ||
        m.sender_business_bot_user_id_ || !m.sender_id_ ||
        m.sender_id_->get_id() != api::messageSenderUser::ID ||
        !eligible(scope, chat, m))
      return {};
    auto sender =
        static_cast<const api::messageSenderUser &>(*m.sender_id_).user_id_;
    auto &content = static_cast<const api::messageText &>(*m.content_);
    if (sender <= 0 || Id(sender) == scope.account || sender == 777000 ||
        !content.text_ || content.link_preview_)
      return {};
    return Outbox::Incoming{scope,       Id(m.id_), Id(sender),
                            Id(m.date_), false,     content.text_->text_};
  }
  // A message fetched on demand (deep search), described like history rows.
  // Returns nothing when the message is not readable under this scope.
  static std::optional<std::string> describe(const Scope &scope,
                                             api::int53 chat,
                                             const api::message &m,
                                             const Names *names) {
    if (m.chat_id_ != chat || m.id_ <= 0 || !eligible(scope, chat, m))
      return std::nullopt;
    auto readable = body(*m.content_);
    auto extra = meta(m, readable->second, chat, names);
    return "{\"id\":" + quoteText(std::to_string(m.id_)) +
           ",\"text\":" + quoteText(readable->first) + "," + extra.substr(1);
  }
  // A saved message from before this run that Telegram has not supplied
  // since: it may have been deleted, edited or protected meanwhile.
  bool needsCheck(Id message) const {
    return message <= history.previousTop() && !supplied.contains(message);
  }
  // Telegram no longer has it: drop it from the saved history.
  void dropMissing(Id message, Id seq) {
    supplied.insert(message);
    history.update(scope, message, seq, {}, 0, {}, true);
  }
  Id oldestCached() { return history.oldest(); }
  Id latest(Scope actor) { return history.latest(actor); }
  bool saved() const { return history.saved(); }
  Id previousTop() const { return history.previousTop(); }
  Id previousBottom() { return history.previousBottom(); }
  Id previousNewest() const { return history.previousNewest(); }
  Id previousOldest() const { return history.previousOldest(); }
  bool loadedTo(Id cutoff) { return history.loadedTo(cutoff); }
  void markLoaded(Id cutoff) { history.markLoaded(cutoff); }
  void markAgent(Id message) { history.markAgent(message); }
  auto search(Scope actor, const SearchOptions &o) {
    return history.search(actor, o);
  }
  // search() in two steps, for merging many chats (see History::rankTop).
  auto rankTop(Scope actor, const SearchOptions &o) {
    return history.rankTop(actor, o);
  }
  auto render(Scope actor, const SearchOptions &o, const std::vector<Id> &ids) {
    return history.render(actor, o, ids);
  }
  // `checked`: Telegram's answer to an ID check (see History::update).
  bool ingest(const api::message &m, Id seq, bool checked = false) {
    if (m.chat_id_ != chat || m.id_ <= 0)
      return false;
    // Only messages from before this run can need a check; newer ones are
    // all supplied by Telegram, so the set stays as small as what was read.
    if (Id(m.id_) <= history.previousTop())
      supplied.insert(Id(m.id_));
    std::optional<std::string_view> text;
    std::string extra;
    if (eligible(scope, chat, m)) {
      auto readable = body(*m.content_);
      text = readable->first;
      extra = meta(m, readable->second, chat, names);
    }
    return history.update(scope, m.id_, seq, text,
                          m.date_ > 0 ? Id(m.date_) : 0, extra, checked);
  }
  // Edits with partial metadata must be re-fetched before release.
  void apply(const api::Update &u, Id seq) {
    switch (u.get_id()) {
    case api::updateNewMessage::ID: {
      auto &m = static_cast<const api::updateNewMessage &>(u).message_;
      if (m)
        ingest(*m, seq);
      break;
    }
    // A message this account sent arrives first as pending (excluded), then
    // as a final copy here once Telegram assigns its real ID.
    case api::updateMessageSendSucceeded::ID: {
      auto &m =
          static_cast<const api::updateMessageSendSucceeded &>(u).message_;
      if (m)
        ingest(*m, seq);
      break;
    }
    case api::updateMessageEdited::ID: {
      auto &v = static_cast<const api::updateMessageEdited &>(u);
      if (v.chat_id_ == chat)
        history.update(scope, v.message_id_, seq, {});
      break;
    }
    case api::updateMessageContent::ID: {
      auto &v = static_cast<const api::updateMessageContent &>(u);
      if (v.chat_id_ == chat)
        history.update(scope, v.message_id_, seq, {});
      break;
    }
    case api::updateDeleteMessages::ID: {
      auto &v = static_cast<const api::updateDeleteMessages &>(u);
      if (v.chat_id_ == chat)
        for (auto id : v.message_ids_)
          history.update(scope, id, seq, {});
      break;
    }
    case api::updateChatHasProtectedContent::ID: {
      auto &v = static_cast<const api::updateChatHasProtectedContent &>(u);
      if (v.chat_id_ == chat && v.has_protected_content_)
        revoke();
      break;
    }
    case api::updateChatMessageAutoDeleteTime::ID: {
      auto &v = static_cast<const api::updateChatMessageAutoDeleteTime &>(u);
      if (v.chat_id_ == chat && v.message_auto_delete_time_)
        revoke();
      break;
    }
    }
  }
  auto target(Scope actor, Id message) {
    return history.target(actor, message);
  }
  auto read(Scope actor, std::optional<std::string_view> query = {},
            unsigned limit = 50, std::string_view cursor = {},
            Encoder encode = nullptr) {
    return history.read(actor, query, limit, cursor, encode);
  }
};
} // namespace tg
