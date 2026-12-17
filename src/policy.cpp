#include "policy.hpp"
#include "format.hpp"
#include "photo.hpp"
namespace tg {
Decision decide(const Rules &r, const Action &a, const Evidence &e, Id now) {
  using enum Decision;
  const auto &t = a.task;
  const auto &s = t.scope;
  if (s.kind == Kind::self)
    return r.savedMessages && t.op == Op::read && now && r.version == 1 &&
                   s == r.scope && s.account && s.principal && s.revision &&
                   s.peer == s.account && !s.topic && !t.upload && !t.id &&
                   !t.target && a.text.empty() &&
                   r.visibility >= Mode::read_only &&
                   r.visibility <= Mode::automatic
               ? ready
               : deny;
  if (!now || r.version != 1 || s != r.scope || !s.account || !s.principal ||
      !s.peer || !s.revision ||
      (s.kind != Kind::group && s.kind != Kind::user) ||
      (s.kind == Kind::user &&
       (s.peer == s.account || s.peer == 777000 || s.topic)) ||
      r.visibility < Mode::read_only || r.visibility > Mode::automatic)
    return deny;
  if (t.upload != (!a.file_name.empty()) || t.upload != (!a.bytes.empty()))
    return deny;
  if (t.photo && (!t.upload || !photoSize(a.file_name, a.bytes)))
    return deny;
  if (!a.format.empty() &&
      ((t.op != Op::send && t.op != Op::reply && t.op != Op::edit) ||
       !validFormat(a.text, a.format)))
    return deny;
  if (t.media != Media::document && (!t.upload || t.photo))
    return deny;
  // Only sends and replies carry a sticker or a schedule; a sticker has no
  // caption and no file.
  bool message = t.op == Op::send || t.op == Op::reply;
  if ((!a.sticker.empty() || a.scheduleAt) && !message)
    return deny;
  if (!a.sticker.empty() &&
      (t.upload || !a.text.empty() || !a.format.empty() ||
       a.sticker.size() > 256 || a.stickerEmoji.size() > 64))
    return deny;
  if (a.sticker.empty() && !a.stickerEmoji.empty())
    return deny;
  if ((t.op == Op::forward) != (t.source != Scope{}))
    return deny;
  Mode action;
  bool empty = false; // the action carries no text of its own
  switch (t.op) {
  case Op::read:
    return !t.upload && a.text.empty() ? ready : deny;
  case Op::send:
    if (t.target)
      return deny;
    action = r.send;
    empty = !a.sticker.empty();
    break;
  case Op::reply:
    if (!t.target)
      return deny;
    action = r.reply;
    empty = !a.sticker.empty();
    break;
  case Op::react:
    if (!t.target || t.upload || !validReaction(a.text))
      return deny;
    action = r.react;
    break;
  // Every other write follows the chat's send mode.
  case Op::edit:
    if (!t.target || t.upload)
      return deny;
    action = r.send;
    break;
  case Op::remove:
    if (!t.target || t.upload || !a.text.empty())
      return deny;
    action = r.send;
    empty = true;
    break;
  case Op::forward:
    if (!t.target || t.upload || !a.text.empty() ||
        t.source.account != s.account || !t.source.peer ||
        !t.source.principal || !t.source.revision ||
        (t.source.kind != Kind::group && t.source.kind != Kind::user))
      return deny;
    action = r.send;
    empty = true;
    break;
  default:
    return deny;
  }
  if (!t.id || (a.text.empty() && !t.upload && !empty))
    return deny;
  bool automatic = false, directed = false, confirmed = false;
  auto require = [&](Mode m) {
    switch (m) {
    case Mode::confirmed:
      confirmed = true;
      directed = true;
      return true;
    case Mode::directed:
      directed = true;
      return true;
    case Mode::automatic:
      automatic = true;
      return true;
    default:
      return false;
    }
  };
  if (!require(action) || (t.upload && !require(r.upload)))
    return deny;
  // Automatic preset permits narrower operation rules. Other presets impose
  // floors.
  if (r.visibility != Mode::automatic && !require(r.visibility))
    return deny;
  if (automatic) {
    // Owner-enabled reply rules: fixed texts and a thumbs-up only.
    if (directed || t.upload || !a.format.empty() || !e.event ||
        (!message && t.op != Op::react) || !a.sticker.empty() || a.scheduleAt ||
        (t.op == Op::react && a.text != "👍"))
      return deny;
    auto &event = *e.event;
    if (!event.incoming || event.scope != s || !event.message ||
        event.expires <= now || event.expires - now > 30 || !event.sender ||
        event.sender != event.allowedSender || event.sender == s.account ||
        event.sender == 777000 || event.trigger != t.op ||
        (s.kind == Kind::user && event.sender != s.peer) ||
        (t.op != Op::send && event.message != t.target))
      return deny;
    if (t.op == Op::send && a.text != "Available.")
      return deny;
    if (t.op == Op::reply && a.text != "Received.")
      return deny;
    return ready;
  }
  if (!e.instruction || e.instruction->task != t ||
      e.instruction->expires <= now)
    return need_instruction;
  if (confirmed &&
      (!e.approval || e.approval->action != a || e.approval->expires <= now))
    return need_confirmation;
  return ready;
}
} // namespace tg
