#pragma once
#include "platform.hpp"
#include "broker.hpp"
#include "projection.hpp"
#include "quote.hpp"
#include <cctype>
#include <tuple>
#include <cstdlib>
#include <fcntl.h>
#include <sys/stat.h>
#include <unistd.h>
namespace tg::jobs {
using Send = std::function<void(size_t, Broker::Request)>;

inline std::string chatType(const api::chat &c) {
  if (!c.type_)
    return "unknown";
  switch (c.type_->get_id()) {
  case api::chatTypePrivate::ID:
    return "private";
  case api::chatTypeBasicGroup::ID:
    return "group";
  case api::chatTypeSupergroup::ID:
    return static_cast<const api::chatTypeSupergroup &>(*c.type_).is_channel_
               ? "channel"
               : "supergroup";
  default:
    return "unknown";
  }
}

// Title, type, description, member count, unread count, pinned message and
// topic name for one allowed chat.
class ChatInfo : public Broker::Job {
  Scope scope;
  api::int53 chat;
  api::int53 floor;  // oldest date (Unix seconds) agents may read; 0: none
  int pending = 0;
  std::string title, type, description, pinned, topicName;
  api::int32 members = -1, unread = 0;
  bool photo = false, failed = false;

public:
  ChatInfo(Scope s, api::int53 id, api::int53 oldest = 0)
      : scope(s), chat(id), floor(oldest) {}
  void start(const Send &send) override {
    pending = 1;
    send(0, api::make_object<api::getChat>(chat));
  }
  bool reply(size_t tag, const api::Object &o, const Send &send) override {
    --pending;
    if (tag == 0) {
      if (o.get_id() != api::chat::ID ||
          static_cast<const api::chat &>(o).id_ != chat) {
        failed = true;
        return finish();
      }
      auto &c = static_cast<const api::chat &>(o);
      title = c.title_;
      type = chatType(c);
      unread = c.unread_count_;
      photo = c.photo_ != nullptr;
      if (c.type_->get_id() == api::chatTypeSupergroup::ID) {
        ++pending;
        send(1, api::make_object<api::getSupergroupFullInfo>(
                    static_cast<const api::chatTypeSupergroup &>(*c.type_)
                        .supergroup_id_));
      } else if (c.type_->get_id() == api::chatTypeBasicGroup::ID) {
        ++pending;
        send(1, api::make_object<api::getBasicGroupFullInfo>(
                    static_cast<const api::chatTypeBasicGroup &>(*c.type_)
                        .basic_group_id_));
      } else if (c.type_->get_id() == api::chatTypePrivate::ID) {
        ++pending;
        send(1,
             api::make_object<api::getUserFullInfo>(
                 static_cast<const api::chatTypePrivate &>(*c.type_).user_id_));
      }
      ++pending;
      send(2, api::make_object<api::getChatPinnedMessage>(chat));
      if (scope.topic) {
        ++pending;
        send(3, api::make_object<api::getForumTopic>(chat, int(scope.topic)));
      }
    } else if (tag == 1) {
      if (o.get_id() == api::supergroupFullInfo::ID) {
        auto &i = static_cast<const api::supergroupFullInfo &>(o);
        description = i.description_;
        members = i.member_count_;
      } else if (o.get_id() == api::basicGroupFullInfo::ID) {
        auto &i = static_cast<const api::basicGroupFullInfo &>(o);
        description = i.description_;
        members = api::int32(i.members_.size());
      } else if (o.get_id() == api::userFullInfo::ID) {
        auto &i = static_cast<const api::userFullInfo &>(o);
        if (i.bio_)
          description = i.bio_->text_;
        members = 2;
      }
    } else if (tag == 2 && o.get_id() == api::message::ID) {
      auto &m = static_cast<const api::message &>(o);
      // A pinned message from another topic, a protected message or one
      // older than the chat's history window stays hidden, exactly as in
      // the history projection.
      if (Projection::eligible(scope, chat, m) && m.date_ >= floor &&
          m.content_ &&
          m.content_->get_id() == api::messageText::ID) {
        auto &t = static_cast<const api::messageText &>(*m.content_).text_;
        pinned = "{\"id\":" + quoteText(std::to_string(m.id_)) +
                 ",\"text\":" + quoteText(t ? t->text_ : "") + "}";
      }
    } else if (tag == 3 && o.get_id() == api::forumTopic::ID) {
      auto &t = static_cast<const api::forumTopic &>(o);
      if (t.info_)
        topicName = t.info_->name_;
    }
    return pending == 0 ? finish() : false;
  }

private:
  bool finish() {
    if (failed) {
      result.clear();
      return true;
    }
    result = "{\"title\":" + quoteText(title) + ",\"type\":" + quoteText(type) +
             ",\"chat_id\":" + quoteText(std::to_string(chat)) +
             ",\"unread\":" + std::to_string(unread) +
             ",\"has_photo\":" + (photo ? "true" : "false");
    if (!description.empty())
      result += ",\"description\":" + quoteText(description);
    if (members >= 0)
      result += ",\"member_count\":" + std::to_string(members);
    if (!pinned.empty())
      result += ",\"pinned\":" + pinned;
    if (!topicName.empty())
      result += ",\"topic\":" + quoteText(topicName);
    result += "}";
    return true;
  }
};

// Up to 200 members with names, usernames and roles. Channels without admin
// rights cannot list members; the result then says so.
class Members : public Broker::Job {
  api::int53 chat;
  const Names *names;
  std::string rows, reason;
  api::int32 total = -1;

