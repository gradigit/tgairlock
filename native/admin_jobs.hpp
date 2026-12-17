#pragma once
#include "agent_jobs.hpp"
namespace tg::jobs {
// Join a public channel or group by @username or t.me link, or a private
// one by invite link. Gated by the owner's "join" permission before it
// runs. Joining does not make the chat readable: that is admin_add_chat.
class JoinChat : public Broker::Job {
  std::string target; // username, or an invite link

public:
  // Accepts "@name", "name", "https://t.me/name", "t.me/+HASH",
  // "https://t.me/joinchat/HASH". Returns nullopt for anything else.
  static std::optional<std::string> normalize(std::string_view in) {
    if (in.empty() || in.size() > 256)
      return std::nullopt;
    std::string s(in);
    for (auto p : {"https://", "http://"})
      if (s.starts_with(p))
        s = s.substr(std::string_view(p).size());
    if (s.starts_with("telegram.me/"))
      s = "t.me/" + s.substr(12);
    if (s.starts_with("t.me/+") || s.starts_with("t.me/joinchat/")) {
      auto hash = s.substr(s.find('/') + 1);
      if (hash.starts_with("joinchat/"))
        hash = hash.substr(9);
      else
        hash = hash.substr(1);
      if (hash.empty() || hash.size() > 64)
        return std::nullopt;
      for (char c : hash)
        if (!std::isalnum((unsigned char)c) && c != '_' && c != '-')
          return std::nullopt;
      return "https://t.me/+" + hash;
    }
    if (s.starts_with("t.me/"))
      s = s.substr(5);
    if (s.starts_with("@"))
      s = s.substr(1);
    if (auto q = s.find_first_of("/?"); q != std::string::npos)
      s.resize(q);
    if (s.size() < 4 || s.size() > 32 || !std::isalpha((unsigned char)s[0]))
      return std::nullopt;
    for (char c : s)
      if (!std::isalnum((unsigned char)c) && c != '_')
        return std::nullopt;
    return s;
  }
  explicit JoinChat(std::string t) : target(std::move(t)) {}
  void start(const Send &send) override {
    if (target.starts_with("https://t.me/+"))
      send(1, api::make_object<api::joinChatByInviteLink>(target));
    else
      send(0, api::make_object<api::searchPublicChat>(target));
  }
  api::int53 chat = 0;
  std::string title, type;
  bool reply(size_t tag, const api::Object &o, const Send &send) override {
    auto fail = [&](std::string why) {
      if (o.get_id() == api::error::ID)
        why += ": " + static_cast<const api::error &>(o).message_;
      result = "{\"joined\":false,\"reason\":" + quoteText(why) + "}";
      return true;
    };
    if (tag == 0) {
      if (o.get_id() != api::chat::ID)
        return fail("no public chat with that name");
      auto &c = static_cast<const api::chat &>(o);
      chat = c.id_;
      title = c.title_;
      type = chatType(c);
      send(1, api::make_object<api::joinChat>(chat));
      return false;
    }
    switch (o.get_id()) {
    case api::ok::ID:
    case api::chatJoinResultSuccess::ID: {
      if (o.get_id() == api::chatJoinResultSuccess::ID)
        chat = static_cast<const api::chatJoinResultSuccess &>(o).chat_id_;
      result = "{\"joined\":true,\"chat_id\":" +
               quoteText(std::to_string(chat)) +
               (title.empty() ? std::string()
                              : ",\"title\":" + quoteText(title) +
                                    ",\"type\":" + quoteText(type)) +
               ",\"note\":\"Joined. To read it, add it with admin_add_chat "
               "(chats permission).\"}";
      return true;
    }
    case api::chatJoinResultRequestSent::ID:
      result = "{\"joined\":false,\"requested\":true,\"note\":\"A join "
               "request was sent; an admin of the chat must accept it.\"}";
      return true;
    default:
      return fail("Telegram refused to join");
    }
  }
};

// Create a group. With members, a basic group with them (user IDs the
// account can see, e.g. from list_members); without, an empty supergroup.
// Gated by the owner's "groups" permission before it runs.
class CreateGroup : public Broker::Job {
  std::string title;
  std::vector<api::int53> members;

public:
  CreateGroup(std::string t, std::vector<api::int53> m)
      : title(std::move(t)), members(std::move(m)) {}
  void start(const Send &send) override {
    if (members.empty())
      send(0, api::make_object<api::createNewSupergroupChat>(
                  title, false, false, "", nullptr, 0, false));
    else
      send(0, api::make_object<api::createNewBasicGroupChat>(
                  std::vector<api::int53>(members), title, 0));
  }
  bool reply(size_t, const api::Object &o, const Send &) override {
    api::int53 chat = 0;
    size_t failed = 0;
    if (o.get_id() == api::chat::ID)
      chat = static_cast<const api::chat &>(o).id_;
    else if (o.get_id() == api::createdBasicGroupChat::ID) {
      auto &c = static_cast<const api::createdBasicGroupChat &>(o);
      chat = c.chat_id_;
      if (c.failed_to_add_members_)
        failed = c.failed_to_add_members_->failed_to_add_members_.size();
    }
    if (!chat) {
      std::string why = "Telegram refused to create the group";
      if (o.get_id() == api::error::ID)
        why += ": " + static_cast<const api::error &>(o).message_;
      result = "{\"created\":false,\"reason\":" + quoteText(why) + "}";
      return true;
    }
    result = "{\"created\":true,\"chat_id\":" +
             quoteText(std::to_string(chat)) + ",\"title\":" +
             quoteText(title) +
             (failed ? ",\"members_not_added\":" + std::to_string(failed)
                     : std::string()) +
             ",\"note\":\"Created. To read or send in it, add it with "
             "admin_add_chat.\"}";
    return true;
  }
};
} // namespace tg::jobs
