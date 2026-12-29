#include "platform.hpp"
#include "outbox.hpp"
#include "fixtures.hpp"
#include <filesystem>
#include <fstream>
#include <spawn.h>
#include <sqlite3.h>
#include <sys/wait.h>
#include <thread>
#include <unistd.h>
using namespace tg;
using enum State;
int main(int argc, char **argv) {
  if (argc == 3) {
    Outbox box(argv[1], rules, [&](const Action &) -> Status {
      if (argv[2][0] == '1') {
        std::ofstream receipt(std::string(argv[1]) + ".receipt");
        receipt << "delivered";
      }
      _exit(42);
    });
    CHECK(box.propose(reply, 10).state == instruction);
    box.authorize(reply, 11, false);
    return 2;
  }
  {
    auto policy = rules;
    policy.send = Mode::automatic;
    Task active;
    Outbox box(
        ":memory:", policy, [](const Action &) -> Status { std::abort(); },
        [&](const Task &t, Id) {
          active = t;
          return true;
        });
    CHECK(box.automate({support, 17, 42, 1000, false, "/status"}, 42, 1000)
              .state == checking);
    CHECK(!active.target && box.isChecking(active));
    auto other = support;
    other.topic++;
    box.invalidateSource(other, 17);
    box.invalidateSource(support, 18);
    CHECK(box.isChecking(active));
    CHECK(box.propose(reply, 1).state == instruction);
    CHECK(box.propose(pdf, 1).state == instruction);
    CHECK(box.authorize(pdf, 2, false).state == confirmation);
    box.invalidateSource(support, 17);
    CHECK(!box.isChecking(active) && box.reviews(3).empty());
    CHECK(box.resume(active, 1001, true).state == unavailable);
    for (auto id : {active.id, reply.task.id, pdf.task.id})
      CHECK(box.inspect(support, id, 1001).state == cancelled);
    CHECK(box.automate({support, 17, 42, 1000, false, "/status"}, 42, 1001)
              .state == unavailable);
  }
  {
    Outbox box(":memory:", rules, [](const Action &) {
      std::abort();
      return Status{};
    });
    auto large = pdf;
    large.bytes.resize(10485760, 'a');
    CHECK(box.propose(large, 1).state == instruction);
    auto first = box.reviews(2);
    CHECK(first.size() == 1 && first[0].fingerprint == fingerprint(large));
    std::weak_ptr<const Action> reference = first[0].action;
    for (int n = 0; n < 100; ++n) {
      auto next = box.reviews(3 + n);
      CHECK(next.size() == 1 && next[0].action == first[0].action);
    }
    first.clear();
    box.sweep(300);
    CHECK(!reference.expired());
    box.sweep(301);
    CHECK(reference.expired() &&
          box.inspect(support, large.task.id, 302).state == expired);
  }
  char folder[] = TG_TMP "/tgairlock-outbox-XXXXXX";
  CHECK(mkdtemp(folder));
  std::string base = std::string(folder) + "/actions";
  int calls = 0;
  auto send = [&](const Action &) -> Status {
    ++calls;
    return {sent, 1234};
  };
  {
    Outbox box(base.c_str(), rules, send);
    CHECK(box.propose(pdf, 1).state == instruction);
    CHECK(box.authorize(pdf, 2, true).state == unavailable);
    CHECK(box.authorize(pdf, 3, false).state == confirmation);
    auto changed = pdf;
    changed.bytes += "!";
    CHECK(box.propose(changed, 4).state == conflict);
    CHECK(box.authorize(changed, 4, true).state == unavailable);
    CHECK(calls == 0);
    std::vector<std::jthread> workers;
    for (int i = 0; i < 32; ++i)
      workers.emplace_back([&] { box.authorize(pdf, 5, true); });
    workers.clear();
    CHECK(calls == 1);
    CHECK(box.inspect(support, pdf.task.id, 6).receipt == 1234);
    auto other = support;
    other.principal++;
    CHECK(box.inspect(other, pdf.task.id, 6).state == unavailable);
    auto cancel = reply;
    cancel.task.id = 42;
    CHECK(box.propose(cancel, 10).state == instruction);
    CHECK(box.inspect(support, 42, 11, true).state == cancelled);
    CHECK(box.authorize(cancel, 12, false).state == unavailable);
    cancel.task.id++;
    CHECK(box.propose(cancel, 10).state == instruction);
    CHECK(box.inspect(support, 43, 310).state == expired);
    CHECK(box.propose(reply, 320).state == instruction);
  }
  {
    Outbox box(base.c_str(), rules, send);
    CHECK(box.propose(pdf, 400).state == sent);
    CHECK(box.propose(reply, 400).state == expired);
    CHECK(box.inspect(support, 42, 400).state == cancelled);
    box.stop();
  }
  {
    Outbox box(base.c_str(), rules, send);
    auto next = reply;
    next.task.id = 99;
    CHECK(box.propose(next, 500).state == unavailable);
  }
  for (std::string flag : {"0", "1"}) {
    auto db = base + flag;
    char *args[] = {argv[0], db.data(), flag.data(), nullptr};
    char path[] = "PATH=/usr/bin:/bin";
    char *env[] = {path, nullptr};
    pid_t pid;
    CHECK(!posix_spawn(&pid, argv[0], nullptr, nullptr, args, env));
    int status;
    CHECK(waitpid(pid, &status, 0) == pid && WIFEXITED(status) &&
          WEXITSTATUS(status) == 42);
    CHECK(std::filesystem::exists(db + ".receipt") == (flag == "1"));
    Outbox box(db.c_str(), rules, send);
    CHECK(box.propose(reply, 30).state == unknown);
    CHECK(box.authorize(reply, 31, false).state == unavailable);
  }
  CHECK(calls == 1);
  auto queue = base + ".pending";
  {
    Outbox box(queue.c_str(), rules,
               [](const Action &) { return Status{pending, 333}; });
    CHECK(box.propose(reply, 1).state == instruction);
    CHECK(box.authorize(reply, 2, false).state == pending);
    CHECK(!box.reconcile(support, 8, 332, {sent, 1000}));
  }
  {
    Outbox box(queue.c_str(), rules, send);
    CHECK(box.inspect(support, 8, 3).state == unknown);
    CHECK(box.reconcile(support, 8, 333, {sent, 1000}));
    CHECK(!box.reconcile(support, 8, 333, {failed}));
    CHECK(box.inspect(support, 8, 4).receipt == 1000);
    CHECK(box.propose(reply, 5).state == sent);
    CHECK(calls == 1);
  }
  std::ifstream stored(base, std::ios::binary);
  std::string raw((std::istreambuf_iterator<char>(stored)), {});
  CHECK(!raw.empty() && !raw.contains(pdf.bytes) &&
        !raw.contains(pdf.file_name) && !raw.contains(reply.text));
  auto unrelated = base + ".foreign";
  sqlite3 *other = nullptr;
  CHECK(sqlite3_open(unrelated.c_str(), &other) == SQLITE_OK);
  CHECK(sqlite3_exec(other, "CREATE TABLE unrelated(body TEXT)", nullptr,
                     nullptr, nullptr) == SQLITE_OK);
  CHECK(sqlite3_close(other) == SQLITE_OK);
  bool refused = false;
  try {
    Outbox wrong(unrelated.c_str(), rules, send);
  } catch (const std::runtime_error &) {
    refused = true;
  }
  CHECK(refused);
  std::filesystem::remove_all(folder);
  std::cout << "Durable dedup, stop, cancellation, expiry and crash recovery "
               "passed\n";
}
