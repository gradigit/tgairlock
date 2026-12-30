#pragma once
#include "access.hpp"
#include "account_delivery.hpp"
#include "attachment_review.hpp"
#include "feed.hpp"
#include "pilot_rule.hpp"
#include "quote.hpp"
#include <ctime>
#include <fcntl.h>
#include <filesystem>
#include <set>
namespace tg {
// Set by the worker before construction; selects the reported network label.
inline bool pilotMainNetwork = false;
// All calls hold the reader's delivery barrier. MCP threads can only propose,
// inspect or cancel. The account loop is the only consumer of TDLib evidence.
class PilotChat {
  friend class Pilot;
  size_t slot;
  Feed &feed;
  const Scope readScope;
  Scope scope;
  PilotRule rule;
  Mode mode = Mode::confirmed;
  static std::string modeName(Mode value) {
    switch (value) {
    case Mode::automatic:
      return "automatic";
    case Mode::confirmed:
      return "confirmed";
    case Mode::directed:
      return "directed";
    case Mode::hidden:
      return "hidden";
    case Mode::read_only:
      return "readonly";
    default:
      throw std::runtime_error("invalid pilot mode");
    }
  }
  std::string policyId() const {
    return sha256("pilot-v1/" + std::to_string(scope.account) + "/" +
                  std::to_string(scope.principal) + "/" +
                  std::to_string(int(scope.kind)) + "/" +
                  std::to_string(scope.peer) + "/" +
                  std::to_string(scope.topic) + "/" +
                  std::to_string(scope.revision) + "/" + modeName(mode));
  }
  bool offline;

  AccountDelivery::Clock clock;
  AccountDelivery &worker;
  Outbox box;
  static std::string staging(const std::string &path) {
    auto root = path + ".uploads";
    struct stat st{};
    if ((mkdir(root.c_str(), 0700) && errno != EEXIST) ||
        lstat(root.c_str(), &st) || !S_ISDIR(st.st_mode) ||
        st.st_uid != geteuid() || (st.st_mode & 07777) != 0700 ||
        !ipc::noExtendedAcl(root.c_str(), st))
      throw std::runtime_error("private upload directory unavailable");
    return root;
  }
  static Rules policy(Scope s, Mode value = Mode::confirmed) {
    return {1,
            s,
            value,
            value,
            value,
            value,
            value == Mode::automatic ? Mode::hidden : value};
  }
  bool replaceMode(Mode value, PilotRule grant = {}) {
    auto next = scope;
    ++next.revision;
    if (!box.replace(policy(next, value)))
      return false;
    scope = next;
    mode = value;
    rule = std::move(grant);
    // Autonomy applies only in "send after approval" mode.
    if (value != Mode::directed) {
      autonomousLimit = 0;
      autonomousQueue.clear();
    }
    return true;
  }
  void disarm() {
    if (mode == Mode::automatic && !replaceMode(Mode::read_only))
      box.stop();
  }
  bool available() const {
    return feed.fresh(clock().continuousMs) && slot < feed.scopes().size() &&
           feed.scopes()[slot].rules.scope == readScope &&
           feed.visible(feed.scopes()[slot]);
  }

  // A forward's source: a visible allowed chat whose read scope matches.
  const Feed::Entry *sourceEntry(const Scope &source) const {
    for (auto &e : feed.scopes())
      if (e.rules.scope == source && feed.visible(e))
        return &e;
    return nullptr;
  }
  bool current(const Action &a) const {
    if (!available() || a.task.scope != scope)
      return false;
    if (mode == Mode::automatic)
      return rule.remaining(clock()) && rule.matches(a) &&
             feed.scopes()[slot].view->target(readScope, rule.last) ==
                 "/" + rule.name;
    if (a.task.op == Op::send)
      return !a.task.target && !a.replyContext;
    if (a.task.op == Op::forward) {
      auto *from = sourceEntry(a.task.source);
      return from && a.replyContext &&
             a.replyContext == from->view->target(a.task.source, a.task.target);
    }
    // Reply, react, edit and delete: the target as the owner saw it.
    return (a.task.op == Op::reply || a.task.op == Op::react ||
            a.task.op == Op::edit || a.task.op == Op::remove) &&
           a.replyContext &&
           a.replyContext ==
               feed.scopes()[slot].view->target(readScope, a.task.target);
  }