  static std::string role(const api::ChatMemberStatus *s) {
    if (!s)
      return "member";
    switch (s->get_id()) {
    case api::chatMemberStatusCreator::ID:
      return "owner";
    case api::chatMemberStatusAdministrator::ID:
      return "admin";
    case api::chatMemberStatusRestricted::ID:
      return "restricted";
    default:
      return "member";
    }
  }
  void add(const api::chatMember &m) {
    if (!m.member_id_ || m.member_id_->get_id() != api::messageSenderUser::ID)
      return;
    auto user =
        static_cast<const api::messageSenderUser &>(*m.member_id_).user_id_;
    if (m.status_ && (m.status_->get_id() == api::chatMemberStatusLeft::ID ||
                      m.status_->get_id() == api::chatMemberStatusBanned::ID))
      return;
    if (!rows.empty())
      rows += ',';
    rows += "{\"user_id\":" + quoteText(std::to_string(user));
    if (names) {
      if (auto it = names->users.find(user); it != names->users.end())
        rows += ",\"name\":" + quoteText(it->second);
      if (auto it = names->usernames.find(user); it != names->usernames.end())
        rows += ",\"username\":" + quoteText(it->second);
    }
    rows += ",\"role\":" + quoteText(role(m.status_.get())) + "}";
  }

public:
  Members(api::int53 id, const Names *known) : chat(id), names(known) {}
  void start(const Send &send) override {
    send(0, api::make_object<api::getChat>(chat));
  }
  bool reply(size_t tag, const api::Object &o, const Send &send) override {
    if (tag == 0) {
      if (o.get_id() != api::chat::ID)
        return fail("chat unavailable");
      auto &c = static_cast<const api::chat &>(o);
      switch (c.type_ ? c.type_->get_id() : 0) {
      case api::chatTypeSupergroup::ID:
        send(1, api::make_object<api::getSupergroupMembers>(
                    static_cast<const api::chatTypeSupergroup &>(*c.type_)
                        .supergroup_id_,
                    api::make_object<api::supergroupMembersFilterRecent>(), 0,
                    200));
        return false;
      case api::chatTypeBasicGroup::ID:
        send(2, api::make_object<api::getBasicGroupFullInfo>(
                    static_cast<const api::chatTypeBasicGroup &>(*c.type_)
                        .basic_group_id_));
        return false;
      case api::chatTypePrivate::ID: {
        api::chatMember other;
        other.member_id_ = api::make_object<api::messageSenderUser>(
            static_cast<const api::chatTypePrivate &>(*c.type_).user_id_);
        add(other);
        total = 1;
        return finish();
      }
      default:
        return fail("unsupported chat type");
      }
    }
    if (o.get_id() == api::error::ID)
      return fail(static_cast<const api::error &>(o).message_);
    if (tag == 1 && o.get_id() == api::chatMembers::ID) {
      auto &list = static_cast<const api::chatMembers &>(o);
      total = list.total_count_;
      for (auto &m : list.members_)
        if (m)
          add(*m);
    } else if (tag == 2 && o.get_id() == api::basicGroupFullInfo::ID) {
      auto &info = static_cast<const api::basicGroupFullInfo &>(o);
      total = api::int32(info.members_.size());
      for (auto &m : info.members_)
        if (m)
          add(*m);
    }
    return finish();
  }

private:
  bool fail(const std::string &why) {
    result = "{\"members\":[],\"error\":" + quoteText(why) + "}";
    return true;
  }
  bool finish() {
    result = "{\"members\":[" + rows + "]";
    if (total >= 0)
      result += ",\"total\":" + std::to_string(total);
    result += "}";
    return true;
  }
};

inline std::string base64(std::string_view in) {
  static constexpr char table[] =
      "ABCDEFGHIJKLMNOPQRSTUVWXYZabcdefghijklmnopqrstuvwxyz0123456789+/";
  std::string out;
  out.reserve((in.size() + 2) / 3 * 4);
  size_t i = 0;
  for (; i + 2 < in.size(); i += 3) {
    unsigned v = (unsigned char)in[i] << 16 | (unsigned char)in[i + 1] << 8 |
                 (unsigned char)in[i + 2];
    out += table[v >> 18];
    out += table[(v >> 12) & 63];
    out += table[(v >> 6) & 63];
    out += table[v & 63];
  }
  if (i < in.size()) {
    unsigned v = (unsigned char)in[i] << 16;
    if (i + 1 < in.size())
      v |= (unsigned char)in[i + 1] << 8;
    out += table[v >> 18];
    out += table[(v >> 12) & 63];
    out += i + 1 < in.size() ? table[(v >> 6) & 63] : '=';
    out += '=';
  }
  return out;
}
// Reads a completed TDLib download (inside the worker's private folder).
inline std::optional<std::string> readDownload(const api::file &f,
                                               size_t limit) {
  if (!f.local_ || !f.local_->is_downloading_completed_ ||
      f.local_->path_.empty())
    return std::nullopt;
  int fd = open(f.local_->path_.c_str(), O_RDONLY | O_CLOEXEC | O_NOFOLLOW);
  if (fd < 0)
    return std::nullopt;
  struct stat st{};
  std::string bytes;
  bool ok =
      fstat(fd, &st) == 0 && S_ISREG(st.st_mode) && size_t(st.st_size) <= limit;
  if (ok) {
    bytes.resize(size_t(st.st_size));
    ok = read(fd, bytes.data(), bytes.size()) == ssize_t(bytes.size());
  }
  close(fd);
  if (!ok)
    return std::nullopt;
  return bytes;
}

// Small chat photo, or a member's profile photo, as a JPEG for MCP image
// content. Result: {"mime":"image/jpeg","data":BASE64}.
class Photo : public Broker::Job {
  api::int53 chat, user;

public:
  Photo(api::int53 c, api::int53 u) : chat(c), user(u) {}
  void start(const Send &send) override {
    // A user's photo only for a member of the named chat: otherwise any
    // user the account knows, from chats agents cannot read, would do.
    if (user)
      send(2, api::make_object<api::getChatMember>(
                  chat, api::make_object<api::messageSenderUser>(user)));
    else
      send(0, api::make_object<api::getChat>(chat));
  }
  bool reply(size_t tag, const api::Object &o, const Send &send) override {
    if (tag == 2) {
      auto id = o.get_id() == api::chatMember::ID &&
                        static_cast<const api::chatMember &>(o).status_
                    ? static_cast<const api::chatMember &>(o).status_->get_id()
                    : 0;
      // Restricted users may have left (is_member false).
      bool restrictedOut =
          id == api::chatMemberStatusRestricted::ID &&
          !static_cast<const api::chatMemberStatusRestricted &>(
               *static_cast<const api::chatMember &>(o).status_)
               .is_member_;
      if (!id || id == api::chatMemberStatusLeft::ID ||
          id == api::chatMemberStatusBanned::ID || restrictedOut) {
        result = "{\"error\":\"user is not a member of this chat\"}";
        return true;
      }
      send(0, api::make_object<api::getUser>(user));
      return false;
    }
    if (tag == 0) {
      const api::file *small = nullptr;
      if (o.get_id() == api::user::ID) {
        auto &u = static_cast<const api::user &>(o);
        if (u.profile_photo_)
          small = u.profile_photo_->small_.get();
      } else if (o.get_id() == api::chat::ID) {
        auto &c = static_cast<const api::chat &>(o);
        if (c.photo_)
          small = c.photo_->small_.get();
      }
      if (!small) {
        result = "{\"error\":\"no photo\"}";
        return true;
      }
      send(1, api::make_object<api::downloadFile>(small->id_, 1, 0, 0, true));
      return false;
    }
    if (o.get_id() != api::file::ID) {
      result.clear();
      return true;
    }
    auto bytes = readDownload(static_cast<const api::file &>(o), 1 << 20);
    if (!bytes) {
      result.clear();
      return true;
    }
    result = "{\"mime\":\"image/jpeg\",\"data\":\"" + base64(*bytes) + "\"}";
    return true;
  }
};
} // namespace tg::jobs
namespace tg::jobs {
// Where downloaded media is written for agents. With a separate client UID
// the folder is 0710 and files 0640, readable through the worker's group;
// file names are random so the folder cannot be listed for other files.
struct MediaFolder {
  std::string path;
  bool shared = false;
};

// One message's photo, video, file, audio, voice note, animation or sticker.
// Small images return inline as {"mime","data"}; anything else is written to
// the media folder and returned as {"path","mime","size","name"}.
class DownloadMedia : public Broker::Job {
  Scope scope;
  api::int53 chat, message;
  api::int53 floor;  // oldest date (Unix seconds) agents may read; 0: none
  MediaFolder folder;
  std::string mime, name;
  static constexpr size_t maxBytes = 50u << 20, inlineBytes = 1u << 20;

