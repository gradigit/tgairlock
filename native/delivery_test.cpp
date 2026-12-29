#include "platform.hpp"
#include "account_delivery.hpp"
#include "photo_fixture.hpp"
#include "test_preflight.hpp"
#include <filesystem>
#include <fstream>
#include <spawn.h>
#include <sys/wait.h>
#include <thread>
#include <unistd.h>
using namespace tg;
namespace api = td::td_api;
static void validateAccountDelivery() {
  for (auto scenario : {"allow", "revision", "disconnect", "expired", "close",
                        "wrong-sender"}) {
    std::string_view mode = scenario;
    AccountDelivery::Time now{1000, 7, 100};
    std::map<Id, Collector::Request> queue;
    Id sent = 0;
    AccountDelivery worker(
        5, 1, "", [&] { return now; },
        [&](Id ticket, Collector::Request q) {
          if (q->get_id() == api::addMessageReaction::ID) {
            CHECK(!sent);
            sent = ticket;
          } else
            queue.emplace(ticket, std::move(q));
        });
    Preflight fixture;
    Outbox box(
        ":memory:", rules,
        [&](const Action &a) { return worker.dispatch(box, a); },
        [&](const Task &t, Id expires) {
          fixture = testPreflight(t, 1000);
          return worker.begin(box, t, expires);
        });
    CHECK(
        box.automate({support, 33, 42, 971, false, "/like"}, 42, 1000).state ==
        State::checking);
    auto task = fixture.task;
    fixture.target->date_ = 971;
    if (mode == "wrong-sender")
      fixture.target->sender_id_ = api::make_object<api::messageSenderUser>(43);
    // Let all checks except the last one complete before changing policy.
    bool changed = false;
    while (!queue.empty()) {
      auto item = queue.extract(std::prev(queue.end()));
      auto result = fixtureResponse(*item.mapped(), fixture);
      if (item.mapped()->get_id() == api::getMessageProperties::ID) {
        changed = true;
        if (mode == "revision") {
          auto next = rules;
          next.scope.revision++;
          next.react = Mode::hidden;
          CHECK(box.replace(next));
        } else if (mode == "disconnect") {
          Collector::Result update =
              api::make_object<api::updateConnectionState>(
                  api::make_object<api::connectionStateConnecting>());
          worker.receive(5, 0, update);
        } else if (mode == "expired")
          now.unixSeconds++;
        else if (mode == "close")
          worker.closed();
      }
      worker.receive(5, item.key(), result);
    }
    CHECK(changed);
    auto status = box.inspect(support, task.id, 1001);
    if (mode == "allow") {
      CHECK(sent && status.state == State::pending);
      Collector::Result ok = api::make_object<api::ok>();
      CHECK(!worker.receive(6, sent, ok));
      CHECK(worker.receive(5, sent, ok));
      CHECK(!worker.receive(5, sent, ok));
      CHECK(box.inspect(support, task.id, 1001).state == State::sent);
    } else {
      CHECK(!sent);
      CHECK(status.state == (mode == "revision"  ? State::unavailable
                             : mode == "expired" ? State::expired
                                                 : State::failed));
    }
    worker.closed();
  }
}
static void validateCollector() {
  Id last = 0;
  Collector c(5, 1, [&](Id id, Collector::Request) { last = id; });
  auto t = reply.task;
  auto forbidden = t;
  forbidden.scope.kind = Kind::self;
  CHECK(!c.begin(forbidden, 10, 1) && !last);
  CHECK(c.begin(t, 10, 1));
  Id auth = last;
  CHECK(!c.begin(t, 10, 2));
  Collector::Result ok = api::make_object<api::authorizationStateReady>();
  CHECK(!c.receive(6, auth, ok, 2) && ok);
  CHECK(c.receive(5, auth, ok, 3) && last != auth);
  CHECK(!c.receive(5, auth, ok, 3));
  Id me = last;
  Collector::Result update = api::make_object<api::updateConnectionState>();
  CHECK(!c.receive(5, 0, update, 4) && update);
  Collector::Result user = api::make_object<api::user>();
  CHECK(!c.receive(5, me, user, 5) && !c.take(t, 5).observed);
  CHECK(c.begin(t, 10, 10));
  CHECK(!c.receive(5, last, ok, 1010));
  CHECK(!c.take(t, 1010).observed);
  CHECK(c.begin(t, 11, 1011));
  CHECK(c.receive(5, last, user, 1012));
  CHECK(!c.take(t, 1012).observed);
  CHECK(c.begin(t, 11, 1013));
  CHECK(c.receive(5, last, ok, 1013));
  auto wrong = api::make_object<api::user>();
  wrong->id_ = 2;
  wrong->type_ = api::make_object<api::userTypeRegular>();
  user = std::move(wrong);
  me = last;
  CHECK(c.receive(5, me, user, 1014) && last == me && !c.ready());
  CHECK(!c.take(t, 1014).observed);
}
static void validatePreflight() {
  auto draft = pdf;
  draft.replyContext = "original";
  auto valid = testPreflight(draft.task, 10);
  CHECK(valid.permits(draft, 10));
  CHECK(!valid.permits(draft, 9) && !valid.permits(draft, 12));
  auto image = photoFixture();
  image.replyContext = "original";
  auto photos = testPreflight(image.task, 10);
  photos.chat->permissions_->can_send_photos_ = false;
  CHECK(!photos.permits(image, 10));
  photos.chat->permissions_->can_send_photos_ = true;
  photos.chat->permissions_->can_send_documents_ = false;
  CHECK(photos.permits(image, 10));
  CHECK(!photos.permits(draft, 10));
  auto deny = [&](auto mutate) {
    auto p = testPreflight(draft.task, 10);
    mutate(p);
    CHECK(!p.permits(draft, 10));
  };
  deny([](auto &p) { p.task.scope.revision++; });
  deny([](auto &p) { p.me->id_++; });
  deny([](auto &p) {
    p.chat->message_sender_id_ = api::make_object<api::messageSenderChat>(-3);
  });
  deny([](auto &p) { p.chat->permissions_->can_send_documents_ = false; });
  deny([](auto &p) { p.chat->permissions_->can_send_basic_messages_ = false; });
  deny([](auto &p) { p.chat->has_protected_content_ = true; });
  deny([](auto &p) {
    p.chat->type_ = api::make_object<api::chatTypeSupergroup>(7, true);
  });
  deny([](auto &p) {
    p.group->status_ = api::make_object<api::chatMemberStatusLeft>();
  });
  deny([](auto &p) { p.group->paid_message_star_count_ = 1; });
  deny([](auto &p) { p.details->outgoing_paid_message_star_count_ = 1; });
  deny([](auto &p) { p.details = nullptr; });
  deny([](auto &p) { p.topic->is_closed_ = true; });
  deny([](auto &p) { p.topic->forum_topic_id_++; });
  deny([](auto &p) { p.target->id_++; });
  deny([](auto &p) {
    p.target->topic_id_ = api::make_object<api::messageTopicForum>(5);
  });
  deny([](auto &p) { p.properties->can_be_replied_ = false; });
  deny([](auto &p) {
    static_cast<api::messageText &>(*p.target->content_).text_->text_ =
        "changed";
  });
  draft = reaction;
  draft.replyContext = "original";
  CHECK(testPreflight(draft.task, 10).permits(draft, 10));
  deny([](auto &p) { p.chat->permissions_->can_react_to_messages_ = false; });
  deny([](auto &p) {
    p.reactions->top_reactions_.front()->needs_premium_ = true;
  });
  deny([](auto &p) { p.reactions->top_reactions_.clear(); });
  deny([](auto &p) { p.reactions->are_tags_ = true; });
  deny([](auto &p) {
    p.reactions->popular_reactions_.push_back(
        api::make_object<api::availableReaction>(
            api::make_object<api::reactionTypeEmoji>("👍"), true));
  });
  deny([](auto &p) {
    auto current = api::make_object<api::messageReaction>();
    current->is_chosen_ = true;
    p.target->interaction_info_ =
        api::make_object<api::messageInteractionInfo>();
    auto &reactions = p.target->interaction_info_->reactions_;
    reactions = api::make_object<api::messageReactions>();
    reactions->reactions_.push_back(std::move(current));
  });
  draft.task.id = (Id{1} << 63) | 17;
  draft.triggerSender = 42;
  draft.replyContext.reset();
  CHECK(testPreflight(draft.task, 10).permits(draft, 10));
  deny([](auto &p) {
    p.target->sender_id_ = api::make_object<api::messageSenderUser>(43);
  });
  deny([](auto &p) { p.target->edit_date_ = 10; });
  Action direct{
      {{1, 2, Kind::user, 9, 0, 1}, 55, Op::send, 0, false}, "Hello", {}, {}};
  auto p = testPreflight(direct.task, 10);
  p.chat->id_ = 9;
  p.chat->type_ = api::make_object<api::chatTypePrivate>(9);
  p.peer = api::make_object<api::user>();
  p.peer->id_ = 9;
  p.peer->type_ = api::make_object<api::userTypeRegular>();
  p.peer->have_access_ = true;
  CHECK(!p.permits(direct, 10));
  p.direct = api::make_object<api::canSendMessageToUserResultOk>();
  CHECK(p.permits(direct, 10));
  p.direct =
      api::make_object<api::canSendMessageToUserResultUserHasPaidMessages>(1);
  CHECK(!p.permits(direct, 10));
  p.direct = api::make_object<api::canSendMessageToUserResultOk>();
  p.peer->paid_message_star_count_ = 1;
  CHECK(!p.permits(direct, 10));
}
int main(int argc, char **argv, char **env) {
  if (argc == 2) {
    Dispatch staged(pdf, fingerprint(pdf), argv[1]);
    _exit(42);
  }
  validateAccountDelivery();
  validateCollector();
  validatePreflight();
  char root[] = TG_TMP "/tgairlock-delivery-XXXXXX";
  CHECK(mkdtemp(root));
  namespace fs = std::filesystem;
  char *args[] = {argv[0], root, nullptr};
  pid_t child;
  CHECK(!posix_spawn(&child, argv[0], nullptr, nullptr, args, env));
  int status;
  CHECK(waitpid(child, &status, 0) == child && WIFEXITED(status) &&
        WEXITSTATUS(status) == 42);
  CHECK(!fs::is_empty(root));
  auto other = fs::path(root) / "stage-ABC123";
  CHECK(!mkdir(other.c_str(), 0700));
  auto unrelated = other / "private";
  std::ofstream(unrelated) << "retain";
  CHECK(!chmod(unrelated.c_str(), 0600));
  fs::create_symlink(unrelated, other / "link");
  fs::create_hard_link(unrelated, other / "alias");
  StagedFile::recover(root);
  CHECK(fs::is_symlink(other / "link") && fs::hard_link_count(unrelated) == 2);
  fs::remove(other / "alias");
  CHECK(!posix_spawn(&child, argv[0], nullptr, nullptr, args, env));
  CHECK(waitpid(child, &status, 0) == child && WIFEXITED(status) &&
        WEXITSTATUS(status) == 42);
  CHECK(std::distance(fs::directory_iterator(root), fs::directory_iterator{}) ==
        2);
  Id token = 0;
  int sending = 0, calls = 0;
  bool allowed = true;
  Delivery worker(
      1, root,
      [&](Id id, Delivery::Request q) {
        ++calls;
        token = id;
        if (q->get_id() == api::sendMessage::ID) {
          auto &request = static_cast<api::sendMessage &>(*q);
          sending = request.options_->sending_id_;
          CHECK(sending > 0);
        } else
          CHECK(q->get_id() == api::addMessageReaction::ID);
      },
      [&](const Task &t) {
        auto snapshot = collectFixture(t, t.op == Op::react ? 1000 : 10);
        if (t.id == 27 || t.id == 28) {
          auto folder = fs::directory_iterator(root)->path();
          auto file = fs::directory_iterator(folder)->path();
          CHECK(!chmod(file.c_str(), 0600));
          if (t.id == 28) {
            int fd = open(file.c_str(), O_WRONLY);
            CHECK(fd >= 0 && pwrite(fd, "X", 1, 0) == 1 && !close(fd));
            CHECK(!chmod(file.c_str(), 0400));
          }
        }
        if (t.id == 29)
          std::raise(SIGTERM);
        if (t.id == 26)
          std::this_thread::sleep_for(std::chrono::milliseconds(1010));
        if (!allowed)
          snapshot.details->outgoing_paid_message_star_count_ = 1;
        return snapshot;
      });
  CHECK(fs::file_size(unrelated) == 6 && fs::is_symlink(other / "link"));
  CHECK(fs::remove_all(other) == 3);
  CHECK(fs::is_empty(root));
  Outbox box(":memory:", rules, [&](const Action &a) {
    return worker.submit(box, a, a.task.op == Op::react ? 1000 : 10);
  });
  auto start = [&](int n) {
    auto a = pdf;
    a.task.id = n;
    a.replyContext = "original";
    CHECK(box.propose(a, 5).state == State::instruction);
    CHECK(box.authorize(a, 6, false).state == State::confirmation);
    return box.authorize(a, 7, true);
  };
  auto message = [](int id) {
    auto m = api::make_object<api::message>();
    m->id_ = id;
    m->chat_id_ = -3;
    m->is_outgoing_ = true;
    m->topic_id_ = api::make_object<api::messageTopicForum>(4);
    return m;
  };
  auto pending = [&](int id) {
    auto m = message(id);
    m->sending_state_ =
        api::make_object<api::messageSendingStatePending>(sending + 1);
    CHECK(!worker.receive(token, *m));
    m->sending_state_ =
        api::make_object<api::messageSendingStatePending>(sending);
    CHECK(worker.receive(token, *m));
    CHECK(!worker.receive(token, *m));
  };
  CHECK(start(21).state == State::pending);
  CHECK(!std::filesystem::is_empty(root));
  StagedFile::recover(root);
  CHECK(!fs::is_empty(root));
  pending(901);
  api::updateMessageSendSucceeded success(message(502), 900);
  CHECK(!worker.receive(0, success));
  success.old_message_id_ = 901;
  success.message_->chat_id_ = -5;
  CHECK(!worker.receive(0, success));
  success.message_->chat_id_ = -3;
  success.message_->topic_id_ = api::make_object<api::messageTopicForum>(5);
  CHECK(!worker.receive(0, success));
  success.message_->topic_id_ = api::make_object<api::messageTopicForum>(4);
  worker.expire(130);
  CHECK(box.inspect(support, 21, 131).state == State::unknown);
  CHECK(!std::filesystem::is_empty(root));
  CHECK(worker.receive(0, success));
  CHECK(!worker.receive(0, success));
  CHECK(std::filesystem::is_empty(root));
  auto result = box.inspect(support, 21, 132);
  CHECK(result.state == State::sent && result.receipt == 502);
  CHECK(start(22).state == State::pending);
  pending(902);
  api::updateMessageSendFailed failure(
      message(903), 902, api::make_object<api::error>(400, "invalid"));
  CHECK(worker.receive(0, failure));
  CHECK(box.inspect(support, 22, 20).state == State::failed);
  CHECK(std::filesystem::is_empty(root));
  allowed = false;
  CHECK(start(23).state == State::failed && calls == 2);
  CHECK(std::filesystem::is_empty(root));
  allowed = true;
  for (int id : {27, 28}) {
    CHECK(start(id).state == State::failed && calls == 2);
    CHECK(fs::is_empty(root));
  }
  CHECK(start(26).state == State::failed && calls == 2);
  CHECK(fs::is_empty(root));
  auto image = photoFixture();
  image.replyContext = "original";
  CHECK(box.propose(image, 5).state == State::instruction);
  CHECK(box.authorize(image, 6, false).state == State::confirmation);
  CHECK(box.authorize(image, 7, true).state == State::pending);
  pending(905);
  api::updateMessageSendSucceeded photoSuccess(message(508), 905);
  CHECK(worker.receive(0, photoSuccess));
  CHECK(box.inspect(support, image.task.id, 9).state == State::sent);
  CHECK(fs::is_empty(root));
  CHECK(box.automate({support, 33, 42, 1000, false, "/like"}, 42, 1000).state ==
        State::pending);
  CHECK(!worker.receive(token, *message(999)));
  CHECK(worker.receive(token, api::ok()));
  CHECK(start(24).state == State::pending);
  CHECK(worker.receive(token, api::error(500, "uncertain")));
  CHECK(box.inspect(support, 24, 12).state == State::unknown);
  CHECK(start(25).state == State::pending);
  pending(904);
  Shutdown::install();
  CHECK(start(29).state == State::failed && calls == 6);
  auto revoked = rules;
  revoked.scope.revision++;
  revoked.visibility = Mode::hidden;
  CHECK(box.replace(revoked));
  success.old_message_id_ = 904;
  CHECK(worker.receive(0, success));
  CHECK(box.inspect(revoked.scope, 25, 21).state == State::unavailable);
  CHECK(calls == 6);
  worker.closed();
  CHECK(rmdir(root) == 0);
  std::cout << "Native pending, delayed success, failure, unknown, revocation, "
               "reactions and cleanup passed offline\n";
}
