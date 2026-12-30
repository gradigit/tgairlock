#include "agent_jobs.hpp"
#include "broker.hpp"
#include "directory.hpp"
#include "dispatch.hpp"
#include "feed.hpp"
#include "fixtures.hpp"
#include "permission_probe.hpp"
#include "test_preflight.hpp"
#include <climits>
#include <thread>
#include <unistd.h>
using namespace tg;

// Broker jobs run on the loop thread, ignore other ticket ranges and drop
// replies to jobs that timed out.
static void brokerJobs() {
  struct Echo : Broker::Job {
    void
    start(const std::function<void(size_t, Broker::Request)> &send) override {
      send(0, api::make_object<api::getMe>());
    }
    bool reply(size_t, const api::Object &o,
               const std::function<void(size_t, Broker::Request)> &) override {
      result = o.get_id() == api::user::ID ? "{\"ok\":true}" : "";
      return true;
    }
  };
  Broker b;
  std::vector<Broker::Id> sent;
  auto submit = [&](Broker::Id id, Broker::Request) { sent.push_back(id); };
  std::optional<std::string> out;
  std::thread asker(
      [&] { out = b.run(std::make_unique<Echo>(), std::chrono::seconds(5)); });
  while (sent.empty()) {
    b.poll(submit);
    std::this_thread::sleep_for(std::chrono::milliseconds(1));
  }
  CHECK(sent[0] >= Broker::base);
  CHECK(!b.receive(Directory::base + 1, api::ok(), submit));
  CHECK(!b.receive((Broker::Id(1) << 61) + 1, api::ok(), submit));
  api::user me;
  CHECK(b.receive(sent[0], me, submit));
  asker.join();
  CHECK(out && *out == "{\"ok\":true}");
  sent.clear();
  std::thread late([&] {
    out = b.run(std::make_unique<Echo>(), std::chrono::milliseconds(100));
  });
  while (sent.empty()) {
    b.poll(submit);
    std::this_thread::sleep_for(std::chrono::milliseconds(1));
  }
  late.join();
  CHECK(!out);
  CHECK(b.receive(sent[0], me, submit)); // claimed, but no longer delivered
  std::cout << "Broker jobs, ticket ranges and abandoned replies passed"
            << std::endl;
}
// The agent directory lists titled chats but never Saved Messages, the
// service account or secret chats, and ignores replies after a timeout.
static void chatDirectory() {
  Directory d(1);
  std::vector<std::pair<Directory::Id, int>> sent;
  auto submit = [&](Directory::Id id, Directory::Request q) {
    sent.emplace_back(id, q->get_id());
  };
  CHECK(!d.query(std::chrono::milliseconds(20)));
  d.poll(submit);
  CHECK(sent.empty());
  std::optional<std::vector<Directory::Item>> result;
  std::thread asker([&] { result = d.query(std::chrono::seconds(5)); });
  while (sent.empty()) {
    d.poll(submit);
    std::this_thread::sleep_for(std::chrono::milliseconds(1));
  }
  CHECK(sent[0].second == api::getChats::ID &&
        sent[0].first >= Directory::base);
  CHECK(!d.receive(5, api::ok(), submit));
  // Delivery and collector tickets must never be claimed by the directory.
  CHECK(!d.receive((Directory::Id(1) << 61) + 1, api::ok(), submit));
  CHECK(!d.receive((Directory::Id(1) << 61) + INT32_MAX, api::ok(), submit));
  CHECK(!d.receive((Directory::Id(1) << 60) + 7, api::ok(), submit));
  CHECK(!d.receive(Broker::base + 1, api::ok(), submit));
  CHECK(!d.receive(Broker::base + 5 * Broker::span, api::ok(), submit));
  api::chats list;
  list.chat_ids_ = {-100, 1, 777000, -200, 5, -300};
  CHECK(d.receive(sent[0].first, list, submit));
  CHECK(sent.size() == 7);
  auto chat = [](int64_t id, api::object_ptr<api::ChatType> type,
                 std::string title) {
    api::chat c;
    c.id_ = id;
    c.type_ = std::move(type);
    c.title_ = std::move(title);
    return c;
  };
  d.receive(sent[1].first,
            chat(-100, api::make_object<api::chatTypeSupergroup>(7, false),
                 "Team \"A\""),
            submit);
  d.receive(sent[2].first,
            chat(1, api::make_object<api::chatTypePrivate>(1), "Me"), submit);
  d.receive(sent[3].first,
            chat(777000, api::make_object<api::chatTypePrivate>(777000), "TG"),
            submit);
  d.receive(sent[4].first,
            chat(-200, api::make_object<api::chatTypeSecret>(3, 4), "Secret"),
            submit);
  d.receive(sent[5].first,
            chat(5, api::make_object<api::chatTypePrivate>(5), "Bob"), submit);
  d.receive(sent[6].first, api::error(400, "Chat not found"), submit);
  asker.join();
  CHECK(result && result->size() == 2);
  CHECK((*result)[0].id == -100 && (*result)[0].type == "supergroup" &&
        (*result)[0].title == "Team \"A\"");
  CHECK((*result)[1].id == 5 && (*result)[1].type == "private");
  // A reply from an abandoned request cannot complete a later one.
  sent.clear();
  std::thread late([&] { result = d.query(std::chrono::milliseconds(200)); });
  while (sent.empty()) {
    d.poll(submit);
    std::this_thread::sleep_for(std::chrono::milliseconds(1));
  }
  late.join();
  CHECK(!result);
  api::chats empty;
  CHECK(d.receive(sent[0].first, empty, submit));
  std::cout
      << "Agent chat directory filtering, timeout and stale replies passed"
      << std::endl;
}
// Unchanged protection settings (repeated when full chat info loads) must
// not hide a visible chat; turning protection on must.
static void repeatedSettings() {
  Rules r{1, {1, 2, Kind::user, 9, 0, 1}, Mode::read_only};
  std::vector<Feed::Entry> entries;
  entries.push_back({"direct", r, {}});
  Id ticket = 0;
  int kind = 0;
  Feed f(1, std::move(entries), [&](Id id, Feed::Request q) {
    ticket = id;
    kind = q->get_id();
  });
  f.poll(1);
  f.receive(0, api::updateAuthorizationState(
                   api::make_object<api::authorizationStateReady>()));
  f.receive(0, api::updateConnectionState(
                   api::make_object<api::connectionStateReady>()));
  api::user me;
  me.id_ = 1;
  f.receive(ticket, me);
  api::chat chat;
  chat.id_ = 9;
  chat.type_ = api::make_object<api::chatTypePrivate>(9);
  chat.permissions_ = api::make_object<api::chatPermissions>();
  f.receive(ticket, chat);
  f.receive(ticket, api::messages());
  CHECK(f.visible(f.scopes().front()));
  kind = 0;
  api::updateChatHasProtectedContent off;
  off.chat_id_ = 9;
  f.receive(0, off);
  api::updateChatMessageAutoDeleteTime none;
  none.chat_id_ = 9;
  f.receive(0, none);
  CHECK(f.visible(f.scopes().front()) && kind == 0);
  api::updateChatHasProtectedContent on;
  on.chat_id_ = 9;
  on.has_protected_content_ = true;
  f.receive(0, on);
  CHECK(!f.visible(f.scopes().front()) && kind == api::getChat::ID);
  std::cout << "Repeated chat settings keep access; protection hides it passed"
            << std::endl;
}
// A fresh session reports unknown chats until the main chat list loads.
static void unknownChat() {
  for (bool exists : {true, false}) {
    Rules r{1, {1, 2, Kind::user, 9, 0, 1}, Mode::read_only};
    std::vector<Feed::Entry> entries;
    entries.push_back({"direct", r, {}});
    Id ticket = 0;
    int kind = 0;
    Feed f(1, std::move(entries), [&](Id id, Feed::Request q) {
      ticket = id;
      kind = q->get_id();
    });
    f.poll(1);
    f.receive(0, api::updateAuthorizationState(
                     api::make_object<api::authorizationStateReady>()));
    f.receive(0, api::updateConnectionState(
                     api::make_object<api::connectionStateReady>()));
    api::user me;
    me.id_ = 1;
    f.receive(ticket, me);
    CHECK(kind == api::getChat::ID);
    api::error missing(400, "Chat not found");
    f.receive(ticket, missing);
    CHECK(kind == api::loadChats::ID && f.takeNotes().empty());
    f.receive(ticket, api::ok());
    CHECK(kind == api::loadChats::ID);
    if (exists) {
      // The chat appears in a page of the list: paging stops there, without
      // asking for more pages, and the chat is looked up again.
      auto seen = api::make_object<api::chat>();
      seen->id_ = 9;
      f.receive(0, api::updateNewChat(std::move(seen)));
      f.receive(ticket, api::ok());
    } else
      f.receive(ticket, api::error(404, "Not Found"));
    CHECK(kind == api::getChat::ID);
    if (!exists) {
      f.receive(ticket, missing);
      auto notes = f.takeNotes();
      CHECK(notes.size() == 1 && notes[0].find("direct") != std::string::npos);
      CHECK(!f.visible(f.scopes().front()));
      continue;
    }
    api::chat chat;
    chat.id_ = 9;
    chat.type_ = api::make_object<api::chatTypePrivate>(9);
    chat.permissions_ = api::make_object<api::chatPermissions>();
    f.receive(ticket, chat);
    f.receive(ticket, api::messages());
    CHECK(f.visible(f.scopes().front()));
  }
  Rules r{1, {1, 2, Kind::user, 9, 0, 1}, Mode::read_only};
  std::vector<Feed::Entry> entries;
  entries.push_back({"direct", r, {}});
  Id ticket = 0;
  Feed f(1, std::move(entries), [&](Id id, Feed::Request) { ticket = id; });
  f.poll(1);
  f.receive(0, api::updateAuthorizationState(
                   api::make_object<api::authorizationStateReady>()));
  f.receive(0, api::updateConnectionState(
                   api::make_object<api::connectionStateReady>()));
  api::user other;
  other.id_ = 5;
  f.receive(ticket, other);
  auto notes = f.takeNotes();
  CHECK(notes.size() == 1 &&
        notes[0].find("does not match") != std::string::npos);
}
static void directProbe() {
  for (std::string mode : {"free", "paid", "wrong", "blocked"}) {
    Rules r{1, {1, 2, Kind::user, 9, 0, 1}, Mode::read_only};
    std::vector<Feed::Entry> entries;
    entries.push_back({"direct", r, {}});
    Id ticket = 0;
    Feed f(1, std::move(entries), [&](Id id, Feed::Request) { ticket = id; });
    f.poll(1);
    f.receive(0, api::updateAuthorizationState(
                     api::make_object<api::authorizationStateReady>()));
    f.receive(0, api::updateConnectionState(
                     api::make_object<api::connectionStateReady>()));
    api::user me;
    me.id_ = 1;
    f.receive(ticket, me);
    auto chat = api::make_object<api::chat>();
    chat->id_ = 9;
    chat->type_ = api::make_object<api::chatTypePrivate>(9);
    chat->permissions_ = api::make_object<api::chatPermissions>();
    chat->permissions_->can_send_basic_messages_ = true;
    f.receive(ticket, *chat);
    f.receive(ticket, api::messages());
    CHECK(f.visible(f.scopes().front()));
    std::map<Id, Collector::Request> queue;
    PermissionProbe probe(5, r.scope, [&](Id key, Collector::Request q) {
      queue.emplace(key, std::move(q));
    });
    CHECK(!probe.poll(f, 1000, 1) && queue.size() == 1);
    std::optional<bool> result;
    bool checked = false;
    while (!queue.empty()) {
      auto node = queue.extract(queue.begin());
      auto &q = *node.mapped();
      Collector::Result o;
      switch (q.get_id()) {
      case api::getAuthorizationState::ID:
        o = api::make_object<api::authorizationStateReady>();
        break;
      case api::getMe::ID:
      case api::getUser::ID: {
        bool self = q.get_id() == api::getMe::ID;
        if (!self)
          CHECK(static_cast<api::getUser &>(q).user_id_ == 9);
        auto user = api::make_object<api::user>();
        user->id_ = self ? 1 : mode == "wrong" ? 10 : 9;
        user->type_ = api::make_object<api::userTypeRegular>();
        user->have_access_ = true;
        o = std::move(user);
        break;
      }
      case api::getChat::ID:
        CHECK(static_cast<api::getChat &>(q).chat_id_ == 9);
        o = std::move(chat);
        break;
      case api::canSendMessageToUser::ID: {
        auto &check = static_cast<api::canSendMessageToUser &>(q);
        CHECK(check.user_id_ == 9 && !check.only_local_);
        checked = true;
        if (mode == "paid")
          o = api::make_object<
              api::canSendMessageToUserResultUserHasPaidMessages>(1);
        else if (mode == "blocked")
          o = api::make_object<
              api::canSendMessageToUserResultUserRestrictsNewChats>();
        else
          o = api::make_object<api::canSendMessageToUserResultOk>();
        break;
      }
      default:
        CHECK(false);
      }
      CHECK(probe.receive(5, node.key(), o, f, 2));
      result = probe.poll(f, 1000, 2);
    }
    CHECK(checked && result && *result == (mode == "free"));
    CHECK(f.visible(f.scopes().front()) &&
          f.scopes().front().rules.visibility == Mode::read_only);
  }
  std::cout << "Read-only direct permission check, paid peer, restricted user "
               "and wrong identity passed\n";
}
// Saved history across restarts: the first run is interrupted after one
// page; the next run catches up from the newest message to what is stored,
// then resumes below the stored range until the chat start; a third run
// needs only the catch-up page. Hiding the chat deletes its file.
// The ID check asks in batches of 100 and fails as a whole when any batch
// cannot be answered.
static void checkMessagesJob() {
  for (bool fail : {false, true}) {
    std::vector<api::int53> ids;
    for (api::int53 i = 1; i <= 250; ++i)
      ids.push_back(i);
    std::vector<std::string> applied; // alias per answered batch
    jobs::CheckMessages job(
        {{"a", -3, ids}, {"b", -4, {7, 8}}},
        [&](const jobs::CheckMessages::Batch &b, const api::messages &got)
            -> std::optional<size_t> {
          applied.push_back(b.alias);
          CHECK(got.messages_.size() == b.ids.size());
          return 1;
        });
    std::vector<std::tuple<size_t, api::int53, size_t>> sent;
    job.start([&](size_t tag, Broker::Request q) {
      CHECK(q->get_id() == api::getMessages::ID);
      auto &m = static_cast<api::getMessages &>(*q);
      sent.emplace_back(tag, m.chat_id_, m.message_ids_.size());
    });
    // Every batch of every chat goes out at once: 100, 100, 50, then 2.
    CHECK(sent.size() == 4 && std::get<2>(sent[0]) == 100 &&
          std::get<2>(sent[2]) == 50 && std::get<1>(sent[3]) == -4 &&
          std::get<2>(sent[3]) == 2);
    for (size_t k = 0; k < sent.size(); ++k) {
      bool done;
      if (fail && k == 1)
        done = job.reply(std::get<0>(sent[k]), api::error(420, "FLOOD_WAIT_9"),
                         {});
      else {
        api::messages got;
        for (size_t i = 0; i < std::get<2>(sent[k]); ++i)
          got.messages_.push_back(nullptr);
        done = job.reply(std::get<0>(sent[k]), got, {});
      }
      CHECK(done == (k == 3));
    }
    CHECK(fail ? job.result.empty() : job.result == "{\"dropped\":4}");
  }
  std::cout << "Message ID check: all chats at once in batches of 100, a "
               "failed batch fails the check, passed"
            << std::endl;
}
// A chat whose saved messages all lack text (service messages, captionless
// media, protected content) is saved too: readable at once after a restart,
// with no history request when nothing newer exists.
static void textlessSaved() {
  char folder[] = "/tmp/tgk-feed-XXXXXX";
  CHECK(mkdtemp(folder));
  char real[PATH_MAX];
  CHECK(realpath(folder, real));
  auto path = std::string(real) + "/0.sqlite";
  auto service = [](api::int53 id) {
    auto m = api::make_object<api::message>();
    m->chat_id_ = -3;
    m->id_ = id;
    m->date_ = int32_t(History::unixSeconds()) - 100;
    m->topic_id_ = api::make_object<api::messageTopicForum>(4);
    m->content_ = api::make_object<api::messageChatJoinByLink>();
    return m;
  };
  for (int run = 0; run < 2; ++run) {
    std::vector<Feed::Entry> entries;
    entries.push_back({"quiet", rules, {}, false, 0});
    std::map<Id, Feed::Request> requests;
    Feed f(1, std::move(entries),
           [&](Id id, Feed::Request r) { requests[id] = std::move(r); });
    f.saveHistory([&](const Feed::Entry &) { return path; });
    auto next = [&](int kind) {
      CHECK(requests.size() == 1 && requests.begin()->second->get_id() == kind);
      auto n = requests.extract(requests.begin());
      return n.key();
    };
    f.receive(0, api::updateAuthorizationState(
                     api::make_object<api::authorizationStateReady>()));
    f.receive(0, api::updateConnectionState(
                     api::make_object<api::connectionStateReady>()));
    api::user me;
    me.id_ = 1;
    f.receive(next(api::getMe::ID), me);
    api::chat c;
    c.id_ = -3;
    c.type_ = api::make_object<api::chatTypeSupergroup>();
    c.last_message_ = service(6);
    f.receive(next(api::getChat::ID), c);
    if (run == 0) {
      api::messages page;
      page.messages_.push_back(service(6));
      page.messages_.push_back(service(5));
      f.receive(next(api::getChatHistory::ID), page);
      f.receive(next(api::getChatHistory::ID), api::messages());
    } else
      CHECK(requests.empty()); // nothing asked of Telegram
    CHECK(f.visible(f.scopes().front()));
  }
  History::removeFiles(path);
  rmdir(real);
  std::cout << "A saved chat without text is readable at once, passed"
            << std::endl;
}
// History requests are paced: never more than two in flight, the rest wait
// and go out as answers arrive.
static void historyPacing() {
  std::vector<Feed::Entry> entries;
  for (int i = 0; i < 4; ++i) {
    auto r = rules;
    r.scope.peer += i;
    entries.push_back({"c" + std::to_string(i), r, {}});
  }
  std::map<Id, Feed::Request> requests;
  Feed f(1, std::move(entries),
         [&](Id id, Feed::Request q) { requests[id] = std::move(q); });
  auto take = [&](int kind) {
    std::vector<Id> out;
    for (auto it = requests.begin(); it != requests.end();)
      if (it->second->get_id() == kind) {
        out.push_back(it->first);
        it = requests.erase(it);
      } else
        ++it;
    return out;
  };
  f.receive(0, api::updateAuthorizationState(
                   api::make_object<api::authorizationStateReady>()));
  f.receive(0, api::updateConnectionState(
                   api::make_object<api::connectionStateReady>()));
  api::user me;
  me.id_ = 1;
  f.receive(take(api::getMe::ID).at(0), me);
  auto chats = take(api::getChat::ID);
  CHECK(chats.size() == 4);
  for (int i = 0; i < 4; ++i) {
    api::chat c;
    c.id_ = -api::int53(rules.scope.peer + i);
    c.type_ = api::make_object<api::chatTypeSupergroup>();
    f.receive(chats[i], c);
  }
  auto first = take(api::getChatHistory::ID);
  CHECK(first.size() == 2 && requests.empty());
  f.receive(first[0], api::messages());
  auto next = take(api::getChatHistory::ID);
  CHECK(next.size() == 1);
  f.receive(first[1], api::messages());
  f.receive(next[0], api::messages());
  auto last = take(api::getChatHistory::ID);
  CHECK(last.size() == 1);
  f.receive(last[0], api::messages());
  for (auto &e : f.scopes())
    CHECK(f.visible(e));
  std::cout << "History requests paced, at most two in flight, passed"
            << std::endl;
}
static void savedBackfill() {
  char folder[] = "/tmp/tgk-feed-XXXXXX";
  CHECK(mkdtemp(folder));
  char real[PATH_MAX];
  CHECK(realpath(folder, real));
  auto path = std::string(real) + "/0.sqlite";
  auto message = [](api::int53 id, std::string text) {
    auto m = api::make_object<api::message>();
    m->chat_id_ = -3;
    m->id_ = id;
    m->date_ = History::unixSeconds() - 100 + int(id);
    m->can_be_saved_ = true;
    m->topic_id_ = api::make_object<api::messageTopicForum>(4);
    auto body = api::make_object<api::messageText>();
    body->text_ = api::make_object<api::formattedText>();
    body->text_->text_ = std::move(text);
    m->content_ = std::move(body);
    return m;
  };
  // Returns the requested history offsets of one run; `pages` answers them.
  auto run = [&](std::vector<std::vector<api::int53>> pages,
                 bool hideAtEnd = false, api::int53 newest = 0,
                 std::function<void(Feed &)> after = {}) {
    std::vector<Feed::Entry> entries;
    entries.push_back({"saved", rules, {}, false, 0}); // all history
    std::map<Id, Feed::Request> requests;
    Feed f(1, std::move(entries),
           [&](Id id, Feed::Request r) { requests[id] = std::move(r); });
    f.saveHistory([&](const Feed::Entry &) { return path; });
    auto next = [&](int expected) {
      CHECK(requests.size() == 1);
      auto n = requests.extract(requests.begin());
      CHECK(n.mapped()->get_id() == expected);
      return std::pair{n.key(), std::move(n.mapped())};
    };
    f.receive(0, api::updateAuthorizationState(
                     api::make_object<api::authorizationStateReady>()));
    f.receive(0, api::updateConnectionState(
                     api::make_object<api::connectionStateReady>()));
    api::user me;
    me.id_ = 1;
    f.receive(next(api::getMe::ID).first, me);
    api::chat c;
    c.id_ = -3;
    c.type_ = api::make_object<api::chatTypeSupergroup>();
    if (newest)
      c.last_message_ = message(newest, "m" + std::to_string(newest));
    bool hadSaved = access(path.c_str(), F_OK) == 0;
    f.receive(next(api::getChat::ID).first, c);
    // Any saved history: readable before Telegram sends a page.
    CHECK(f.visible(f.scopes().front()) == hadSaved);
    std::vector<api::int53> offsets;
    Id now = 0;
    for (auto &ids : pages) {
      if (requests.empty())
        break;
      auto [ticket, request] = next(api::getChatHistory::ID);
      offsets.push_back(
          static_cast<api::getChatHistory &>(*request).from_message_id_);
      if (ids == std::vector<api::int53>{-1}) {
        // Telegram refuses this page (rate limit): asked again 30 s later.
        f.receive(ticket, api::error(429, "Too Many Requests"));
        CHECK(requests.empty());
        f.poll(now + 29000);
        CHECK(requests.empty());
        f.poll(now += 30001);
        continue;
      }
      if (ids == std::vector<api::int53>{-2}) {
        // No answer (TDLib waiting out a rate limit): the chat stays
        // readable and is not reloaded; the page is asked again later, and
        // a late answer to the first request is then ignored.
        // Poll every second, as the account loop does (a longer gap reads
        // as a stalled loop and resynchronizes everything).
        for (Id until = now + 120002; now < until;) {
          f.poll(now += 1000);
          if (requests.size())
            break;
          CHECK(f.visible(f.scopes().front()));
        }
        CHECK(now >= 120000 && requests.size() == 1 &&
              requests.begin()->second->get_id() == api::getChatHistory::ID);
        api::messages late;
        late.messages_.push_back(message(20, "m20"));
        f.receive(ticket, late);
        CHECK(requests.size() == 1);
        continue;
      }
      api::messages page;
      for (auto id : ids)
        page.messages_.push_back(message(id, "m" + std::to_string(id)));
      f.receive(ticket, page);
    }
    CHECK(f.visible(f.scopes().front()));
    if (pages.empty())
      CHECK(requests.empty()); // nothing asked of Telegram
    if (after)
      after(f);
    auto read = *f.scopes().front().view->read(rules.scope, {}, 100);
    if (hideAtEnd)
      CHECK(f.revokeSlot(0));
    return std::pair{offsets, read};
  };
  using V = std::vector<api::int53>;
  // Run 1: newest page 30..21, then Telegram stops answering (the next
  // request stays open when the worker stops).
  auto [first, read1] = run({{30, 29, 28, 27, 26, 25, 24, 23, 22, 21}});
  CHECK(first == V{0} && read1.contains("m21") && !read1.contains("m20"));
  // Run 2: new messages 32, 31 arrived; the catch-up page reaches the stored
  // top (30), then loading resumes below the stored bottom (21) to the start;
  // a refused page is asked again.
  auto [second, read2] = run({{32, 31, 30, 29}, {-1}, {-2}, {20, 19}, {}});
  CHECK(second == (V{0, 21, 21, 21, 19}));
  CHECK(read2.contains("m32") && read2.contains("m25") && read2.contains("m19"));
  // Run 3: the whole window is saved and Telegram's newest message (32) is
  // saved too: readable at once, no history request at all. Saved messages
  // are then checked by ID: 20 is gone on Telegram (dropped), 19 edited.
  auto [quiet, readQuiet] = run({}, false, 32, [&](Feed &f) {
    auto &view = *f.scopes().front().view;
    CHECK(view.needsCheck(19) && view.needsCheck(32) && !view.needsCheck(33));
    api::messages got;
    got.messages_.push_back(nullptr);
    got.messages_.push_back(message(19, "m19 edited"));
    auto r = f.applyCheck("saved", {20, 19}, got);
    CHECK(r && r->first == 1 && r->second == 1);
    CHECK(!view.needsCheck(20) && !view.needsCheck(19) && view.needsCheck(21));
    api::messages wrong; // an answer that does not match is refused
    CHECK(!f.applyCheck("saved", {21}, wrong));
    api::messages other; // a different message in its place: refused
    other.messages_.push_back(message(22, "m22"));
    CHECK(!f.applyCheck("saved", {21}, other) && view.needsCheck(21));
  });
  CHECK(quiet.empty() && !readQuiet.contains("\"m20\"") &&
        readQuiet.contains("m19 edited") && readQuiet.contains("m32"));
  // Run 4: Telegram's newest message (33) is not saved: one catch-up page.
  auto [third, read3] = run({{33, 32}, {}}, true, 33);
  CHECK(third == V{0} && read3.contains("m33") && read3.contains("m19"));
  // Hidden: the saved file is gone.
  CHECK(access(path.c_str(), F_OK) != 0);
  rmdir(real);
  std::cout << "Saved history resumes an interrupted load across restarts "
               "and hiding deletes it passed"
            << std::endl;
}
int main() {
  checkMessagesJob();
  textlessSaved();
  historyPacing();
  savedBackfill();
  repeatedSettings();
  brokerJobs();
  chatDirectory();
  unknownChat();
  directProbe();
  std::map<Id, Feed::Request> requests;
  std::vector<Feed::Entry> entries;
  entries.push_back({"approved", rules, {}});
  auto hidden = rules;
  hidden.visibility = Mode::hidden;
  hidden.scope.peer++;
  entries.push_back({"hidden", hidden, {}});
  int dispatched = 0;
  Outbox box(":memory:", rules, [&](const Action &a) {
    Dispatch dispatch(a, fingerprint(a), "");
    CHECK(dispatch.request->get_id() == api::addMessageReaction::ID);
    auto &reaction = static_cast<api::addMessageReaction &>(*dispatch.request);
    CHECK(reaction.chat_id_ == -3 && reaction.message_id_ == 20);
    ++dispatched;
    return Status{State::sent, 321};
  });
  Feed f(
      1, std::move(entries),
      [&](Id id, Feed::Request r) { requests[id] = std::move(r); },
      [&](auto &event) { box.automate(event, 42, 1000); },
      [&](Scope scope, Id id) { box.invalidateSource(scope, id); });
  // Older history pages: the fixture has none, so answer them empty.
  auto olderPages = [&] {
    for (bool found = true; found;) {
      found = false;
      for (auto it = requests.begin(); it != requests.end(); ++it)
        if (it->second->get_id() == api::getChatHistory::ID &&
            static_cast<api::getChatHistory &>(*it->second).from_message_id_) {
          auto id = it->first;
          requests.erase(it);
          f.receive(id, api::messages());
          found = true;
          break;
        }
    }
  };
  auto next = [&](int expected) {
    olderPages();
    CHECK(requests.size() == 1);
    auto n = requests.extract(requests.begin());
    CHECK(n.mapped()->get_id() == expected);
    return n.key();
  };
  auto &e = f.scopes().front();
  api::updateAuthorizationState auth(
      api::make_object<api::authorizationStateReady>());
  api::updateConnectionState up(api::make_object<api::connectionStateReady>());
  api::updateConnectionState down(
      api::make_object<api::connectionStateConnecting>());
  f.receive(0, auth);
  CHECK(requests.empty());
  f.receive(0, up);
  api::user me;
  me.id_ = 2;
  f.receive(next(api::getMe::ID), me);
  CHECK(!f.visible(e) && requests.empty());
  me.id_ = 1;
  f.receive(0, up);
  f.receive(next(api::getMe::ID), me);
  api::chat c;
  c.id_ = -3;
  c.type_ = api::make_object<api::chatTypeSupergroup>();
  f.receive(next(api::getChat::ID), c);
  auto stale = next(api::getChatHistory::ID);
  f.receive(0, down);
  f.receive(0, up);
  f.receive(next(api::getMe::ID), me);
  f.receive(next(api::getChat::ID), c);
  auto history = next(api::getChatHistory::ID);
  api::messages page;
  auto m = api::make_object<api::message>();
  m->chat_id_ = -3;
  m->id_ = 17;
  m->date_ = History::unixSeconds();
  m->can_be_saved_ = true;
  m->topic_id_ = api::make_object<api::messageTopicForum>(4);
  auto body = api::make_object<api::messageText>();
  body->text_ = api::make_object<api::formattedText>();
  body->text_->text_ = "old text";
  m->content_ = std::move(body);
  page.messages_.push_back(std::move(m));
  f.poll(1);
  std::map<Id, Collector::Request> checks;
  auto enqueue = [&](Id id, Collector::Request request) {
    checks.emplace(id, std::move(request));
  };
  PermissionProbe diagnostic(5, support, enqueue);
  CHECK(!diagnostic.poll(f, 1000, 1) && checks.empty());
  f.receive(stale, page);
  CHECK(!f.visible(e));
  api::updateDeleteMessages del;
  del.chat_id_ = -3;
  del.message_ids_ = {17};
  CHECK(box.propose(reply, 1).state == State::instruction);
  f.receive(0, del);
  CHECK(box.inspect(support, reply.task.id, 2).state == State::cancelled);
  f.receive(history, page);
  CHECK(f.visible(e) && !e.view->read(support)->contains("old"));
  PermissionProbe other(5, hidden.scope, enqueue);
  CHECK(!other.poll(f, 1000, 1) && checks.empty());
  CHECK(!diagnostic.poll(f, 1000, 1) && checks.size() == 1);
  auto exercise = [&](PermissionProbe &probe, bool paid) {
    Task t{support, 1, Op::send, 0, false};
    auto fixture = testPreflight(t, 1000);
    if (paid)
      fixture.details->outgoing_paid_message_star_count_ = 1;
    std::optional<bool> result;
    while (!checks.empty()) {
      auto node = checks.extract(std::prev(checks.end()));
      auto reply = fixtureResponse(*node.mapped(), fixture);
      CHECK(reply);
      CHECK(probe.receive(5, node.key(), reply, f, 2));
      result = probe.poll(f, 1000, 2);
    }
    CHECK(result && *result == !paid);
    CHECK(!probe.poll(f, 1000, 3) && checks.empty());
  };
  exercise(diagnostic, false);
  PermissionProbe paid(5, support, enqueue);
  CHECK(!paid.poll(f, 1000, 2));
  exercise(paid, true);
  PermissionProbe timeout(5, support, enqueue);
  CHECK(!timeout.poll(f, 1000, 2) && !checks.empty());
  CHECK(timeout.poll(f, 1001, 1002) == false);
  checks.clear();
  PermissionProbe disconnected(5, support, enqueue);
  CHECK(!disconnected.poll(f, 1000, 2));
  Collector::Result lost = api::make_object<api::updateConnectionState>(
      api::make_object<api::connectionStateConnecting>());
  CHECK(!disconnected.receive(5, 0, lost, f, 3) && lost);
  CHECK(disconnected.poll(f, 1000, 3) == false);
  CHECK(dispatched == 0);
  std::cout << "One-shot text permission diagnostics, denied peer, paid, "
               "expiry and disconnect passed\n";
  auto &row = *page.messages_[0];
  row.id_ = 18;
  api::updateMessageEdited edit;
  edit.chat_id_ = -3;
  edit.message_id_ = 18;
  auto draft = reply;
  draft.task.id = 66;
  draft.task.target = 18;
  CHECK(box.propose(draft, 1).state == State::instruction);
  api::updateMessageContent content;
  content.message_id_ = 18;
  content.chat_id_ = -4;
  f.receive(0, content);
  CHECK(box.inspect(support, 66, 2).state == State::instruction);
  content.chat_id_ = -3;
  f.receive(0, content);
  next(api::getMessage::ID);
  CHECK(box.inspect(support, 66, 2).state == State::cancelled);
  draft.task.id = 67;
  CHECK(box.propose(draft, 1).state == State::instruction);
  f.receive(0, edit);
  CHECK(box.inspect(support, 67, 2).state == State::cancelled);
  auto older = next(api::getMessage::ID);
  f.receive(0, edit);
  auto newer = next(api::getMessage::ID);
  f.receive(newer, row);
  CHECK(e.view->read(support)->contains("old"));
  del.message_ids_ = {18};
  f.receive(0, del);
  f.receive(older, row);
  CHECK(!e.view->read(support)->contains("old"));
  api::updateNewMessage update;
  update.message_ = std::move(page.messages_[0]);
  row.sender_id_ = api::make_object<api::messageSenderUser>(42);
  row.date_ = 995;
  static_cast<api::messageText &>(*row.content_).text_->text_ = "/like";
  f.receive(0, update); // deleted id
  row.id_ = 19;
  row.is_outgoing_ = true;
  f.receive(0, update);
  row.is_outgoing_ = false;
  row.topic_id_ = api::make_object<api::messageTopicForum>(5);
  f.receive(0, update);
  CHECK(dispatched == 0);
  row.id_ = 20;
  row.topic_id_ = api::make_object<api::messageTopicForum>(4);
  f.receive(0, update);
  f.receive(0, update);
  CHECK(dispatched == 1);
  f.poll(1000);
  CHECK(f.fresh(2999) && !f.fresh(3000));
  f.receive(0, edit);
  auto beforePause = next(api::getMessage::ID);
  f.poll(3000);
  CHECK(!f.visible(e) && !e.view);
  auto pendingAuth = next(api::getAuthorizationState::ID);
  f.receive(beforePause, row);
  CHECK(!f.visible(e) && requests.empty());
  // Normal polling continues while each outstanding request is lost.
  Id clock = 3000;
  auto expireRequest = [&] {
    for (int i = 0; i < 9; ++i) {
      f.poll(clock += 1000);
      CHECK(!f.visible(e) && !e.view && requests.empty());
    }
    f.poll(clock += 1000);
    CHECK(!f.visible(e) && !e.view);
    return next(api::getAuthorizationState::ID);
  };
  auto retryAuth = expireRequest();
  f.receive(pendingAuth, api::authorizationStateReady());
  CHECK(requests.empty());
  f.receive(retryAuth, api::authorizationStateReady());
  auto lostProbe = next(api::testNetwork::ID);
  auto retryProbe = expireRequest();
  f.receive(lostProbe, api::ok());
  CHECK(requests.empty());
  f.receive(retryProbe, api::authorizationStateReady());
  f.receive(next(api::testNetwork::ID), api::ok());
  auto lostIdentity = next(api::getMe::ID);
  auto retryIdentity = expireRequest();
  f.receive(lostIdentity, me);
  CHECK(!f.visible(e) && requests.empty());
  f.receive(retryIdentity, api::authorizationStateReady());
  auto probe = next(api::testNetwork::ID);
  f.receive(0, down);
  f.receive(probe, api::ok());
  CHECK(requests.empty());
  CHECK(!f.visible(e) && !e.view);
  f.receive(0, up);
  f.receive(next(api::getAuthorizationState::ID),
            api::authorizationStateReady());
  f.receive(next(api::testNetwork::ID), api::ok());
  auto last = next(api::getMe::ID);
  f.receive(last, me);
  auto lostChat = next(api::getChat::ID);
  for (int i = 0; i < 10; ++i)
    f.poll(clock += 1000);
  auto newChat = next(api::getChat::ID);
  f.receive(lostChat, c);
  CHECK(requests.empty() && !e.view);
  f.receive(newChat, c);
  // A first page gets 90 s (it may be waiting out a rate limit).
  auto lostPage = next(api::getChatHistory::ID);
  for (int i = 0; i < 89; ++i) {
    f.poll(clock += 1000);
    CHECK(requests.empty());
  }
  f.poll(clock += 1000);
  f.receive(lostPage, page);
  CHECK(!f.visible(e) && !e.view);
  f.receive(next(api::getChat::ID), c);
  f.receive(next(api::getChatHistory::ID), api::messages());
  CHECK(f.visible(e));
  for (int i = 0; i < 256; ++i) {
    edit.message_id_ = 1000 + i;
    f.receive(0, edit);
  }
  CHECK(requests.size() == 256);
  auto late = requests.begin()->first;
  requests.clear();
  for (int i = 0; i < 10; ++i)
    f.poll(clock += 1000);
  CHECK(requests.size() == 8);
  row.id_ = 1000;
  row.date_ = History::unixSeconds();
  auto &bodyText = static_cast<api::messageText &>(*row.content_).text_->text_;
  bodyText = "expired";
  f.receive(late, row);
  CHECK(!e.view->read(support)->contains("expired"));
  bodyText = "latest";
  f.receive(0, update);
  bodyText = "superseded";
  f.receive(requests.begin()->first, row);
  CHECK(e.view->read(support)->contains("latest"));
  requests.clear();
  for (int i = 0; i < 10; ++i)
    f.poll(clock += 1000);
  CHECK(requests.empty());
  edit.message_id_ = 2000;
  f.receive(0, edit);
  auto deletedRefresh = next(api::getMessage::ID);
  del.message_ids_ = {2000};
  f.receive(0, del);
  for (int i = 0; i < 10; ++i)
    f.poll(clock += 1000);
  CHECK(requests.empty());
  row.id_ = 2000;
  f.receive(deletedRefresh, row);
  CHECK(!e.view->read(support)->contains("superseded"));
  f.receive(0, up);
  f.receive(next(api::getMe::ID), me);
  f.receive(next(api::getChat::ID), c);
  auto delayed = next(api::getChatHistory::ID);
  CHECK(f.revokeSlot(0) && !f.revokeSlot(0));
  f.receive(delayed, page);
  for (int i = 0; i < 11; ++i)
    f.poll(clock += 1000);
  api::updateChatHasProtectedContent protection;
  protection.chat_id_ = -3;
  f.receive(0, protection);
  CHECK(!e.view && !f.visible(e) && requests.empty());
  f.receive(0, up);
  auto finalIdentity = next(api::getMe::ID);
  f.revoke();
  f.receive(finalIdentity, me);
  CHECK(requests.empty() && f.scopes().empty());
  std::cout << "Identity, hidden peers, reconnect and late replies passed\n";
}
