#include "platform.hpp"
#include "fixtures.hpp"
#include "outbox.hpp"
#include <atomic>
#include <filesystem>
#include <sqlite3.h>
#include <thread>
#include <unistd.h>
using namespace tg;
int main() {
  char dir[] = TG_TMP "/tg-auto-XXXXXX";
  CHECK(mkdtemp(dir));
  auto path = std::string(dir) + "/db";
  auto r = rules;
  r.send = r.reply = Mode::automatic;
  std::vector<Action> calls;
  auto dispatch = [&](const Action &a) -> Status {
    calls.push_back(a);
    if (calls.size() == 3)
      throw std::runtime_error("uncertain handoff");
    return {State::sent, 123};
  };
  Outbox::Incoming event{support, 17, 42, 1000, false, "/like"};
  {
    Outbox box(path.c_str(), r, dispatch);
    auto invalid = event;
    invalid.scope.topic++;
    CHECK(box.automate(invalid, 42, 1000).state == State::unavailable);
    invalid = event;
    invalid.outgoing = true;
    CHECK(box.automate(invalid, 42, 1000).state == State::unavailable);
    invalid = event;
    invalid.sender = 1;
    CHECK(box.automate(invalid, 1, 1000).state == State::unavailable);
    CHECK(box.automate(event, 41, 1000).state == State::unavailable);
    CHECK(box.automate(event, 42, 999).state == State::unavailable);
    CHECK(box.automate(event, 42, 1030).state == State::unavailable);
    invalid = event;
    invalid.body = "/like please";
    CHECK(box.automate(invalid, 42, 1000).state == State::unavailable);
    CHECK(calls.empty());
    std::vector<std::jthread> workers;
    for (int i = 0; i < 32; ++i)
      workers.emplace_back([&] { box.automate(event, 42, 1000); });
    workers.clear();
    CHECK(calls.size() == 1 && calls.back().text == "👍" &&
          calls.back().task.target == 17);
    event.message++;
    event.body = "/ack";
    event.created = 1059;
    CHECK(box.automate(event, 42, 1059).state == State::unavailable);
    CHECK(box.automate(event, 42, 1060).state == State::sent);
    CHECK(calls.back().text == "Received." && calls.back().task.target == 18);
    event.message++;
    event.body = "/status";
    event.created = 1120;
    CHECK(box.automate(event, 42, 1120).state == State::unknown);
    CHECK(calls.back().text == "Available." &&
          calls.back().task.op == Op::send && !calls.back().task.target);
  }
  {
    Outbox box(path.c_str(), r, dispatch);
    event.created = 1200;
    CHECK(box.automate(event, 42, 1200).state == State::unavailable);
    CHECK(calls.size() == 3);
    for (int i = 0; i < 7; i++) {
      event.created += 60;
      event.message++;
      CHECK(box.automate(event, 42, event.created).state == State::sent);
    }
    event.created += 60;
    event.message++;
    CHECK(box.automate(event, 42, event.created).state == State::unavailable);
    ++r.scope.revision;
    CHECK(box.replace(r));
    event.scope = r.scope;
    CHECK(box.automate(event, 42, event.created).state == State::unavailable);
    event.created = 87400;
    CHECK(box.automate(event, 42, event.created).state == State::sent);
    box.stop();
    event.created += 86400;
    event.message++;
    CHECK(box.automate(event, 42, event.created).state == State::unavailable);
    CHECK(calls.size() == 11);
  }
  auto shared = std::filesystem::path(dir) / "shared";
  CHECK(std::filesystem::create_directory(shared));
  auto a = rules, b = rules, c = rules, d = rules;
  b.scope.topic++;
  c.scope.principal++;
  d.scope.peer++;
  std::atomic<int> count{};
  auto send = [&](const Action &) -> Status {
    ++count;
    return {State::unknown};
  };
  auto fire = [](Outbox &box, Id id, Id now) {
    return box
        .automate({box.current().scope, id, 42, now, false, "/like"}, 42, now)
        .state;
  };
  {
    Outbox first((shared / "a").c_str(), a, send),
        topic((shared / "b").c_str(), b, send),
        agent((shared / "c").c_str(), c, send),
        peer((shared / "d").c_str(), d, send);
    std::vector<std::jthread> jobs;
    for (int i = 0; i < 30; i++) {
      jobs.emplace_back([&, i] {
        fire(i % 3 == 0 ? first : i % 3 == 1 ? topic : agent, 100 + i, 1000);
      });
    }
    jobs.clear();
    CHECK(count == 1);
    CHECK(fire(peer, 101, 1000) == State::unknown);
    CHECK(fire(topic, 200, 999) == State::unavailable);
    CHECK(fire(agent, 200, 1059) == State::unavailable);
    CHECK(fire(first, 200, 1060) == State::unknown);
    CHECK(fire(agent, 200, 1120) == State::unavailable);
    CHECK(fire(topic, 200, 1120) == State::unavailable);
    for (int i = 0; i < 8; i++)
      CHECK(fire(i % 2 ? agent : topic, 201 + i, 1120 + 60 * i) ==
            State::unknown);
    CHECK(count == 11);
  }
  {
    Outbox reopened((shared / "a").c_str(), a, send);
    CHECK(fire(reopened, 209, 1600) == State::unavailable);
    CHECK(fire(reopened, 209, 87400) == State::unknown);
    CHECK(count == 12);
  }
  // Capture a pre-upgrade scope with historical reservations.
  auto legacy = shared / "legacy";
  sqlite3 *old = nullptr;
  CHECK(sqlite3_open(legacy.c_str(), &old) == SQLITE_OK);
  CHECK(sqlite3_exec(
            old,
            "PRAGMA application_id=1413958978;PRAGMA user_version=1;CREATE "
            "TABLE triggers(message INTEGER PRIMARY KEY,at INTEGER NOT "
            "NULL);INSERT INTO triggers VALUES(300,90000)",
            nullptr, nullptr, nullptr) == SQLITE_OK);
  CHECK(sqlite3_close(old) == SQLITE_OK);
  {
    Outbox migrated(legacy.c_str(), a, send),
        agent((shared / "c").c_str(), c, send);
    CHECK(fire(agent, 301, 90059) == State::unavailable);
    CHECK(fire(agent, 300, 90060) == State::unavailable);
    CHECK(fire(agent, 301, 90060) == State::unknown);
  }
  CHECK(sqlite3_open(legacy.c_str(), &old) == SQLITE_OK);
  CHECK(sqlite3_exec(old, "DELETE FROM quota_link", nullptr, nullptr,
                     nullptr) == SQLITE_OK);
  CHECK(sqlite3_close(old) == SQLITE_OK);
  bool broken = false;
  try {
    Outbox unlinked(legacy.c_str(), a, send);
  } catch (const std::runtime_error &) {
    broken = true;
  }
  CHECK(broken);
  auto quota = shared / "automatic-quota.sqlite";
  std::filesystem::rename(quota, shared / "original");
  for (int i = 0; i < 2; i++) {
    if (i == 1) {
      Outbox fresh((shared / "fresh").c_str(), d, send);
    }
    bool refused = false;
    try {
      Outbox missing((shared / "a").c_str(), a, send);
    } catch (const std::runtime_error &) {
      refused = true;
    }
    CHECK(refused);
  }
  std::filesystem::remove_all(dir);
}