  bool fail(const std::string &why) {
    result = "{\"error\":" + quoteText(why) + "}";
    return true;
  }
  static std::string clean(const std::string &raw) {
    std::string out;
    for (char c : raw)
      if (std::isalnum((unsigned char)c) || c == '.' || c == '-' || c == '_')
        out += c;
    if (out.empty() || out[0] == '.')
      out = "file" + out;
    return out.substr(0, 80);
  }

public:
  DownloadMedia(Scope s, api::int53 c, api::int53 m, MediaFolder f,
                api::int53 oldest)
      : scope(s), chat(c), message(m), floor(oldest), folder(std::move(f)) {}
  void start(const Send &send) override {
    send(0, api::make_object<api::getMessage>(chat, message));
  }
  bool reply(size_t tag, const api::Object &o, const Send &send) override {
    if (tag == 0) {
      if (o.get_id() != api::message::ID)
        return fail("message not found");
      auto &m = static_cast<const api::message &>(o);
      // Message IDs are sequential, so without the date check an agent
      // could fetch media from before the chat's history window.
      if (m.chat_id_ != chat || !Projection::eligible(scope, chat, m) ||
          m.date_ < floor)
        return fail("message not readable");
      const api::file *file = nullptr;
      auto &c = *m.content_;
      switch (c.get_id()) {
      case api::messagePhoto::ID: {
        auto &p = static_cast<const api::messagePhoto &>(c).photo_;
        if (p && !p->sizes_.empty() && p->sizes_.back())
          file = p->sizes_.back()->photo_.get();
        mime = "image/jpeg";
        name = "photo.jpg";
        break;
      }
      case api::messageVideo::ID: {
        auto &v = static_cast<const api::messageVideo &>(c).video_;
        if (v) {
          file = v->video_.get();
          mime = v->mime_type_;
          name = v->file_name_;
        }
        break;
      }
      case api::messageDocument::ID: {
        auto &d = static_cast<const api::messageDocument &>(c).document_;
        if (d) {
          file = d->document_.get();
          mime = d->mime_type_;
          name = d->file_name_;
        }
        break;
      }
      case api::messageAudio::ID: {
        auto &a = static_cast<const api::messageAudio &>(c).audio_;
        if (a) {
          file = a->audio_.get();
          mime = a->mime_type_;
          name = a->file_name_;
        }
        break;
      }
      case api::messageVoiceNote::ID: {
        auto &v = static_cast<const api::messageVoiceNote &>(c).voice_note_;
        if (v) {
          file = v->voice_.get();
          mime = v->mime_type_.empty() ? "audio/ogg" : v->mime_type_;
          name = "voice.ogg";
        }
        break;
      }
      case api::messageAnimation::ID: {
        auto &a = static_cast<const api::messageAnimation &>(c).animation_;
        if (a) {
          file = a->animation_.get();
          mime = a->mime_type_;
          name = a->file_name_;
        }
        break;
      }
      case api::messageVideoNote::ID: {
        auto &v = static_cast<const api::messageVideoNote &>(c).video_note_;
        if (v)
          file = v->video_.get();
        mime = "video/mp4";
        name = "video_note.mp4";
        break;
      }
      case api::messageSticker::ID: {
        auto &st = static_cast<const api::messageSticker &>(c).sticker_;
        if (st) {
          file = st->sticker_.get();
          auto format = st->format_ ? st->format_->get_id() : 0;
          mime = format == api::stickerFormatWebp::ID ? "image/webp"
                 : format == api::stickerFormatWebm::ID
                     ? "video/webm"
                     : "application/x-tgsticker";
          name = "sticker";
        }
        break;
      }
      default:
        return fail("message has no downloadable media");
      }
      if (!file)
        return fail("media unavailable");
      if (size_t(std::max<api::int53>(file->size_, file->expected_size_)) >
          maxBytes)
        return fail("file larger than 50 MB");
      send(1, api::make_object<api::downloadFile>(file->id_, 1, 0, 0, true));
      return false;
    }
    if (o.get_id() != api::file::ID)
      return fail("download failed");
    auto bytes = readDownload(static_cast<const api::file &>(o), maxBytes);
    if (!bytes)
      return fail("download failed");
    if (mime.starts_with("image/") && mime != "image/svg+xml" &&
        bytes->size() <= inlineBytes) {
      result = "{\"mime\":" + quoteText(mime) + ",\"data\":\"" +
               base64(*bytes) + "\"}";
      return true;
    }
    if (folder.path.empty())
      return fail("no media folder in this mode");
    unsigned char rnd[8];
    platform::randomBytes(rnd, sizeof rnd);
    std::string prefix;
    for (auto b : rnd)
      prefix += "0123456789abcdef"[b >> 4],
          prefix += "0123456789abcdef"[b & 15];
    auto out = folder.path + "/" + prefix + "-" + clean(name);
    int fd = open(out.c_str(),
                  O_WRONLY | O_CREAT | O_EXCL | O_CLOEXEC | O_NOFOLLOW, 0600);
    if (fd < 0)
      return fail("cannot write media file");
    bool ok = fchmod(fd, folder.shared ? 0640 : 0600) == 0 &&
              write(fd, bytes->data(), bytes->size()) == ssize_t(bytes->size());
    ok = close(fd) == 0 && ok;
    if (!ok) {
      unlink(out.c_str());
      return fail("cannot write media file");
    }
    result = "{\"path\":" + quoteText(out) + ",\"mime\":" + quoteText(mime) +
             ",\"size\":" + std::to_string(bytes->size()) +
             ",\"name\":" + quoteText(name.empty() ? "file" : name) + "}";
    return true;
  }
};
} // namespace tg::jobs

