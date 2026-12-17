#include "fixtures.hpp"
#include "ledger.hpp"
#include <atomic>
#include <barrier>
#include <mutex>
#include <shared_mutex>
#include <thread>
#include <vector>
using namespace tg;
class Fake {
  std::shared_mutex lock;
  std::mutex recording;
  Ledger ledger{support};
  Rules current = rules;
  Evidence trusted{};
  std::vector<Action> calls;

public:
  void instruct(Task task) {
    std::lock_guard guard(lock);
    trusted.instruction = Instruction{task, 20};
    trusted.approval.reset();
  }
  void approve(Action a) {
    std::lock_guard guard(lock);
    CHECK(decide(current, a, trusted, 10) == Decision::need_confirmation);
    trusted.approval = Approval{a, 20};
  }
  void receive() {
    std::lock_guard guard(lock);
    trusted.event = Event{support, 17, 20, true, Op::react, 42, 42};
  }
  void revoke(Mode m) {
    std::lock_guard guard(lock);
    current.visibility = m;
    ++current.scope.revision;
    trusted = {};
  }
  size_t count() {
    std::lock_guard guard(recording);
    return calls.size();
  }
  Decision submit(const Action &a) {
    std::shared_lock guard(lock);
    auto result = ledger.reserve(current, a, trusted, 10);
    if (result != Decision::ready || a.task.op == Op::read)
      return result;
    std::lock_guard record(recording);
    calls.push_back(a);
    return result;
  }
};
int main() {
  using enum Decision;
  Fake f;
  CHECK(f.submit(reaction) == deny);
  f.receive();
  CHECK(f.submit(reaction) == ready);
  auto duplicate = reaction;
  duplicate.task.id++;
  CHECK(f.submit(duplicate) == deny);
  CHECK(f.count() == 1);
  std::cout << "Incoming message 17: one thumbs-up despite duplicate event\n";
  CHECK(f.submit(reply) == need_instruction);
  f.instruct(reply.task);
  std::barrier start(64);
  std::atomic<int> accepted{};
  std::vector<std::jthread> threads;
  for (int i = 0; i < 64; i++)
    threads.emplace_back([&] {
      start.arrive_and_wait();
      if (f.submit(reply) == ready)
        ++accepted;
    });
  threads.clear();
  CHECK(accepted == 1);
  CHECK(f.count() == 2);
  std::cout << "Directed reply: one dispatch from 64 concurrent attempts\n";
  CHECK(f.submit(pdf) == need_instruction);
  f.instruct(pdf.task);
  CHECK(f.submit(pdf) == need_confirmation);
  f.approve(pdf);
  auto altered = pdf;
  altered.bytes.back() = 'X';
  CHECK(f.submit(altered) == need_confirmation);
  CHECK(f.count() == 2);
  CHECK(f.submit(pdf) == ready);
  CHECK(f.submit(pdf) == deny);
  CHECK(f.count() == 3);
  std::cout << "PDF: changed byte rejected, original sent once\n";
  for (auto m : {Mode::read_only, Mode::hidden, Mode::automatic}) {
    Fake g;
    g.instruct(pdf.task);
    g.approve(pdf);
    g.revoke(m);
    CHECK(g.submit(pdf) == deny);
    auto fresh = pdf;
    fresh.task.scope.revision++;
    CHECK(g.submit(fresh) != ready);
    CHECK(g.count() == 0);
  }
}
