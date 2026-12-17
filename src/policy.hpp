#pragma once
#include <cstdint>
#include <optional>
#include <string>
namespace tg {
using Id = std::uint64_t;
enum class Kind { unknown, user, group, self, service, secret };
struct Scope {
  Id account{}, principal{};
  Kind kind{};
  Id peer{}, topic{}, revision{};
  bool operator==(const Scope &) const = default;
};
enum class Mode { hidden, read_only, confirmed, directed, automatic };
// Appended only: values are part of action fingerprints and stored state.
// edit, remove (delete) and forward act on an existing message (`target`):
// edit and remove only this account's own messages in the chat; forward a
// visible message from `source` (another allowed chat or the same one).
enum class Op { none, read, send, reply, react, edit, remove, forward };
// Kind of an uploaded file other than a photo (photo keeps its own flag).
enum class Media : unsigned char { document, video, voice, audio, animation };
struct Rules {
  unsigned version{};
  Scope scope;
  Mode visibility{}, send{}, reply{}, react{}, upload{};
  // Saved Messages (the account's own chat, Kind::self) is never readable
  // unless the owner put it in the saved chat list; set only then. Even
  // then it is read-only: every write to it is denied.
  bool savedMessages{};
};
struct Task {
  Scope scope;
  Id id{};
  Op op{};
  Id target{};
  bool upload{}, photo{};
  Media media{};
  Scope source{}; // forward: the allowed chat the target message is in
  bool operator==(const Task &) const = default;
};
struct Action {
  Task task;
  std::string text, file_name, bytes;
  std::string format{};
  std::optional<std::string> replyContext{};
  Id triggerSender{};
  // A sticker the worker looked up (Telegram remote file ID and emoji, set
  // by the worker from its sticker catalog, never by an agent).
  std::string sticker{}, stickerEmoji{};
  Id scheduleAt{}; // Unix seconds; 0 sends now
  bool operator==(const Action &) const = default;
};
// Reaction text: one emoji, at most 32 UTF-8 bytes, no ASCII.
inline bool validReaction(std::string_view e) {
  if (e.empty() || e.size() > 32)
    return false;
  for (unsigned char c : e)
    if (c < 0x80 && c != 0x23 && c != 0x2a && (c < 0x30 || c > 0x39))
      return false; // keycap emoji (#, *, 0-9 + U+20E3) are allowed
  return (unsigned char)e[0] >= 0x80 || e.size() > 1;
}
// Evidence is assembled by the trusted worker, never decoded from agent input.
struct Instruction {
  Task task;
  Id expires;
};
struct Approval {
  Action action;
  Id expires;
};
struct Event {
  Scope scope;
  Id message, expires;
  bool incoming;
  Op trigger = Op::none;
  Id sender = 0, allowedSender = 0;
};
struct Evidence {
  std::optional<Instruction> instruction;
  std::optional<Approval> approval;
  std::optional<Event> event;
};
enum class Decision { deny, need_instruction, need_confirmation, ready };
Decision decide(const Rules &, const Action &, const Evidence &, Id now);
} // namespace tg