namespace tg::jobs {
// Telegram's server-side search in one allowed chat, for history older than
// the cache. Every result passes the same eligibility check as the cache.
// Saved messages from an earlier run, checked by ID before an agent receives
// them (getMessages, up to 100 per request; every chat's batches go out at
// once). `apply` runs on the account loop under the delivery lock with each
// batch and Telegram's answer, in the order asked (a missing message is
// null), and returns how many were dropped or nullopt to fail the check.
// Result: {"dropped":N}, or empty when Telegram could not be asked.
class CheckMessages : public Broker::Job {
public:
  struct Batch {
    std::string alias;
    api::int53 chat;
    std::vector<api::int53> ids;
  };
  using Apply = std::function<std::optional<size_t>(
      const Batch &, const api::messages &)>;

private:
  std::vector<Batch> batches;
  Apply apply;
  size_t waiting = 0, dropped = 0, next = 0;
  bool failed = false;
  // At most this many batches in flight: a search across many chats must
  // not burst requests at Telegram.
  static constexpr size_t inFlight = 4;

public:
  // `ids`: chat alias -> (chat ID, message IDs).
  CheckMessages(
      const std::vector<std::tuple<std::string, api::int53,
                                   std::vector<api::int53>>> &ids,
      Apply a)
      : apply(std::move(a)) {
    for (auto &[alias, chat, list] : ids)
      for (size_t i = 0; i < list.size(); i += 100)
        batches.push_back(
            {alias, chat,
             {list.begin() + i, list.begin() + std::min(list.size(), i + 100)}});
  }
  void sendNext(const Send &send) {
    auto i = next++;
    send(i, api::make_object<api::getMessages>(
                batches[i].chat, std::vector<api::int53>(batches[i].ids)));
  }
  void start(const Send &send) override {
    waiting = batches.size();
    while (next < batches.size() && next < inFlight)
      sendNext(send);
    if (!waiting)
      result = "{\"dropped\":0}";
  }
  bool reply(size_t tag, const api::Object &o, const Send &send) override {
    if (tag >= batches.size())
      return false;
    if (o.get_id() != api::messages::ID)
      failed = true;
    else if (auto n = apply(batches[tag], static_cast<const api::messages &>(o)))
      dropped += *n;
    else
      failed = true;
    if (--waiting) {
      if (next < batches.size())
        sendNext(send);
      return false;
    }
    result = failed ? std::string()
                    : "{\"dropped\":" + std::to_string(dropped) + "}";
    return true;
  }
};

class DeepSearch : public Broker::Job {
  Scope scope;
  api::int53 chat;
  std::string query, media;
  Id after, before;
  const Names *names;
  int limit;

public:
  DeepSearch(Scope s, api::int53 c, std::string q, std::string m, Id from,
             Id until, const Names *known, int n)
      : scope(s), chat(c), query(std::move(q)), media(std::move(m)),
        after(from), before(until), names(known), limit(n) {}
  void start(const Send &send) override {
    api::object_ptr<api::SearchMessagesFilter> filter;
    if (media == "document" || media == "pdf")
      filter = api::make_object<api::searchMessagesFilterDocument>();
    else if (media == "photo")
      filter = api::make_object<api::searchMessagesFilterPhoto>();
    else if (media == "video")
      filter = api::make_object<api::searchMessagesFilterVideo>();
    else if (media == "voice")
      filter = api::make_object<api::searchMessagesFilterVoiceNote>();
    else if (media == "audio")
      filter = api::make_object<api::searchMessagesFilterAudio>();
    else if (media == "link")
      filter = api::make_object<api::searchMessagesFilterUrl>();
    else if (media == "animation")
      filter = api::make_object<api::searchMessagesFilterAnimation>();
    api::object_ptr<api::MessageTopic> topic;
    if (scope.topic)
      topic = api::make_object<api::messageTopicForum>(int(scope.topic));
    send(0, api::make_object<api::searchChatMessages>(
                chat, std::move(topic), query, nullptr, 0, 0, limit,
                std::move(filter)));
  }
  bool reply(size_t, const api::Object &o, const Send &) override {
    result = "[";
    if (o.get_id() == api::foundChatMessages::ID) {
      bool first = true;
      for (auto &m : static_cast<const api::foundChatMessages &>(o).messages_) {
        if (!m || (after && Id(m->date_) < after) ||
            (before && Id(m->date_) >= before))
          continue;
        auto row = Projection::describe(scope, chat, *m, names);
        if (!row)
          continue;
        if (media == "pdf" &&
            row->find("application/pdf") == std::string::npos &&
            row->find(".pdf\"") == std::string::npos &&
            row->find(".PDF\"") == std::string::npos)
          continue;
        result += (first ? "" : ",") + *row;
        first = false;
      }
    }
    result += "]";
    return true;
  }
};
} // namespace tg::jobs
