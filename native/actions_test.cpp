// Phase C actions offline: policy, fingerprints, pre-send checks, the exact
// TDLib requests and how Telegram's answers settle each action.
#include "platform.hpp"
#include "delivery.hpp"
#include "projection.hpp"
#include "fixtures.hpp"
#include "test_preflight.hpp"
#include <filesystem>
using namespace tg;
namespace api = td::td_api;

namespace {
constexpr Scope source{1, 2, Kind::group, 5, 0, 1}; // another allowed chat
Action make(Op op, Id target, std::string text = {}) {
  Action a{{support, 60 + Id(op), op, target, false}, std::move(text), {}, {}};
  return a;
}
// A pre-send snapshot for `a` whose target is this account's own message.
Preflight own(const Action &a) {
  auto p = testPreflight(a.task, 10);
  p.target->is_outgoing_ = true;
  p.properties->can_be_edited_ = true;
  p.properties->can_be_deleted_for_all_users_ = true;
  p.properties->can_be_forwarded_ = true;
  return p;
}
void setCaption(Preflight &p, std::string text) {
  auto photo = api::make_object<api::messagePhoto>();
  photo->caption_ = api::make_object<api::formattedText>();
  photo->caption_->text_ = std::move(text);
  p.target->content_ = std::move(photo);
}

void policy() {
  using enum Decision;
  Rules r{1, support, Mode::directed, Mode::directed, Mode::directed,
          Mode::directed, Mode::directed};
  auto check = [&](const Action &a) { return decide(r, a, {}, 1); };
  CHECK(check(make(Op::edit, 17, "new")) == need_instruction);
  CHECK(check(make(Op::edit, 17)) == deny);   // no new text
  CHECK(check(make(Op::edit, 0, "x")) == deny); // no target
  CHECK(check(make(Op::remove, 17)) == need_instruction);
  CHECK(check(make(Op::remove, 17, "x")) == deny);
  auto fwd = make(Op::forward, 17);
  CHECK(check(fwd) == deny); // no source
  fwd.task.source = source;
  CHECK(check(fwd) == need_instruction);
  fwd.text = "x";
  CHECK(check(fwd) == deny);
  auto react = make(Op::react, 17, "🔥");
  CHECK(check(react) == need_instruction);
  for (auto bad : {"ok", "", "👍 ok", "<b>"}) {
    react.text = bad;
    CHECK(check(react) == deny);
  }
  react.text = "#️⃣";
  CHECK(check(react) == need_instruction);
  auto sticker = make(Op::send, 0);
  sticker.sticker = "remote";
  sticker.stickerEmoji = "😀";
  CHECK(check(sticker) == need_instruction);
  sticker.text = "caption";
  CHECK(check(sticker) == deny);
  sticker.text.clear();
  sticker.scheduleAt = 2000000000;
  CHECK(check(sticker) == need_instruction);
  auto edit = make(Op::edit, 17, "x");
  edit.scheduleAt = 2000000000;
  CHECK(check(edit) == deny); // only sends and replies are scheduled
  auto media = pdf;
  media.task.media = Media::video;
  media.replyContext = "original";
  CHECK(check(media) == need_instruction);
  media.task.photo = true;
  CHECK(check(media) == deny);
  // Read-only chats refuse every new kind.
  Rules ro{1, support, Mode::read_only, Mode::read_only, Mode::read_only,
           Mode::read_only, Mode::read_only};
  for (auto a : {make(Op::edit, 17, "x"), make(Op::remove, 17)})
    CHECK(decide(ro, a, {}, 1) == deny);
  // Fingerprints: every new field changes the approved digest.
  auto base = make(Op::send, 0, "hi");
  auto f0 = fingerprint(base);
  auto later = base;
  later.scheduleAt = 2000000000;
  auto video = pdf;
  video.task.media = Media::video;
  CHECK(fingerprint(later) != f0 && fingerprint(video) != fingerprint(pdf));
  auto other = fwd;
  other.text.clear();
  auto moved = other;
  moved.task.source.peer++;
  CHECK(fingerprint(other) != fingerprint(moved));
  std::cout << "Policy and fingerprints for edit, delete, forward, any "
               "reaction, stickers, schedules and media passed\n";
}

void preflight() {
  // Edit and delete: only this account's own message, as the owner saw it.
  auto edit = make(Op::edit, 17, "new");
  edit.replyContext = "original";
  CHECK(own(edit).permits(edit, 10));
  auto p = own(edit);
  p.target->is_outgoing_ = false;
  CHECK(!p.permits(edit, 10));
  p = own(edit);
  p.properties->can_be_edited_ = false;
  CHECK(!p.permits(edit, 10));
  p = own(edit);
  setCaption(p, "original"); // a captioned photo is editable too
  CHECK(p.permits(edit, 10));
  auto stale = edit;
  stale.replyContext = "older";
  CHECK(!own(stale).permits(stale, 10));
  auto del = make(Op::remove, 17);
  del.replyContext = "original";
  CHECK(own(del).permits(del, 10));
  p = own(del);
  p.properties->can_be_deleted_for_all_users_ = false;
  CHECK(!p.permits(del, 10));
  // Replying to a photo reads its caption (once read as text: undefined).
  auto reply = make(Op::reply, 17, "nice");
  reply.replyContext = "chart";
  p = testPreflight(reply.task, 10);
  setCaption(p, "chart");
  CHECK(p.permits(reply, 10));
  // Forward: the target is in the source chat and must be forwardable.
  auto fwd = make(Op::forward, 17);
  fwd.task.source = source;
  fwd.replyContext = "original";
  p = own(fwd);
  p.target->chat_id_ = -5;
  p.target->topic_id_ = nullptr;
  CHECK(p.permits(fwd, 10));
  p.properties->can_be_forwarded_ = false;
  CHECK(!p.permits(fwd, 10));
  p = own(fwd); // still in the destination chat: refused
  CHECK(!p.permits(fwd, 10));
  // Any reaction the chat offers for free.
  auto fire = make(Op::react, 17, "🔥");
  fire.replyContext = "original";
  p = testPreflight(fire.task, 10);
  CHECK(!p.permits(fire, 10));
  p.reactions->top_reactions_.push_back(api::make_object<api::availableReaction>(
      api::make_object<api::reactionTypeEmoji>("🔥"), false));
  CHECK(p.permits(fire, 10));
  // Stickers and media need their own chat rights.
  auto sticker = make(Op::send, 0);
  sticker.sticker = "remote";
  p = testPreflight(sticker.task, 10);
  p.target = nullptr;
  CHECK(!p.permits(sticker, 10));
  p.chat->permissions_->can_send_other_messages_ = true;
  CHECK(p.permits(sticker, 10));
  auto video = pdf;
  video.task.media = Media::video;
  video.replyContext = "original";
  p = testPreflight(video.task, 10);
  CHECK(!p.permits(video, 10));
  p.chat->permissions_->can_send_videos_ = true;
  CHECK(p.permits(video, 10));
  std::cout << "Pre-send checks: own messages only, captions, forward source, "
               "reactions, sticker and media rights passed\n";
}

void requests(const char *dir) {
  auto build = [&](const Action &a, bool caption = false) {
    return Dispatch(a, fingerprint(a), dir, caption);
  };
  {
    auto d = build(make(Op::edit, 17, "new"));
    auto &e = static_cast<api::editMessageText &>(*d.request);
    CHECK(d.request->get_id() == api::editMessageText::ID && e.chat_id_ == -3 &&
          e.message_id_ == 17 &&
          static_cast<api::inputMessageText &>(*e.input_message_content_)
                  .text_->text_ == "new" &&
          !d.createsMessage());
  }
  {
    auto d = build(make(Op::edit, 17, "new"), true);
    auto &e = static_cast<api::editMessageCaption &>(*d.request);
    CHECK(d.request->get_id() == api::editMessageCaption::ID &&
          e.caption_->text_ == "new");
  }
  {
    auto d = build(make(Op::remove, 17));
    auto &e = static_cast<api::deleteMessages &>(*d.request);
    CHECK(d.request->get_id() == api::deleteMessages::ID && e.revoke_ &&
          e.message_ids_ == std::vector<api::int53>{17});
  }
  {
    auto a = make(Op::forward, 17);
    a.task.source = source;
    auto d = build(a);
    auto &f = static_cast<api::forwardMessages &>(*d.request);
    CHECK(d.request->get_id() == api::forwardMessages::ID && f.chat_id_ == -3 &&
          f.from_chat_id_ == -5 && f.message_ids_ == std::vector<api::int53>{17} &&
          !f.send_copy_ && d.createsMessage());
    CHECK(static_cast<api::messageTopicForum &>(*f.topic_id_)
              .forum_topic_id_ == 4);
  }
  {
    auto a = make(Op::reply, 17);
    a.sticker = "CAACAgIAAxk";
    a.stickerEmoji = "😀";
    a.scheduleAt = 2000000000;
    auto d = build(a);
    auto &m = static_cast<api::sendMessage &>(*d.request);
    auto &s = static_cast<api::inputMessageSticker &>(*m.input_message_content_);
    CHECK(s.emoji_ == "😀" &&
          static_cast<api::inputFileRemote &>(*s.sticker_->sticker_).id_ ==
              "CAACAgIAAxk");
    auto &when = static_cast<api::messageSchedulingStateSendAtDate &>(
        *m.options_->scheduling_state_);
    CHECK(when.send_date_ == 2000000000 && m.reply_to_);
  }
  {
    auto a = make(Op::react, 17, "🔥");
    auto d = build(a);
    CHECK(static_cast<api::reactionTypeEmoji &>(
              *static_cast<api::addMessageReaction &>(*d.request).reaction_type_)
              .emoji_ == "🔥");
  }
  for (auto [kind, id] :
       {std::pair{Media::video, api::inputMessageVideo::ID},
        std::pair{Media::voice, api::inputMessageVoiceNote::ID},
        std::pair{Media::audio, api::inputMessageAudio::ID},
        std::pair{Media::animation, api::inputMessageAnimation::ID}}) {
    auto a = pdf;
    a.task.media = kind;
    auto d = build(a);
    CHECK(static_cast<api::sendMessage &>(*d.request)
              .input_message_content_->get_id() == id);
  }
  std::filesystem::remove_all(dir);
  CHECK(mkdir(dir, 0700) == 0);
  std::cout << "TDLib requests for edit, caption edit, delete, forward, "
               "scheduled sticker reply, any reaction and media passed\n";
}

// Telegram's answers: an edit returns the message, a deletion ok, a forward
// a list with the new (pending) message, then a send-succeeded update.
void answers(const char *dir) {
  std::vector<std::pair<Id, Delivery::Request>> sent;
  Preflight next;
  Delivery worker(
      1, dir, [&](Id id, Delivery::Request q) { sent.emplace_back(id, std::move(q)); },
      [&](const Task &) { return std::move(next); });
  Rules r{1, support, Mode::directed, Mode::directed, Mode::directed,
          Mode::directed, Mode::directed};
  Outbox box(":memory:", r, [&](const Action &a) {
    return worker.submit(box, a, 10);
  });
  auto run = [&](Action a, Preflight p) {
    next = std::move(p);
    CHECK(box.propose(a, 5).state == State::instruction);
    return box.authorize(a, 6, false);
  };
  auto edit = make(Op::edit, 17, "new");
  edit.replyContext = "original";
  CHECK(run(edit, own(edit)).state == State::pending);
  auto reply = api::make_object<api::message>();
  reply->chat_id_ = -3;
  reply->id_ = 17;
  reply->is_outgoing_ = true;
  reply->topic_id_ = api::make_object<api::messageTopicForum>(4);
  CHECK(!worker.creates(sent.back().first));
  CHECK(worker.receive(sent.back().first, *reply));
  CHECK(box.inspect(support, edit.task.id, 7) == (Status{State::sent, 17}));

  auto del = make(Op::remove, 17);
  del.replyContext = "original";
  CHECK(run(del, own(del)).state == State::pending);
  CHECK(worker.receive(sent.back().first, api::ok()));
  CHECK(box.inspect(support, del.task.id, 7) == (Status{State::sent, 17}));

  auto fwd = make(Op::forward, 17);
  fwd.task.source = source;
  fwd.replyContext = "original";
  auto p = own(fwd);
  p.target->chat_id_ = -5;
  p.target->topic_id_ = nullptr;
  CHECK(run(fwd, std::move(p)).state == State::pending);
  auto ticket = sent.back().first;
  auto &request = static_cast<api::forwardMessages &>(*sent.back().second);
  CHECK(request.options_->sending_id_ > 0 && worker.creates(ticket));
  api::messages list;
  auto pending = api::make_object<api::message>();
  pending->chat_id_ = -3;
  pending->id_ = -1000;
  pending->is_outgoing_ = true;
  pending->topic_id_ = api::make_object<api::messageTopicForum>(4);
  pending->sending_state_ = api::make_object<api::messageSendingStatePending>(
      request.options_->sending_id_);
  list.messages_.push_back(std::move(pending));
  CHECK(worker.receive(ticket, list));
  api::updateMessageSendSucceeded done;
  done.old_message_id_ = -1000;
  done.message_ = api::make_object<api::message>();
  done.message_->chat_id_ = -3;
  done.message_->id_ = 900;
  done.message_->is_outgoing_ = true;
  done.message_->topic_id_ = api::make_object<api::messageTopicForum>(4);
  CHECK(worker.receive(0, done));
  CHECK(box.inspect(support, fwd.task.id, 7) == (Status{State::sent, 900}));

  // A scheduled message settles with its scheduled copy.
  auto later = make(Op::send, 0, "later");
  later.scheduleAt = 2000000000;
  auto q = testPreflight(later.task, 10);
  q.target = nullptr;
  CHECK(run(later, std::move(q)).state == State::pending);
  auto scheduled = api::make_object<api::message>();
  scheduled->chat_id_ = -3;
  scheduled->id_ = 5000;
  scheduled->is_outgoing_ = true;
  scheduled->topic_id_ = api::make_object<api::messageTopicForum>(4);
  scheduled->scheduling_state_ =
      api::make_object<api::messageSchedulingStateSendAtDate>(2000000000, 0);
  CHECK(worker.receive(sent.back().first, *scheduled));
  CHECK(box.inspect(support, later.task.id, 7) == (Status{State::sent, 5000}));
  std::cout << "Edit, delete, forward and scheduled sends settle from "
               "Telegram's answers passed\n";
}
// Saved Messages: readable only with the owner's flag, never writable, and
// its "saved topics" count as the one scope.
void savedMessages() {
  using enum Decision;
  Scope self{1, 2, Kind::self, 1, 0, 1};
  Rules r{1, self, Mode::read_only};
  Action read{{self, 0, Op::read, 0, false}, {}, {}, {}};
  CHECK(decide(r, read, {}, 1) == deny);
  r.savedMessages = true;
  CHECK(decide(r, read, {}, 1) == ready);
  for (auto m : {Mode::directed, Mode::automatic}) {
    Rules w{1, self, m, m, m, m, m};
    w.savedMessages = true;
    Action send{{self, 5, Op::send, 0, false}, "x", {}, {}};
    CHECK(decide(w, send, {}, 1) == deny);
    auto del = send;
    del.task.op = Op::remove;
    del.task.target = 3;
    del.text.clear();
    CHECK(decide(w, del, {}, 1) == deny);
  }
  auto other = self;
  other.peer = 2; // not the account's own chat
  Rules o{1, other, Mode::read_only};
  o.savedMessages = true;
  Action foreign{{other, 0, Op::read, 0, false}, {}, {}, {}};
  CHECK(decide(o, foreign, {}, 1) == deny);
  api::chat c;
  c.id_ = 1;
  c.type_ = api::make_object<api::chatTypePrivate>(1);
  Projection view(r, 1, c, 0);
  CHECK(view.available());
  api::message m;
  m.chat_id_ = 1;
  m.id_ = 7;
  m.date_ = int(History::unixSeconds());
  m.can_be_saved_ = true;
  m.is_outgoing_ = true;
  m.topic_id_ = api::make_object<api::messageTopicSavedMessages>(42);
  auto body = api::make_object<api::messageText>();
  body->text_ = api::make_object<api::formattedText>();
  body->text_->text_ = "note to self";
  m.content_ = std::move(body);
  CHECK(view.ingest(m, 1) && view.read(self)->contains("note to self"));
  // Without the flag the same chat is not readable at all.
  Rules plain{1, self, Mode::read_only};
  Projection closed(plain, 1, c, 0);
  CHECK(!closed.available());
  std::cout << "Saved Messages readable only when the owner lists it, never "
               "writable passed\n";
}
} // namespace

int main() {
  savedMessages();
  char dir[] = TG_TMP "/tgairlock-actions-XXXXXX";
  CHECK(mkdtemp(dir));
  policy();
  preflight();
  requests(dir);
  answers(dir);
  std::filesystem::remove_all(dir);
}
