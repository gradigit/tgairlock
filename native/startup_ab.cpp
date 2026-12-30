// A/B benchmark: a restart of 50 chats whose history an earlier run saved,
// against a model of Telegram's rate limit (more than 10 history requests
// in 5 s: the next waits 25 s, as FLOOD_WAIT did live). 40 chats are quiet,
// 5 got new messages while the worker was down, and in 5 the newest message
// is a service message (a join), stored without text. 11 more (chats 10..20)
// have 5,000 messages of history, of which an earlier run saved only the
// newest page (it stopped before the window was loaded). And 11 (chats
// 21..31) have no message with text at all (service messages only), like
// the exchange support chats seen live. Uses only Feed's public
// API, so the same file builds against the previous feed.hpp (A) and the
// current one (B).
#include "feed.hpp"
#include <climits>
#include <filesystem>
#include <unistd.h>
#include <iostream>
#include <map>
using namespace tg;
namespace {
constexpr int chatCount = 50, busy = 5, service = 5; // chats 5..9
constexpr int deepFrom = 10, deepTo = 21;              // chats 10..20
bool isDeep(api::int53 chat) {
  int i = int(-chat - 100);
  return i >= deepFrom && i < deepTo;
}
bool isTextless(api::int53 chat) {
  int i = int(-chat - 100);
  return i >= 21 && i < 32;
}
constexpr api::int53 top = 1000; // newest saved message id per chat
Rules rulesFor(int i) {
  return Rules{1, {1, 2, Kind::group, Id(100 + i), 0, 1}, Mode::read_only};
}
bool hasService(api::int53 chat) {
  int i = int(-chat - 100);
  return i >= busy && i < busy + service;
}
api::object_ptr<api::message> message(api::int53 chat, api::int53 id) {
  auto m = api::make_object<api::message>();
  m->chat_id_ = chat;
  m->id_ = id;
  m->date_ = int32_t(History::unixSeconds()) - 1000 + int32_t(id % 1000);
  m->can_be_saved_ = true;
  if ((hasService(chat) && id == top + 1) || isTextless(chat)) {
    m->content_ = api::make_object<api::messageChatJoinByLink>();
    return m;
  }
  auto body = api::make_object<api::messageText>();
  body->text_ = api::make_object<api::formattedText>();
  body->text_->text_ = "m" + std::to_string(id);
  m->content_ = std::move(body);
  return m;
}
// Telegram's newest message in a chat.
api::int53 newestOf(api::int53 chat, bool restart) {
  if (hasService(chat))
    return top + 1;
  return restart && int(-chat - 100) < busy ? top + 3 : top;
}
struct Result {
  Id msToAllReadable = 0, msToCaughtUp = 0; // last history answer
  int historyRequests = 0, maxInFlight = 0, limited = 0;
};
// Runs one feed until every chat is readable. `restart` true: Telegram's
// newest message is `top` (quiet) or top + 3 (busy) and stores exist.
Result run(const std::string &dir, bool restart, bool stopWhenReadable = false) {
  std::vector<Feed::Entry> entries;
  for (int i = 0; i < chatCount; ++i)
    entries.push_back({"c" + std::to_string(i), rulesFor(i), {}, false, 0});
  std::map<Id, Feed::Request> outgoing;
  Feed f(1, std::move(entries),
         [&](Id id, Feed::Request q) { outgoing[id] = std::move(q); });
  f.saveHistory([&](const Feed::Entry &e) { return dir + "/" + e.alias; });
  Result r;
  Id now = 1;
  std::multimap<Id, std::pair<Id, api::object_ptr<api::Object>>> due;
  std::vector<Id> historySentAt;
  int inFlight = 0;
  auto answer = [&](Id ticket, Feed::Request &q) {
    api::object_ptr<api::Object> reply;
    Id delay = 20;
    if (getenv("AB_TRACE"))
      std::cerr << "t=" << now << " request " << q->get_id() << std::endl;
    switch (q->get_id()) {
    case api::getMe::ID: {
      auto me = api::make_object<api::user>();
      me->id_ = 1;
      reply = std::move(me);
      break;
    }
    case api::getChat::ID: {
      auto id = static_cast<api::getChat &>(*q).chat_id_;
      int i = int(-id - 100);
      auto c = api::make_object<api::chat>();
      c->id_ = id;
      c->type_ = api::make_object<api::chatTypeSupergroup>();
      (void)i;
      if (restart)
        c->last_message_ = message(id, newestOf(id, restart));
      reply = std::move(c);
      break;
    }
    case api::getChatHistory::ID: {
      auto &h = static_cast<api::getChatHistory &>(*q);
      ++r.historyRequests;
      ++inFlight;
      r.maxInFlight = std::max(r.maxInFlight, inFlight);
      // Rate limit model: over 10 history requests in the last 5 s waits.
      std::erase_if(historySentAt, [&](Id t) { return t + 5000 < now; });
      historySentAt.push_back(now);
      delay = historySentAt.size() > 10 ? 25000 : 150;
      if (delay > 150)
        ++r.limited;
      auto newest = newestOf(h.chat_id_, restart);
      auto from = h.from_message_id_ ? h.from_message_id_ - 1 : newest;
      auto page = api::make_object<api::messages>();
      auto oldest = isDeep(h.chat_id_) ? top - 5000 : top - 100;
      for (api::int53 id = from; id > from - 100 && id > oldest; --id)
        page->messages_.push_back(message(h.chat_id_, id));
      reply = std::move(page);
      break;
    }
    default:
      reply = api::make_object<api::error>(404, "Not Found");
    }
    due.emplace(now + delay, std::pair{ticket, std::move(reply)});
  };
  f.receive(0, api::updateAuthorizationState(
                   api::make_object<api::authorizationStateReady>()));
  f.receive(0, api::updateConnectionState(
                   api::make_object<api::connectionStateReady>()));
  for (; now < 600000; now += 50) {
    while (!due.empty() && due.begin()->first <= now) {
      auto node = due.extract(due.begin());
      if (node.mapped().second->get_id() == api::messages::ID) {
        --inFlight;
        r.msToCaughtUp = now;
      }
      f.receive(node.mapped().first, *node.mapped().second);
    }
    if (now % 250 == 1)
      f.poll(now);
    for (auto &[ticket, q] : std::exchange(outgoing, {}))
      answer(ticket, q);
    bool all = true;
    for (auto &e : f.scopes())
      all = all && f.visible(e);
    if (all && !r.msToAllReadable)
      r.msToAllReadable = now;
    if (all && stopWhenReadable) {
      // Stop once the short chats are fully saved, before the long
      // histories are: their saved copies stay incomplete.
      bool shortDone = true;
      for (auto &e : f.scopes())
        if (!isDeep(e.chat()))
          shortDone = shortDone && e.complete;
      if (shortDone)
        return r;
    }
    if (r.msToAllReadable && due.empty() && outgoing.empty() && inFlight == 0 &&
        now > r.msToAllReadable + 30000)
      return r; // readable, and nothing asked of Telegram for 30 s
  }
  return r;
}
} // namespace
int main(int argc, char **argv) {
  char folder[] = "/tmp/tgk-ab-XXXXXX"; // 0700, as saved history requires
  if (!mkdtemp(folder))
    return 1;
  char real[PATH_MAX];
  if (!realpath(folder, real))
    return 1;
  std::filesystem::path dir = real;
  auto first = run(dir.string(), false, true); // saves the newest pages
  if (!first.msToAllReadable) {
    std::cerr << "first run never became readable (history requests "
              << first.historyRequests << ")" << std::endl;
    return 1;
  }
  auto r = run(dir.string(), true);
  std::filesystem::remove_all(dir);
  std::cout << (argc > 1 ? argv[1] : "feed")
            << ": restart of 50 saved chats: all readable after "
            << r.msToAllReadable << " ms, caught up after " << r.msToCaughtUp
            << " ms (simulated), history requests " << r.historyRequests << ", most in flight " << r.maxInFlight
            << ", rate-limited " << r.limited << std::endl;
  // As a test: every chat readable within 5 s (simulated) of a restart.
  return r.msToAllReadable && r.msToAllReadable <= 5000 ? 0 : 1;
}