  static const char *operationName(Op op) {
    switch (op) {
    case Op::react:
      return "react";
    case Op::reply:
      return "reply";
    case Op::edit:
      return "edit";
    case Op::remove:
      return "delete";
    case Op::forward:
      return "forward";
    default:
      return "send";
    }
  }
  // Review fields for the owner: sticker, schedule and a forward's source.
  std::string actionFields(const Action &a) const {
    std::string out;
    if (!a.sticker.empty())
      out += ",\"sticker\":" + quoteText(a.stickerEmoji.empty()
                                               ? std::string("sticker")
                                               : a.stickerEmoji);
    if (a.scheduleAt)
      out += ",\"scheduleAt\":" + std::to_string(a.scheduleAt);
    if (a.task.op == Op::forward)
      if (auto *from = sourceEntry(a.task.source)) {
        auto title = feed.title(*from);
        out += ",\"sourceChat\":" +
               quoteText(title.empty() ? from->alias : title);
      }
    return out;
  }

public:
  // Whether a pilot chat may stop a leftover autonomous limit: autonomy
  // applies only in "send after approval" mode.
  bool directed() const { return mode == Mode::directed; }
  std::string currentPolicy() const { return policyId(); }
  // Owner only (signed bulk change or a chat added with a starting mode):
  // read only or "send after approval", bound to the policy the owner saw.
  bool canSetMode(Mode value, const std::string &policy) {
    return (value == Mode::read_only || value == Mode::directed) &&
           policy == policyId() && available() && !box.paused() &&
           readScope.kind != Kind::self &&
           (mode == Mode::read_only || mode == Mode::directed ||
            mode == Mode::confirmed);
  }
  bool setMode(Mode value) { return value == mode || replaceMode(value); }
  void incoming(Outbox::Incoming m) {
    if (mode != Mode::automatic || !available() || m.scope != readScope ||
        m.sender != rule.sender || m.created <= rule.unixStart ||
        m.body != "/" + rule.name || !rule.remaining(clock()) ||
        feed.scopes()[slot].view->target(readScope, m.message) != m.body)
      return;
    m.scope = scope;
    auto result = box.automate(m, rule.sender, clock().unixSeconds);
    if (result.state == State::checking)
      rule.last = m.message;
  }
  void changed(Scope source, Id message) {
    if (source == readScope)
      box.invalidateSource(scope, message);
  }
  PilotChat(size_t index, Feed &f, const std::string &path, bool replay,
            AccountDelivery::Clock time, AccountDelivery &delivery,
            Mode initial, Outbox::Store store, std::string_view ownerKey)
      : slot(index), feed(f), readScope(f.scopes().at(index).rules.scope),
        scope(readScope), offline(replay), clock(std::move(time)),
        worker(delivery),
        box(
            path.c_str(), policy(scope, initial),
            [this](const Action &a) {
              if (!current(a))
                return Status{State::failed};
              return worker.dispatch(box, a);
            },
            [this](const Task &t, Id expires) {
              return available() && worker.begin(box, t, expires);
            },
            index == 0, store, ownerKey) {
    if (!path.empty() && path.front() != ':')
      autonomousFile = path + ".autonomous";
    loadAutonomous();
    auto r = box.current();
    scope.revision = r.scope.revision;
    mode = r.visibility;
    if (r.scope != scope ||
        (mode != Mode::confirmed && mode != Mode::directed &&
         mode != Mode::read_only && mode != Mode::automatic &&
         mode != Mode::hidden) ||
        r.send != mode || r.reply != mode ||
        r.upload != policy(scope, mode).upload || r.react != mode)
      throw std::runtime_error("invalid pilot scope");
    if (mode == Mode::hidden && !feed.revokeSlot(slot))
      throw std::runtime_error("invalid hidden slot");
    disarm();
  }
  // Autonomous sending: proposals in "send after approval" mode are approved
  // by the worker itself, up to `autonomousLimit` per rolling hour, through
  // the same path as an owner decision. Set only from the owner's roster.
  unsigned autonomousLimit = 0;
  std::deque<Id> autonomousSends;
  // The hourly count survives worker restarts (otherwise a forced restart
  // would reset the limit): Unix send times, one per line, beside the
  // chat's outbox in the worker's private folder.
  std::string autonomousFile;
  void loadAutonomous() {
    if (autonomousFile.empty())
      return;
    FILE *in = fopen(autonomousFile.c_str(), "re");
    if (!in)
      return;
    auto unixNow = Id(std::time(nullptr));
    auto now = clock().grantSeconds;
    long long t;
    while (fscanf(in, "%lld", &t) == 1)
      if (t > 0 && Id(t) <= unixNow && unixNow - Id(t) < 3600)
        autonomousSends.push_back(now - std::min(now, unixNow - Id(t)));
    fclose(in);
  }
  void saveAutonomous() {
    if (autonomousFile.empty())
      return;
    auto unixNow = Id(std::time(nullptr));
    auto now = clock().grantSeconds;
    std::string text;
    for (auto t : autonomousSends)
      text += std::to_string(unixNow - (now - std::min(now, t))) + "\n";
    auto tmp = autonomousFile + ".tmp";
    unlink(tmp.c_str());
    int fd = open(tmp.c_str(), O_WRONLY | O_CREAT | O_EXCL | O_CLOEXEC |
                                   O_NOFOLLOW, 0600);
    // Fail closed: if the count cannot be saved, stop autonomous sending.
    if (fd < 0 ||
        write(fd, text.data(), text.size()) != ssize_t(text.size()) ||
        fsync(fd) || close(fd) ||
        rename(tmp.c_str(), autonomousFile.c_str())) {
      autonomousLimit = 0;
      unlink(tmp.c_str());
    }
  }
  std::set<Id> autonomousActions; // action IDs approved autonomously
  // Autonomous proposals that arrived while another send was being checked;
  // approved in order once the account is free, within the same limit.
  std::deque<Id> autonomousQueue;
  Status autoSend(Id id, Id now) {
    for (auto &r : box.reviews(now))
      if (r.action->task.id == id && r.stage == State::instruction &&
          current(*r.action)) {
        auto sent = box.authorize(*r.action, now, false);
        if (sent.state == State::checking) {
          autonomousSends.push_back(now);
          autonomousActions.insert(id);
          saveAutonomous();
        }
        return sent;
      }
    return {};
  }
  bool autonomousAllowed(Id now) {
    while (!autonomousSends.empty() && autonomousSends.front() + 3600 <= now)
      autonomousSends.pop_front();
    return autonomousLimit && mode == Mode::directed && !box.paused() &&
           autonomousSends.size() < autonomousLimit;
  }
  std::string_view manualAccess() {
    if (!available() || box.paused())
      return "disabled";
    if (mode == Mode::directed && autonomousLimit)
      return "autonomous";
    if (mode == Mode::directed)
      return "directed";
    if (mode == Mode::confirmed)
      return "confirmed";
    return "disabled";
  }
  std::optional<Scope> uploadScope() {
    if (manualAccess() == "disabled")
      return {};
    return scope;
  }
  // A proposal as the worker assembled it from an agent's request. Sticker
  // fields come from the worker's sticker catalog, never from the agent.
  struct Draft {
    Op op = Op::send;
    Id target = 0;
    std::string_view text, format, token;
    bool photo = false;
    Media media = Media::document;
    std::string sticker, stickerEmoji;
    Id scheduleAt = 0;
    Scope source{}; // forward: read scope of the source chat
    // The owner set this kind of action to "Ask me": never autonomous.
    bool needsOwner = false;
  };
  Status action(std::string_view operation, Id id, const Draft &d,
                Upload &upload) {
    if (!available())
      return {};
    auto now = clock().grantSeconds;
    if (operation == "propose_action") {
      if (d.text.size() > 4096 || d.text.find(char(0)) != d.text.npos)
        return {};
      Action draft{{scope, id, d.op, d.target},
                   std::string(d.text),
                   {},
                   {},
                   std::string(d.format)};
      draft.sticker = d.sticker;
      draft.stickerEmoji = d.stickerEmoji;
      draft.scheduleAt = d.scheduleAt;
      draft.task.source = d.source;
      if (!d.token.empty()) {
        if ((d.op != Op::send && d.op != Op::reply) ||
            !upload.attach(draft, d.token, now))
          return {};
        draft.task.photo = d.photo;
        draft.task.media = d.media;
      } else if (d.photo || d.media != Media::document)
        return {};
      if (d.op == Op::forward) {
        auto *from = sourceEntry(d.source);
        if (!from)
          return {};
        draft.replyContext = from->view->target(d.source, d.target);
      } else if (d.target)
        draft.replyContext =
            feed.scopes()[slot].view->target(readScope, d.target);
      // The target must be a readable message (text or a caption, possibly
      // empty for media without one).
      if (d.target && (!draft.replyContext || draft.replyContext->size() > 4096))
        return {};
      auto status = box.propose(std::move(draft), now);
      if (status.state == State::instruction && !d.needsOwner &&
          autonomousAllowed(now)) {
        if (worker.busy()) {
          // Waits like any approval-mode proposal; poll() sends it when
          // the account is free, if the limit and mode still allow.
          if (autonomousQueue.size() < 64)
            autonomousQueue.push_back(id);
          return status;
        }
        auto sent = autoSend(id, now);
        if (sent.state != State::unavailable)
          return sent;
      }
      return status;
    }
    if (operation != "cancel_action" && operation != "get_action")
      return {};
    return box.inspect(scope, id, now, operation == "cancel_action");
  }
  Scope identity() const { return scope; }
  bool simulated() const { return offline; }
  void stop() {
    box.stop();
    disarm();
  }
  bool hide() {
    if (mode == Mode::hidden)
      return true;
    return replaceMode(Mode::hidden) && feed.revokeSlot(slot);
  }
  bool decideOwner(const std::string &line) {
    std::string prefix = offline ? "offline " : "pilot ";
    if (line == prefix + "stop") {
      stop();
      return true;
    }
    if (line == prefix + "hide " + policyId() && slot < feed.scopes().size() &&
        feed.scopes()[slot].rules.visibility != Mode::hidden)
      return hide();
    if (mode == Mode::hidden && slot < feed.scopes().size() &&
        line == prefix + "restore " + policyId())
      return replaceMode(Mode::read_only) && feed.restoreSlot(slot);
    if (!available())
      return false;
    if (line.starts_with(prefix + "policy ")) {
      // Saved Messages is read-only whatever the mode says.
      if (box.paused() || readScope.kind == Kind::self)
        return false;
      auto start = prefix + "policy ";
      auto end = " " + policyId();
      if (!line.ends_with(end) || line.size() <= start.size() + end.size())
        return false;
      auto arg = std::string_view(line).substr(
          start.size(), line.size() - start.size() - end.size());
      for (auto value : {Mode::confirmed, Mode::directed, Mode::read_only})
        if (value != mode && arg == modeName(value))
          return replaceMode(value);
      if (mode == Mode::automatic)
        return false;
      auto grant = PilotRule::parse(arg, scope, clock());
      return grant && replaceMode(Mode::automatic, *grant);
    }
    auto now = clock().grantSeconds;
    for (auto &r : box.reviews(now)) {
      if (line == prefix + "reject " + r.fingerprint)
        return box.inspect(scope, r.action->task.id, now, true).state ==
               State::cancelled;
      bool confirm = r.stage == State::confirmation;
      bool direct = mode == Mode::directed;
      auto verb = prefix +
                  (direct    ? "submit"
                   : confirm ? "confirm"
                             : "instruct") +
                  (r.action->task.upload ? "file " : " ");
      if (line == verb + r.fingerprint && current(*r.action))
        return box.authorize(*r.action, now, confirm).state ==
               (direct || confirm ? State::checking : State::confirmation);
    }
    return false;
  }
  std::string preview(std::string_view line) {
    if (available())
      for (auto &r : box.reviews(clock().grantSeconds)) {
        if (!current(*r.action))
          continue;
        auto page = attachments::attachmentPreview(r, line);
        if (!page.empty())
          return page;
      }
    return {};
  }
  std::string snapshot() {
    std::string items;
    if (available())
      for (auto &r : box.reviews(clock().grantSeconds)) {
        if (!current(*r.action)) {
          box.inspect(scope, r.action->task.id, clock().grantSeconds, true);
          continue;
        }
        if (!items.empty())
          items += ',';
        auto &a = *r.action;
        items +=
            "{\"id\":" + quoteText(r.fingerprint) + ",\"peer\":" +
            quoteText(std::to_string(feed.scopes()[slot].chat())) +
            ",\"topic\":" + std::to_string(scope.topic) +
            ",\"action\":" + quoteText(std::to_string(a.task.id)) +
            ",\"operation\":" + quoteText(operationName(a.task.op)) +
            actionFields(a) +
            ",\"text\":" + quoteText(a.text) +
            ",\"format\":" + quoteText(a.format) + ",\"replyContext\":" +
            (a.replyContext ? quoteText(*a.replyContext) : "null") +
            ",\"target\":" + quoteText(std::to_string(a.task.target)) +
            ",\"stage\":" +
            quoteText(r.stage == State::confirmation ? "confirm" : "instruct") +
            ",\"remaining\":" + std::to_string(r.remaining) +
            attachments::attachmentFields(r) + "}";
      }
    std::string automatic;
    if (mode == Mode::automatic && available()) {
      automatic =
          ",\"automaticRule\":" + quoteText(rule.name) +
          ",\"automaticSender\":" + quoteText(std::to_string(rule.sender)) +
          ",\"automaticRemaining\":" + std::to_string(rule.remaining(clock()));
      if (rule.last) {
        auto state = box.inspect(scope, rule.last | (Id{1} << 63),
                                 clock().unixSeconds, false)
                         .state;
        auto status = state == State::checking    ? "checking"
                      : state == State::pending   ? "pending"
                      : state == State::sent      ? "sent"
                      : state == State::failed    ? "failed"
                      : state == State::cancelled ? "cancelled"
                                                  : "unknown";
        automatic +=
            ",\"automaticSource\":" + quoteText(std::to_string(rule.last)) +
            ",\"automaticState\":" + quoteText(status);
      }
    }
    std::string history;
    constexpr std::string_view labels[] = {
        "unavailable", "conflict", "instruction", "confirmation",
        "cancelled",   "expired",  "dispatching", "unknown",
        "sent",        "failed",   "pending",     "checking"};
    for (auto &event : box.pilotHistory()) {
      auto index = size_t(event.status.state);
      if (!history.empty())
        history += ',';
      history +=
          "{\"id\":" + std::to_string(event.sequence) +
          ",\"time\":" + std::to_string(event.time) +
          ",\"action\":" + quoteText(event.action) + ",\"state\":" +
          quoteText(index < std::size(labels) ? labels[index] : "unknown") +
          ",\"receipt\":" + quoteText(std::to_string(event.status.receipt)) +
          "}";
    }
    automatic += ",\"history\":[" + history + "]";
    return automatic + std::string(",\"stopped\":") +
           (box.paused() ? "true" : "false") +
           ",\"pilotMode\":" + quoteText(modeName(mode)) +
           ",\"policyId\":" + quoteText(policyId()) + ",\"pilot\":" +
           quoteText(offline            ? "offline"
                     : pilotMainNetwork ? "prod"
                                        : "testdc") +
           ",\"account\":" + quoteText(std::to_string(scope.account)) +
           ",\"items\":[" + items + "]";
  }
  void poll() {
    auto now = clock();
    if (mode == Mode::automatic && (!available() || !rule.remaining(now)))
      disarm();
    box.sweep(now.grantSeconds);
    while (!autonomousQueue.empty() && !worker.busy() &&
           autonomousAllowed(now.grantSeconds)) {
      auto id = autonomousQueue.front();
      autonomousQueue.pop_front();
      autoSend(id, now.grantSeconds);
    }
    if (!autonomousAllowed(now.grantSeconds) && !autonomousQueue.empty() &&
        (mode != Mode::directed || !autonomousLimit || box.paused()))
      autonomousQueue.clear(); // left for the owner to approve
    if (!available()) {
      for (auto &r : box.reviews(now.grantSeconds))
        box.inspect(scope, r.action->task.id, now.grantSeconds, true);
    }
  }
};

class Pilot {
  Feed &feed;
  Id client;
  bool offline;
  static std::string slotFile(const std::string &path, size_t i) {
    return i ? path + "." + std::to_string(i + 1) : path;
  }
  // `files` lists each chat's permanent storage number and whether that
  // storage is new. Without it, storage follows the slot order.
  using Files = std::vector<std::pair<unsigned, bool>>;
  static Files layout(size_t count, Files files) {
    if (files.empty())
      for (size_t i = 0; i < count; ++i)
        files.emplace_back(unsigned(i), false);
    if (files.size() != count || files.front().first != 0)
      throw std::runtime_error("invalid pilot roster");
    return files;
  }
  static Outbox::Store inspect(const std::string &path, size_t count, bool list,
                               const Files &files) {
    if (!count || count > 128 || (!list && count != 1))
      throw std::runtime_error("invalid pilot roster");
    // Staging survives normal cleanup. Its presence also witnesses a
    // previous start if the entire SQLite set was removed.
    struct stat st{};
    bool existing = !lstat((path + ".uploads").c_str(), &st);
    if (!existing && errno != ENOENT)
      throw std::runtime_error("unknown pilot storage");
    auto check = [&](const std::string &file, bool fresh = false) {
      if (existing && !fresh) {
        if (lstat(file.c_str(), &st) || !S_ISREG(st.st_mode) ||
            st.st_nlink != 1 || st.st_uid != geteuid() ||
            (st.st_mode & 07777) != 0600 || st.st_size == 0 ||
            !ipc::noExtendedAcl(file.c_str(), st))
          throw std::runtime_error("invalid pilot storage");
      } else {
        for (auto suffix : {"", "-wal", "-shm", "-journal"})
          if (!lstat((file + suffix).c_str(), &st) || errno != ENOENT)
            throw std::runtime_error("incomplete pilot storage");
      }
    };
    check((std::filesystem::path(path).parent_path() / "automatic-quota.sqlite")
              .string());
    for (auto &[number, fresh] : files)
      check(slotFile(path, number), fresh);
    return existing ? Outbox::Store::existingPilot : Outbox::Store::newPilot;
  }
  const Files files;
  const Outbox::Store store;
  AccountDelivery worker;
  std::vector<std::unique_ptr<PilotChat>> chats;
  void completeRevocation() {
    for (auto &chat : chats) {
      if (!chat->box.paused())
        chat->stop();
      if (!chat->hide())
        throw std::runtime_error("revocation failed");
    }
    chats.front()->box.finishRevocation();
  }

public:
  Pilot(Feed &f, Id id, const std::string &path, bool replay,
        AccountDelivery::Clock time, Delivery::Submit submit, bool list,
        std::string_view ownerKey, Files storage = {})
      : feed(f), client(id), offline(replay),
        files(layout(f.scopes().size(), std::move(storage))),
        store(inspect(path, f.scopes().size(), list, files)),
        worker(id, f.scopes().at(0).rules.scope.account,
               PilotChat::staging(path), time, std::move(submit)) {
    bool stopped = false;
    for (size_t i = 0; i < f.scopes().size(); ++i) {
      auto file = slotFile(path, files[i].first);
      // A chat added to an existing pilot starts with fresh storage.
      auto kind = store == Outbox::Store::existingPilot && files[i].second
                      ? Outbox::Store::newPilot
                      : store;
      chats.push_back(std::make_unique<PilotChat>(
          i, f, file, replay, time, worker,
          list ? Mode::read_only : Mode::confirmed, kind, ownerKey));
      stopped |= chats.back()->box.paused();
    }
    // Complete an interrupted global stop before accepting any proposal.
    if (chats.front()->box.revocationPending())
      completeRevocation();
    else if (stopped)
      stop();
  }
  PilotChat *find(std::string_view alias) {
    for (size_t i = 0; i < feed.scopes().size(); ++i)
      if (feed.scopes()[i].alias == alias &&
          feed.scopes()[i].rules.visibility != Mode::hidden)
        return chats.at(i).get();
    return nullptr;
  }
  PilotChat &at(size_t i) { return *chats.at(i); }
  void stop() {
    for (auto &chat : chats)
      chat->stop();
  }
  void revokeAll() {
    chats.front()->box.beginRevocation();
    completeRevocation();
    feed.revoke();
  }
  bool decideOwner(size_t index, const std::string &command) {
    if (command == (offline ? "offline stop" : "pilot stop")) {
      stop();
      return true;
    }
    // Stop applies to every chat, so resume does too.
    if (command == (offline ? "offline resume" : "pilot resume")) {
      bool ok = true;
      for (auto &chat : chats)
        ok = chat->box.resumeSending() && ok;
      return ok;
    }
    return at(index).decideOwner(command);
  }
  void changed(Scope source, Id message) {
    for (auto &chat : chats)
      chat->changed(source, message);
  }
  void incoming(const Outbox::Incoming &message) {
    for (auto &chat : chats)
      if (chat->readScope == message.scope)
        chat->incoming(message);
  }
  void autonomous(size_t i, unsigned limit) { at(i).autonomousLimit = limit; }
  std::string modeOf(size_t i) { return PilotChat::modeName(at(i).mode); }
  // Called after Telegram confirms a new message from an agent action:
  // alias, chat, message ID, action ID, how it was approved, text.
  std::function<void(const std::string &, api::int53, api::int53,
                     const std::string &, const std::string &,
                     const std::string &)>
      onAgentSent;
  // The sticker (Telegram remote file ID) of a waiting proposal, so the
  // owner's review can show the actual image, not only its emoji.
  std::string stickerOf(std::string_view fingerprint) {
    for (auto &chat : chats)
      if (chat->available())
        for (auto &r : chat->box.reviews(chat->clock().grantSeconds))
          if (r.fingerprint == fingerprint && chat->current(*r.action))
            return r.action->sticker;
    return {};
  }
  std::string summary(size_t i) {
    auto &chat = at(i);
    // Pending approvals per chat, so the window can badge and switch to it.
    size_t pending = 0;
    if (chat.available())
      for (auto &r : chat.box.reviews(chat.clock().grantSeconds))
        if (chat.current(*r.action))
          ++pending;
    return ",\"mode\":" + quoteText(PilotChat::modeName(chat.mode)) +
           ",\"policyId\":" + quoteText(chat.policyId()) +
           ",\"pending\":" + std::to_string(pending) +
           ",\"auto\":" + std::to_string(chat.autonomousLimit);
  }
  void poll() {
    for (auto &chat : chats)
      chat->poll();
    worker.poll();
  }
  bool receive(Id ticket, Collector::Result &result) {
    // Capture a send confirmation before the delivery worker consumes it.
    api::int53 sentChat = 0, sentId = 0;
    std::string sentText;
    // Telegram confirms a send either with updateMessageSendSucceeded or,
    // when it completes at once, with the final message as the reply.
    const api::message *m = nullptr;
    if (!ticket && result &&
        result->get_id() == api::updateMessageSendSucceeded::ID)
      m = static_cast<api::updateMessageSendSucceeded &>(*result)
              .message_.get();
    else if (ticket && result && result->get_id() == api::message::ID &&
             !static_cast<api::message &>(*result).sending_state_ &&
             worker.creates(ticket)) // not an edit
      m = static_cast<api::message *>(result.get());
    else if (ticket && result && result->get_id() == api::messages::ID &&
             worker.creates(ticket)) { // a forward completed at once
      auto &list = static_cast<api::messages &>(*result).messages_;
      if (list.size() == 1 && list.front() && !list.front()->sending_state_)
        m = list.front().get();
    }
    if (m && m->is_outgoing_ && m->id_ > 0) {
      sentChat = m->chat_id_;
      sentId = m->id_;
      // The text, or a media message's caption, for the ledger.
      if (m->content_) {
        const api::object_ptr<api::formattedText> *t = nullptr;
        switch (m->content_->get_id()) {
        case api::messageText::ID:
          t = &static_cast<const api::messageText &>(*m->content_).text_;
          break;
        case api::messagePhoto::ID:
          t = &static_cast<const api::messagePhoto &>(*m->content_).caption_;
          break;
        case api::messageVideo::ID:
          t = &static_cast<const api::messageVideo &>(*m->content_).caption_;
          break;
        case api::messageDocument::ID:
          t = &static_cast<const api::messageDocument &>(*m->content_).caption_;
          break;
        case api::messageAudio::ID:
          t = &static_cast<const api::messageAudio &>(*m->content_).caption_;
          break;
        case api::messageAnimation::ID:
          t = &static_cast<const api::messageAnimation &>(*m->content_).caption_;
          break;
        case api::messageVoiceNote::ID:
          t = &static_cast<const api::messageVoiceNote &>(*m->content_).caption_;
          break;
        }
        sentText = t && *t ? (*t)->text_ : "";
      }
    }
    bool handled = receiveInner(ticket, result);
    if (sentId)
      for (size_t i = 0; i < chats.size() && i < feed.scopes().size(); ++i) {
        auto &e = feed.scopes()[i];
        if (e.chat() != sentChat)
          continue;
        auto action = chats[i]->box.actionForReceipt(Id(sentId));
        if (!action)
          continue;
        auto how = chats[i]->autonomousActions.contains(std::stoull(*action))
                       ? "autonomous"
                       : "you";
        if (onAgentSent)
          onAgentSent(e.alias, sentChat, sentId, *action, how, sentText);
        if (e.view)
          e.view->markAgent(Id(sentId));
        break;
      }
    return handled;
  }
  bool receiveInner(Id ticket, Collector::Result &result) {
    // Apply edits and deletions before the collector processes an update.
    // Leave authorization updates available to the login state machine.
    // Invalidate older checks before the feed callback starts a new one.
    if (!ticket && result && result->get_id() == api::updateNewMessage::ID) {
      bool handled = worker.receive(client, ticket, result);
      if (result)
        feed.receive(0, *result);
      return handled;
    }
    if (!ticket && result)
      feed.receive(0, *result);
    bool handled = worker.receive(client, ticket, result);
    if (ticket && !handled && result)
      feed.receive(ticket, *result);
    return handled;
  }
  void closed() { worker.closed(); }
};
} // namespace tg
