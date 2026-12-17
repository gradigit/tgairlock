#include "attachment_budget.hpp"
#include "fixtures.hpp"
#include "outbox.hpp"
#include "upload.hpp"
#include <array>
#include <chrono>
#include <thread>
using namespace tg;
using enum State;
static Status never(const Action &) { std::abort(); }

static void race() {
  // Keep winning reservations alive until every thread has attempted admission.
  std::array<QueuedBytes, 32> reservations;
  std::atomic<unsigned> winners{};
  std::atomic<bool> go{};
  std::vector<std::thread> threads;
  for (auto &slot : reservations)
    threads.emplace_back([&] {
      while (!go.load())
        std::this_thread::yield();
      if (slot.acquire(QueuedBytes::limit / 8))
        ++winners;
    });
  go = true;
  for (auto &thread : threads)
    thread.join();
  CHECK(winners == 8);
  QueuedBytes extra;
  CHECK(!extra.acquire(1));
}

static void staging() {
  StagedBytes fill;
  CHECK(fill.acquire(StagedBytes::limit - 3));
  auto hash = sha256("abc");
  Upload first, second;
  auto start = [&](Upload &u) {
    return u.append(support, 1, "", "a", 3, hash, 0, "61");
  };
  auto partial = start(first);
  CHECK(partial && !start(second));
  CHECK(!first.append(support, 2, partial->token, "a", 3, hash, 1, "6264"));
  CHECK(start(second));
  second.sweep(301);
  CHECK(start(first));
  first.sweep(2, support);
  {
    Upload disconnected;
    CHECK(start(disconnected));
  }
  CHECK(start(second));
}

static void retention() {
  // Exercise the exact admission boundary without allocating 128 MiB per test.
  QueuedBytes fill;
  CHECK(fill.acquire(QueuedBytes::limit - pdf.bytes.size()));
  auto other = rules;
  ++other.scope.topic;
  auto next = pdf;
  next.task.scope = other.scope;
  Outbox one(":memory:", rules, never, [](const Task &, Id) { return true; });
  Outbox two(":memory:", other, never);
  CHECK(one.propose(pdf, 1).state == instruction);
  CHECK(one.propose(pdf, 2).state == instruction);
  auto altered = pdf;
  altered.bytes.back() = 'x';
  CHECK(one.propose(altered, 2).state == conflict);
  CHECK(two.propose(next, 2).state == unavailable);
  CHECK(one.propose(reply, 2).state == instruction);
  auto view = one.reviews(3);
  CHECK(one.inspect(support, pdf.task.id, 4, true).state == cancelled);
  CHECK(two.propose(next, 4).state == unavailable);
  view.clear();
  CHECK(two.propose(next, 5).state == instruction);
  auto a = pdf;
  ++a.task.id;
  CHECK(one.propose(a, 5).state == unavailable);
  two.sweep(305);
  CHECK(one.propose(a, 305).state == instruction);
  CHECK(one.authorize(a, 306, false).state == confirmation);
  CHECK(one.authorize(a, 307, true).state == checking);
  ++next.task.id;
  CHECK(two.propose(next, 308).state == unavailable);
  one.invalidateSource(support, a.task.target);
  CHECK(two.propose(next, 309).state == instruction);
  auto policy = other;
  ++policy.scope.revision;
  CHECK(two.replace(policy));
  ++a.task.id;
  CHECK(one.propose(a, 310).state == instruction);
  one.stop();
  QueuedBytes free;
  CHECK(free.acquire(a.bytes.size()));
}

static void pressure() {
  auto second = rules;
  ++second.scope.topic;
  Outbox one(":memory:", rules, never), two(":memory:", second, never);
  auto a = pdf;
  a.bytes.resize(10 * 1024 * 1024, 'a');
  CHECK(fingerprint(a) ==
        "4a9bf71500663ce2de8c27e7b3af7333c9741d0507d00816c53208dbc4c38964");
  a.replyContext = "original";
  a.format = "bold:0:2";
  a.task.photo = true;
  CHECK(fingerprint(a) ==
        "877864aebadae24c75fe9a13775847eaa21c642ea940198228ab43d3a4d25fd4");
  a.task.photo = false;
  a.format.clear();
  a.replyContext.reset();
  auto start = std::chrono::steady_clock::now();
  unsigned accepted = 0;
  for (int i = 0; i < 24; i++) {
    a.task.id = i + 1;
    a.task.scope = i % 2 ? second.scope : rules.scope;
    auto draft = a;
    auto result = (i % 2 ? two : one).propose(std::move(draft), 1).state;
    CHECK(result == (i < 12 ? instruction : unavailable));
    accepted += result == instruction;
    if (i == 11)
      std::cout << "first12_ms="
                << std::chrono::duration_cast<std::chrono::milliseconds>(
                       std::chrono::steady_clock::now() - start)
                       .count()
                << "\n";
  }
  std::cout << "accepted=" << accepted << "\n";
}

int main(int argc, char **argv) {
  if (argc == 2 && std::string_view(argv[1]) == "--pressure") {
    pressure();
    return 0;
  }
  // The v1 digest is persisted in SQLite and signed by the owner.
  CHECK(fingerprint(pdf) ==
        "2205e601daca1d85ca94fca09dd321313dd8e2b6fbdaa2cf228210a3faa0a628");
  race();
  staging();
  retention();
  QueuedBytes queued;
  StagedBytes staged;
  CHECK(queued.acquire(QueuedBytes::limit) &&
        staged.acquire(StagedBytes::limit));
  std::cout << "Concurrent attachment admission, retained reviews, policy "
               "replacement and cleanup passed\n";
}
