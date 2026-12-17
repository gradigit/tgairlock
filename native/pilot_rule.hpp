#pragma once
#include "account_delivery.hpp"
#include <charconv>
namespace tg {
// Never persist a live grant. A saved automatic policy is a crash marker.
struct PilotRule {
  Id sender{}, started{}, unixStart{}, last{};
  std::string name;
  static constexpr Id duration = 900;
  static std::optional<PilotRule> parse(std::string_view input, Scope scope,
                                        AccountDelivery::Time now) {
    auto split = input.find(' ');
    auto rule = input.substr(0, split);
    if (split == input.npos ||
        (rule != "like" && rule != "ack" && rule != "status"))
      return {};
    input.remove_prefix(split + 1);
    if (input.empty() || input.front() == '0')
      return {};
    Id sender = 0;
    auto result =
        std::from_chars(input.data(), input.data() + input.size(), sender);
    if (result.ec != std::errc{} || result.ptr != input.end() ||
        sender > INT64_MAX || !sender || sender == 777000 ||
        sender == scope.account ||
        (scope.kind == Kind::user && scope.peer != sender) ||
        !now.unixSeconds || !now.grantSeconds)
      return {};
    return PilotRule{sender, now.grantSeconds, now.unixSeconds, 0,
                     std::string(rule)};
  }
  Id remaining(AccountDelivery::Time now) const {
    if (!sender || now.grantSeconds < started || now.unixSeconds < unixStart)
      return 0;
    auto elapsed =
        std::max(now.grantSeconds - started, now.unixSeconds - unixStart);
    return elapsed >= duration ? 0 : duration - elapsed;
  }
  bool matches(const Action &a) const {
    return a.triggerSender == sender && sender && a.task.id > INT64_MAX &&
           (a.task.id & INT64_MAX) == last &&
           ((name == "like" && a.task.op == Op::react && a.text == "👍") ||
            (name == "ack" && a.task.op == Op::reply &&
             a.text == "Received.") ||
            (name == "status" && a.task.op == Op::send &&
             a.text == "Available."));
  }
};
} // namespace tg
