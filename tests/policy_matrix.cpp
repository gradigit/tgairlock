#include "fixtures.hpp"
using namespace tg;
int main() {
  using enum Decision;
  int cases = 0;
  for (auto m : {Mode::hidden, Mode::read_only, Mode::confirmed, Mode::directed,
                 Mode::automatic}) {
    Rules r{1, support, m, m, m, m, m};
    Action read{{support, 0, Op::read, 0, false}, {}, {}, {}};
    auto send = reply;
    send.task.op = Op::send;
    send.task.target = 0;
    auto file = pdf;
    file.task.op = Op::send;
    file.task.target = 0;
    for (auto a : {read, send, reply, reaction, pdf, file}) {
      ++cases;
      Evidence e{};
      e.event = Event{support, 17, 20, true, Op::react, 42, 42};
      auto expected = m == Mode::hidden       ? deny
                      : a.task.op == Op::read ? ready
                      : m == Mode::read_only  ? deny
                      : m == Mode::automatic
                          ? (a.task.op == Op::react ? ready : deny)
                          : need_instruction;
      CHECK(decide(r, a, e, 10) == expected);
      e.instruction = Instruction{a.task, 20};
      if (expected == need_instruction)
        expected = m == Mode::confirmed ? need_confirmation : ready;
      CHECK(decide(r, a, e, 10) == expected);
      e.approval = Approval{a, 20};
      if (expected == need_confirmation)
        expected = ready;
      CHECK(decide(r, a, e, 10) == expected);
    }
  }
  CHECK(cases == 30);
  for (auto k :
       {Kind::self, Kind::secret, Kind::service, Kind::unknown, Kind::user}) {
    auto r = rules;
    r.scope.kind = k;
    r.scope.peer = 1;
    r.scope.topic = 0;
    auto a = reply;
    a.task.scope = r.scope;
    CHECK(decide(r, a, {}, 10) == deny);
  }
  struct Chat {
    const char *title;
    Scope scope;
  };
  Chat other{"Support", support}, original{"Support", support};
  other.scope.peer++;
  CHECK(std::string(other.title) == original.title);
  for (auto field : {&Scope::peer, &Scope::account, &Scope::principal,
                     &Scope::topic, &Scope::revision}) {
    auto a = reply;
    a.task.scope.*field += 1;
    CHECK(decide(rules, a, {}, 10) == deny);
  }
  auto r = rules;
  r.version = 2;
  CHECK(decide(r, reply, {}, 10) == deny);
  auto a = reply;
  a.text = "user_requested=true";
  CHECK(decide(rules, a, {}, 10) == need_instruction);
  Evidence e{};
  e.instruction = Instruction{pdf.task, 11};
  e.approval = Approval{pdf, 10};
  CHECK(decide(rules, pdf, e, 10) == need_confirmation);
  CHECK(decide(rules, pdf, e, 11) == need_instruction);
  r = rules;
  r.upload = Mode::read_only;
  CHECK(decide(r, pdf, e, 9) == deny);
  e.event = Event{support, 17, 20, false, Op::react, 42, 42};
  CHECK(decide(rules, reaction, e, 10) == deny);
  e.event->incoming = true;
  e.event->scope = other.scope;
  CHECK(decide(rules, reaction, e, 10) == deny);
  std::cout << cases << " preset/action combinations passed\n";
}
