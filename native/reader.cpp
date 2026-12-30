#include "agent_jobs.hpp"
#include "digest.hpp"
#include "feed.hpp"
#include "login.hpp"
#include "owner_server.hpp"
#include "telemetry.hpp"
#include "permission_probe.hpp"
#include "shutdown.hpp"
#ifdef TG_TEST_WRITER
#include "admin_jobs.hpp"
#include "directory.hpp"
#include "ledger.hpp"
#include "stickers.hpp"
#include "pilot.hpp"
#include "pilot_replay.hpp"
#include "roster.hpp"
#include <atomic>
#include <thread>
#include <charconv>
#include <map>
#include <sys/wait.h>
#else
#include "reader_access.hpp"
#define TG_READ_ONLY
#endif
#include "rpc.hpp"
#ifdef TG_TEST_WRITER
#include "attachment_rpc.hpp"
#endif
#include <csignal>
#include <future>
#include <filesystem>
#include <td/telegram/Client.h>
using namespace tg;
namespace {
unique_ptr<Feed> feed;
Broker broker;
jobs::MediaFolder mediaFolder;
#ifdef TG_TEST_WRITER
// Production pilot only: the saved chat list, its folder, and a request to
// restart the account worker after an owner changed the list.
optional<roster::Roster> liveRoster;
string stateDir;
atomic<bool> restartRequested{false};
// Started without a terminal from saved list and secrets (launchd service).
bool unattendedStart = false;
// Saved secrets skip the setup questions, but a login (phone, code,
// password) still needs a person: prompt when a terminal is attached
// (the owner re-running the worker by hand), exit when started by launchd.
bool foregroundTerminal() {
  for (int fd = 0; fd < 3; ++fd)
    if (!isatty(fd) || tcgetpgrp(fd) != getpgrp())
      return false;
  return true;
}
unique_ptr<Directory> chatDirectory;
unique_ptr<Ledger> ledger;
// Agent requests for setting changes the owner set to "Ask me". Kept in
// memory: they expire after a day and a restart clears them.
struct SettingRequest {
  uint64_t id;
  string setting, alias, value, reason;
  string command; // roster command run on approval; empty: the app applies it
  Id created;
  string state = "waiting_for_owner"; // approved, rejected, expired, done
  string mode = {};                   // sending: off, approval, autonomous
  unsigned perHour = 0;
  string title = {}; // add_chat: the chat's real title, resolved here
  // join_chat and create_group run on Telegram once approved.
  string join = {};
  vector<api::int53> members = {};
  string result = {}; // what Telegram answered, after approval
};
// Agents look stickers up here; proposals can only name these.
StickerCatalog stickerCatalog;
vector<SettingRequest> settingRequests;
// Why the last owner change was refused, shown once in the app.
string ownerError;
// The owner may replace the signing key (e.g. with a fingerprint-only one).
// The folder and outboxes stay bound to the original key from --owner-key;
// this file names the key that now signs, with its proof of possession.
// It lives in the worker's private folder; the old key stops working.
string rotationFile;
optional<string> loadRotation(const string &path) {
  int fd = open(path.c_str(), O_RDONLY | O_CLOEXEC | O_NOFOLLOW);
  if (fd < 0) {
    if (errno == ENOENT)
      return nullopt;
    throw runtime_error("unreadable owner rotation");
  }
  struct stat st{};
  string text;
  bool ok = !fstat(fd, &st) && S_ISREG(st.st_mode) && st.st_nlink == 1 &&
            st.st_uid == geteuid() && (st.st_mode & 07777) == 0600 &&
            st.st_size < 8192; // Linux keys and signatures are longer
  if (ok) {
    text.resize(size_t(st.st_size));
    ok = read(fd, text.data(), text.size()) == ssize_t(text.size());
  }
  close(fd);
  istringstream in(text);
  string magic, pub, sig;
  if (!ok || !(in >> magic >> pub >> sig) ||
      magic != "tgk-owner-rotation-v1" || !owner::verifyRotation(pub, sig))
    throw runtime_error("invalid owner rotation");
  return pub;
}
void saveRotation(const string &path, const string &pub, const string &sig) {
  auto text = "tgk-owner-rotation-v1 " + pub + " " + sig + "\n";
  auto tmp = path + ".tmp";
  unlink(tmp.c_str());
  int fd = open(tmp.c_str(), O_WRONLY | O_CREAT | O_EXCL | O_CLOEXEC |
                                 O_NOFOLLOW, 0600);
  bool ok = fd >= 0 &&
            write(fd, text.data(), text.size()) == ssize_t(text.size()) &&
            !fsync(fd);
  ok = fd >= 0 && !close(fd) && ok;
  if (!ok || rename(tmp.c_str(), path.c_str()))
    throw runtime_error("cannot save owner rotation");
}
uint64_t nextRequestId = 1;
constexpr Id requestLifetime = 86400;
void expireRequests() {
  auto now = History::unixSeconds();
  for (auto &r : settingRequests)
    if (r.state == "waiting_for_owner" && now - r.created >= requestLifetime)
      r.state = "expired";
  // Keep decided requests for an hour so agents can read the outcome.
  std::erase_if(settingRequests, [&](auto &r) {
    return r.state != "waiting_for_owner" && now - r.created >= requestLifetime + 3600;
  });
}
#endif
#ifdef TG_TEST_WRITER
vector<pair<unsigned, bool>> storageFiles() {
  vector<pair<unsigned, bool>> files;
  if (liveRoster)
    for (auto &e : liveRoster->entries)
      files.emplace_back(e.file, e.fresh);
  return files;
}
// Saved history (production pilot): one SQLite file per chat in the worker's
// private folder, named by the chat's permanent storage number, so it never
// moves when other chats are added or removed. Files of chats no longer in
// the list are deleted here; a chat removed or hidden while running deletes
// its own file (Feed::revokeSlot). Not encrypted: the folder is 0700 and
// owned by the worker user, on a FileVault disk.
std::function<string(const Feed::Entry &)>
savedHistory(const string &state, const roster::Roster &list) {
  auto folder = state + "/history";
  struct stat st{};
  if ((mkdir(folder.c_str(), 0700) && errno != EEXIST) ||
      lstat(folder.c_str(), &st) || !S_ISDIR(st.st_mode) ||
      st.st_uid != geteuid() || chmod(folder.c_str(), 0700))
    throw runtime_error("saved history folder unavailable");
  // SQLite opens with NOFOLLOW: no symbolic link anywhere in the path.
  folder = filesystem::canonical(folder).string();
  map<string, unsigned> numbers;
  set<string> keep;
  for (auto &e : list.entries) {
    numbers[e.alias] = e.file;
    keep.insert(to_string(e.file) + ".sqlite");
  }
  error_code ec;
  for (auto &item : filesystem::directory_iterator(folder, ec)) {
    auto name = item.path().filename().string();
    auto base = name;
    for (string suffix : {"-wal", "-shm", "-journal"})
      if (base.ends_with(suffix))
        base.resize(base.size() - suffix.size());
    if (!keep.contains(base))
      filesystem::remove(item.path(), ec);
  }
  return [folder, numbers](const Feed::Entry &e) {
    auto it = numbers.find(e.alias);
    return it == numbers.end()
               ? string()
               : folder + "/" + to_string(it->second) + ".sqlite";
  };
}
#endif
#ifdef TG_READ_ONLY
unique_ptr<ReaderAccess> readerAccess;
#endif
Id replayTime = 0;
Id continuousMs() {
  return replayTime ? replayTime
                    : platform::continuousNanos() / 1000000 + 1;
}
Id ownerTime() {
  return platform::continuousNanos() / 1000000000 + 1;
}
#ifdef TG_TEST_WRITER
unique_ptr<Pilot> pilot;
// Connect the ledger to the pilot (records agent sends) and to the feed
// (labels outgoing messages sent_by agent or you).
void attachLedger(const string &path) {
  ledger = make_unique<Ledger>(path);
  feed->knownMutable().agent = [](api::int53 chat, api::int53 message) {
    return ledger && ledger->contains(chat, message);
  };
  pilot->onAgentSent = [](const string &alias, api::int53 chat,
                          api::int53 message, const string &action,
                          const string &how, const string &text) {
    ledger->record(chat, message, alias, action, History::unixSeconds(), how,
                   text);
    telemetry::Event("sent")
        .str("chat", alias)
        .num("message_id", message)
        .str("action_id", action)
        .str("approved_by", how)
        .num("text_bytes", text.size())
        .str("text_fp", text.empty() ? "" : telemetry::fingerprint(text));
  };
}
Id replayLag = 0;
AccountDelivery::Time pilotClock() {
  return {History::unixSeconds() - replayLag, ownerTime(), continuousMs()};
}
void sweepPilotUploads() {
  auto now = ownerTime();
  if (feed->scopes().empty() || !feed->fresh(continuousMs())) {
    sweepUploads(UINT64_MAX);
    return;
  }
  sweepUploads(now);
  for (size_t i = 0; i < feed->scopes().size(); ++i)
    if (!feed->visible(feed->scopes()[i]))
      sweepUploads(now, pilot->at(i).identity());
}
string actionResultInner(string_view name, Json args);
// Proposals and cancels always; status checks only when an action's state
// changes. The text itself is never logged: its length and a fingerprint.
string actionResult(string_view name, Json args) {
  auto response = actionResultInner(name, args);
  if (!telemetry::enabled() || name == "stage_file")
    return response;
  auto field = [&](const char *key) -> string {
    auto v = args[key];
    if (v.is_string())
      return string(v.get_string().value().substr(0, 64));
    if (v.is_int64())
      return to_string(v.get_int64().value());
    return "";
  };
  string state;
  if (auto k = response.find("\"state\":\""); k != string::npos)
    state = response.substr(k + 9, min<size_t>(40, response.find('"', k + 9) - k - 9));
  string key = field("chat") + "/" + field("action_id");
  if (name == "get_action") {
    static std::mutex m;
    static std::map<string, string> seen;
    std::lock_guard g(m);
    if (seen.size() > 4096)
      seen.clear();
    if (std::exchange(seen[key], state) == state)
      return response;
  }
  telemetry::Event e("action");
  e.str("call", name).str("chat", field("chat")).str("action_id", field("action_id"))
      .str("state", state);
  if (name == "propose_action") {
    auto text = args["text"].is_string() ? args["text"].get_string().value()
                                         : string_view();
    e.str("operation", field("operation"))
        .str("media", field("media"))
        .flag("file", !field("file").empty())
        .flag("sticker", !field("sticker").empty())
        .flag("scheduled", !field("schedule_at").empty())
        .flag("formatted", !field("format").empty())
        .str("target", field("target"))
        .num("text_bytes", text.size())
        .str("text_fp", text.empty() ? "" : telemetry::fingerprint(text));
    if (auto r = response.find("\"reason\":\""); r != string::npos)
      e.str("reason", response.substr(r + 10, min<size_t>(200, response.find('"', r + 10) - r - 10)));
  }
  return response;
}
string actionResultInner(string_view name, Json args) {
  constexpr auto unavailable =
      R"({"isError":true,"content":[{"type":"text","text":"Unavailable"}]})";
  if (Shutdown::stopping())
    return unavailable;
  auto *chat = pilot ? pilot->find(str(args, "chat")) : nullptr;
  if (!chat)
    return unavailable;
  thread_local auto staged = registerUpload();
  if (name == "stage_file") {
    auto scope = chat->uploadScope();
    if (!scope)
      return unavailable;
    return stageBytes(*staged, *scope, ownerTime(), args);
  }
  auto parseId = [](string_view raw) {
    Id id = 0;
    auto result = from_chars(raw.data(), raw.data() + raw.size(), id);
    require(result.ec == errc{} && result.ptr == raw.end() && id &&
            id <= INT64_MAX && raw.front() != '0');
    return id;
  };
  PilotChat::Draft d;
  if (name == "propose_action") {
    fields(args, {"chat", "action_id", "operation", "text", "format", "target",
                  "file", "media", "sticker", "schedule_at", "from_chat"});
    auto op = str(args, "operation");
    d.op = op == "send"     ? Op::send
           : op == "reply"  ? Op::reply
           : op == "react"  ? Op::react
           : op == "edit"   ? Op::edit
           : op == "delete" ? Op::remove
           : op == "forward" ? Op::forward
                             : Op::none;
    require(d.op != Op::none);
    if (d.op != Op::send)
      d.target = parseId(str(args, "target"));
    else
      require(args["target"].error());
    bool message = d.op == Op::send || d.op == Op::reply;
    if (!args["text"].error())
      d.text = str(args, "text");
    if (!args["file"].error()) {
      d.token = str(args, "file");
      require(!d.token.empty() && message);
    }
    if (!args["media"].error()) {
      auto media = str(args, "media");
      require(!d.token.empty());
      if (media == "photo")
        d.photo = true;
      else if (media == "video")
        d.media = Media::video;
      else if (media == "voice")
        d.media = Media::voice;
      else if (media == "audio")
        d.media = Media::audio;
      else if (media == "animation")
        d.media = Media::animation;
      else
        require(media == "document");
    }
    if (!args["sticker"].error()) {
      // Only a sticker this worker looked up for an agent.
      require(message && d.token.empty() && d.text.empty());
      auto found = stickerCatalog.find(string(str(args, "sticker")));
      if (!found)
        return content("{\"state\":\"refused\",\"reason\":\"Unknown "
                       "sticker. Look it up with search_stickers, "
                       "get_stickers or list_sticker_sets first.\"}");
      d.sticker = found->remote;
      d.stickerEmoji = found->emoji;
    }
    if (!args["schedule_at"].error()) {
      require(message);
      auto when = str(args, "schedule_at");
      Id at = 0;
      if (!when.empty() && when.find_first_not_of("0123456789") ==
                               string_view::npos) {
        auto r = from_chars(when.data(), when.data() + when.size(), at);
        require(r.ec == errc{} && r.ptr == when.end());
      } else {
        std::tm t{};
        string text(when);  // strptime returns a pointer into this string
        auto *end = strptime(text.c_str(), "%Y-%m-%dT%H:%M:%S", &t);
        require(end && (*end == 0 || string_view(end) == "Z"));
        at = Id(timegm(&t));
      }
      auto now = History::unixSeconds();
      if (at < now + 60 || at > now + 365 * 86400)
        return content("{\"state\":\"refused\",\"reason\":\"schedule_at "
                       "must be between one minute and one year from now "
                       "(UTC).\"}");
      d.scheduleAt = at;
    }
    if (!args["from_chat"].error()) {
      require(d.op == Op::forward);
      auto from = string(str(args, "from_chat"));
      bool found = false;
      for (auto &e : feed->scopes())
        if (e.alias == from && feed->visible(e)) {
          d.source = e.rules.scope;
          found = true;
        }
      if (!found)
        return unavailable;
    } else
      require(d.op != Op::forward);
    switch (d.op) {
    case Op::react:
      require(validReaction(d.text) && args["format"].error());
      break;
    case Op::remove:
    case Op::forward:
      require(d.text.empty() && args["format"].error());
      break;
    case Op::edit:
      require(!d.text.empty());
      break;
    default:
      require(!d.text.empty() || !d.token.empty() || !d.sticker.empty());
    }
    if (!args["format"].error()) {
      d.format = str(args, "format");
      require(!d.format.empty() && validFormat(d.text, d.format));
    }
    // The owner's switch for each kind of action (production): off
    // refuses, ask keeps the proposal waiting for the owner even in an
    // autonomous chat, allowed follows the chat's sending mode.
    if (liveRoster) {
      auto gate = [&](const char *key, const char *what) -> optional<string> {
        auto level = liveRoster->level(size_t(roster::permissionIndex(key)));
        if (level == roster::off)
          return content(string("{\"state\":\"refused\",\"reason\":"
                                "\"Agents may not ") +
                         what +
                         " in this account. Only the owner can allow it in "
                         "the control panel (What agents can change).\"}");
        if (level == roster::ask)
          d.needsOwner = true;
        return nullopt;
      };
      optional<string> refused;
      if (d.op == Op::edit)
        refused = gate("edit", "edit messages");
      else if (d.op == Op::remove)
        refused = gate("delete", "delete messages");
      else if (d.op == Op::forward)
        refused = gate("forward", "forward messages");
      if (!refused && d.scheduleAt)
        refused = gate("schedule", "schedule messages");
      if (refused)
        return *refused;
    }
  } else
    fields(args, {"chat", "action_id"});
  auto raw = str(args, "action_id");
  auto id = parseId(raw);
  // MCP threads share the delivery lock. One pilot action at a time keeps
  // autonomous approval (outbox, delivery check, hourly count) from racing
  // between agent connections; the account loop holds the lock exclusively.
  static mutex actions;
  Status status;
  {
    lock_guard one(actions);
    status = chat->action(name, id, d, *staged);
  }
  if (status.state == State::unavailable)
    return unavailable;
  constexpr string_view names[] = {"unavailable",  "conflict",  "instruction",
                                   "confirmation", "cancelled", "expired",
                                   "dispatching",  "unknown",   "sent",
                                   "failed",       "pending",   "checking"};
  string out = string("{\"simulated\":") +
               (chat->simulated() ? "true" : "false") +
               ",\"action_id\":" + quoteText(raw) +
               ",\"state\":" + quoteText(names[size_t(status.state)]);
  if (status.state == State::sent)
    out += ",\"receipt\":" + quoteText(to_string(status.receipt));
  return content(out + "}");
}
#endif
#ifdef TG_TEST_WRITER
// Sticker lookups for proposals: installed sets, recent, one set, search,
// and a still preview. Only stickers returned here can be proposed.
string stickerResult(string_view name, Json args) {
  WithoutRequestLock unlocked;
  {
    shared_lock guard(delivery);
    if (Shutdown::stopping() || !feed || !feed->fresh(continuousMs()))
      return R"({"isError":true,"content":[{"type":"text","text":"Unavailable"}]})";
  }
  unique_ptr<Broker::Job> job;
  using K = jobs::Stickers::Kind;
  if (name == "list_sticker_sets") {
    if (!args.is_null())
      fields(args, {});
    job = make_unique<jobs::Stickers>(K::sets, stickerCatalog);
  } else if (name == "get_stickers") {
    fields(args, {"set_id", "recent"});
    if (!args["set_id"].error()) {
      auto text = str(args, "set_id");
      int64_t set = 0;
      auto r = from_chars(text.data(), text.data() + text.size(), set);
      require(r.ec == errc{} && r.ptr == text.end() && set);
      job = make_unique<jobs::Stickers>(K::set, stickerCatalog, set);
    } else
      job = make_unique<jobs::Stickers>(K::recent, stickerCatalog);
  } else if (name == "search_stickers") {
    fields(args, {"emoji", "query", "limit"});
    string emoji, query;
    if (!args["emoji"].error())
      emoji = string(str(args, "emoji"));
    if (!args["query"].error())
      query = string(str(args, "query"));
    require((!emoji.empty() || !query.empty()) && emoji.size() <= 64 &&
            query.size() <= 64 && emoji.find('\0') == string::npos &&
            query.find('\0') == string::npos);
    int limit = 20;
    if (!args["limit"].error()) {
      auto n = args["limit"].get_uint64().value();
      require(n >= 1 && n <= 50);
      limit = int(n);
    }
    job = make_unique<jobs::Stickers>(K::search, stickerCatalog, 0, emoji,
                                      query, limit);
  } else {
    require(name == "view_sticker");
    fields(args, {"sticker"});
    auto found = stickerCatalog.find(string(str(args, "sticker")));
    if (!found)
      return content("{\"error\":\"Unknown sticker. Look it up first.\"}");
    job = make_unique<jobs::StickerImage>(*found);
  }
  auto out = broker.run(std::move(job), chrono::seconds(20));
  if (!out)
    return R"({"isError":true,"content":[{"type":"text","text":"Unavailable"}]})";
  if (name == "view_sticker") {
    auto key = out->find("\"data\":\"");
    if (key == string::npos)
      return content(*out);
    auto m = out->find("\"mime\":\"");
    auto mime = out->substr(m + 8, out->find('"', m + 8) - m - 8);
    auto start = key + 8;
    return R"({"content":[{"type":"image","data":")" +
           out->substr(start, out->find('"', start) - start) +
           R"(","mimeType":")" + mime + R"("}]})";
  }
  return content(*out);
}
// Caller holds the delivery lock. Validates the whole new list, stops and
// hides removed chats, saves the list and schedules a worker restart.
// Returns an error reason or nullptr.
const char *changeRoster(const string &command) {
  if (!liveRoster)
    return "the chat list is fixed in this mode";
  if (restartRequested)
    return "a previous change is still being applied";
  auto next = *liveRoster;
  if (auto why = roster::apply(next, command))
    return why;
  for (size_t i = 0; i < feed->scopes().size(); ++i) {
    auto &alias = feed->scopes()[i].alias;
    if (std::none_of(next.entries.begin(), next.entries.end(),
                     [&](auto &e) { return e.alias == alias; })) {
      // A chat the owner hid stays hidden from agents after it leaves the
      // list: remember it so an agent cannot simply add it back.
      if (feed->scopes()[i].rules.visibility == Mode::hidden)
        for (auto &e : liveRoster->entries)
          if (e.alias == alias)
            next.rememberHidden(e.peer, e.topic);
      pilot->at(i).stop();
      require(pilot->at(i).hide());
    }
  }
  roster::save(stateDir, next);
  liveRoster = std::move(next);
  // Switches apply in place; list changes restart the account worker.
  if (command.starts_with("roster auto ")) {
    for (size_t i = 0; i < liveRoster->entries.size(); ++i)
      if (i < feed->scopes().size())
        pilot->autonomous(i, liveRoster->entries[i].autonomous);
  } else if (!command.starts_with("roster admin ") &&
             !command.starts_with("roster perm ") &&
             !command.starts_with("roster ceiling "))
    restartRequested = true;
  return nullptr;
}
// Agent-admin tools. Everything except admin_status requires the owner's
// switch. Agents can never change the switch, the owner key or send modes:
// new chats start read-only and only the owner can grant sending.
string sentResult(Json args) {
  string alias;
  int limit = 50;
  if (!args.is_null()) {
    fields(args, {"chat", "limit"});
    if (!args["chat"].error())
      alias = string(str(args, "chat"));
    if (!args["limit"].error()) {
      auto n = args["limit"].get_uint64().value();
      require(n >= 1 && n <= 200);
      limit = int(n);
    }
  }
  shared_lock guard(delivery);
  require(bool(feed) && !Shutdown::stopping());
  if (!ledger)
    return content("{\"sent\":[]}");
  return content("{\"sent\":" + ledger->list(alias, limit) + "}");
}
string requestJson(const SettingRequest &r, bool owner = false);
// Owner snapshot: raw permission levels, ceiling and waiting requests.
string ownerPermissions() {
  expireRequests();
  string out = ",\"permissions\":{";
  for (size_t i = 0; i < roster::permissionCount; ++i)
    out += (i ? "," : "") + quoteText(roster::permissionKeys[i]) + ":" +
           to_string(liveRoster->permissions[i]);
  out += "},\"ceiling\":" + to_string(liveRoster->ceiling) + ",\"requests\":[";
  bool first = true;
  for (auto &r : settingRequests)
    if (r.state == "waiting_for_owner") {
      out += (first ? "" : ",") + requestJson(r, true);
      first = false;
    }
  return out + "]";
}
// What the owner approves: every field the app shows and the worker acts
// on. The app signs "request approve ID DIGEST", so an approval cannot apply
// to a different request that took the same number (IDs restart at 1).
string requestDigest(const SettingRequest &r) {
  string members;
  for (auto m : r.members)
    members += to_string(m) + ",";
  return sha256("tgk-request-v1\n" + to_string(r.id) + "\n" + r.setting +
                "\n" + r.alias + "\n" + r.value + "\n" + r.command + "\n" +
                r.mode + "\n" + to_string(r.perHour) + "\n" + r.title + "\n" +
                r.join + "\n" + members);
}
// Group creation: every user ID the approval signs, with the name the
// account knows, so the owner sees who would be added. Owner only: names of
// users from chats agents cannot read are not theirs to see.
string membersJson(const SettingRequest &r, bool owner) {
  if (!owner || r.members.empty())
    return "";
  string out = ",\"members\":[";
  auto *names = feed ? feed->known() : nullptr;
  for (size_t i = 0; i < r.members.size(); ++i) {
    string name;
    if (names) {
      std::lock_guard g(names->lock);
      if (auto it = names->users.find(api::int53(r.members[i]));
          it != names->users.end())
        name = it->second;
    }
    out += (i ? "," : "") + string("{\"id\":") +
           quoteText(to_string(r.members[i])) +
           (name.empty() ? "" : ",\"name\":" + quoteText(name)) + "}";
  }
  return out + "]";
}
string requestJson(const SettingRequest &r, bool owner) {
  return "{\"request_id\":" + quoteText(to_string(r.id)) +
         ",\"digest\":" + quoteText(requestDigest(r)) +
         (r.title.empty() ? string() : ",\"title\":" + quoteText(r.title)) +
         (r.result.empty() ? string() : ",\"result\":" + r.result) +
         ",\"setting\":" + quoteText(r.setting) +
         ",\"chat\":" + quoteText(r.alias) + ",\"value\":" + quoteText(r.value) +
         ",\"reason\":" + quoteText(r.reason) +
         ",\"state\":" + quoteText(r.state) +
         ",\"created\":" + to_string(r.created) +
         (r.mode.empty() ? string()
                         : ",\"mode\":" + quoteText(r.mode) +
                               ",\"per_hour\":" + to_string(r.perHour)) +
         ",\"applied_by_worker\":" + (r.command.empty() ? "false" : "true") +
         membersJson(r, owner) + "}";
}
// Runs an approved join or group creation on Telegram (no lock held) and
// returns the result JSON.
string runTelegramRequest(const SettingRequest &r) {
  unique_ptr<Broker::Job> job;
  if (r.setting == "join_chat")
    job = make_unique<jobs::JoinChat>(r.join);
  else
    job = make_unique<jobs::CreateGroup>(r.value, r.members);
  auto out = broker.run(std::move(job), chrono::seconds(30));
  return out ? *out
             : string("{\"reason\":\"Telegram did not answer in time\"}");
}
string permissionsJson() {
  string out = "{";
  for (size_t i = 0; i < roster::permissionCount; ++i) {
    static constexpr const char *names[] = {"off", "ask", "allowed"};
    out += (i ? "," : "") + quoteText(roster::permissionKeys[i]) + ":" +
           quoteText(liveRoster ? names[liveRoster->level(i)] : "off");
  }
  return out + "}";
}
// Agent-admin tools. Each change is checked against the owner's permission
// for it: Off refuses, Ask me queues a request for the owner's approval in
// the app, Allowed applies it. Agents can never change the permissions,
// the owner key, stop or revoke.
string adminResult(string_view name, Json args) {
  WithoutRequestLock unlocked;
  auto reply = [](bool ok, string_view detail) {
    return content(string("{\"accepted\":") + (ok ? "true" : "false") + "," +
                   string(detail) + "}");
  };
  constexpr size_t chatsKey = 0, historyKey = 1, sendingKey = 2,
                   autonomousKey = 3;
  {
    shared_lock guard(delivery);
    require(bool(feed) && !Shutdown::stopping());
    if (name == "admin_status") {
      bool any = false;
      for (size_t i = 0; liveRoster && i < roster::permissionCount; ++i)
        any = any || liveRoster->level(i) != roster::off;
      return content(
          string("{\"enabled\":") + (any ? "true" : "false") +
          ",\"permissions\":" + permissionsJson() +
          ",\"agent_admin\":" +
          (liveRoster && liveRoster->agentAdmin ? "true" : "false") +
          ",\"autonomous_ceiling\":" +
          to_string(liveRoster ? liveRoster->ceiling : 0) +
          ",\"editable\":" + (liveRoster ? "true" : "false") +
          ",\"restarting\":" + (restartRequested ? "true" : "false") + "}");
    }
  }
  if (name == "admin_get_request") {
    fields(args, {"request_id"});
    auto id = string(str(args, "request_id"));
    unique_lock guard(delivery);
    expireRequests();
    for (auto &r : settingRequests)
      if (to_string(r.id) == id)
        return content(requestJson(r));
    return reply(false, "\"reason\":\"unknown or expired request\"");
  }
  if (name == "admin_list_telegram_chats") {
    if (!args.is_null())
      fields(args, {});
    {
      shared_lock guard(delivery);
      if (!liveRoster || liveRoster->level(chatsKey) == roster::off)
        return reply(false, "\"reason\":\"Changing which chats agents read is "
                            "turned off. Only the owner can allow it in the "
                            "control panel.\"");
    }
    require(bool(chatDirectory));
    auto found = chatDirectory->query(chrono::seconds(15));
    if (!found)
      return reply(false, "\"reason\":\"Telegram did not answer in time. Try "
                          "again.\"");
    shared_lock guard(delivery);
    string rows;
    for (auto &item : *found) {
      string alias;
      if (liveRoster)
        for (auto &e : liveRoster->entries)
          if (e.peer == item.id && e.topic == 0)
            alias = e.alias;
      if (!rows.empty())
        rows += ',';
      rows += "{\"chat_id\":" + quoteText(to_string(item.id)) +
              ",\"title\":" + quoteText(item.title) +
              ",\"type\":" + quoteText(item.type) +
              (alias.empty() ? "" : ",\"alias\":" + quoteText(alias)) + "}";
    }
    return content("{\"chats\":[" + rows + "]}");
  }
  // Join a channel or create a group: Telegram actions under the owner's
  // "join" and "groups" permissions. Allowed runs now; ask waits for the
  // owner, then the worker runs it and the result is in admin_get_request.
  if (name == "admin_join_chat" || name == "admin_create_group") {
    SettingRequest r{0, {}, {}, {}, {}, {}, Id(History::unixSeconds())};
    size_t permission;
    if (name == "admin_join_chat") {
      fields(args, {"chat", "reason"});
      auto target = jobs::JoinChat::normalize(str(args, "chat"));
      if (!target)
        return reply(false, "\"reason\":\"Give a public @username, a "
                            "t.me/NAME link or a t.me/+ invite link.\"");
      r.setting = "join_chat";
      r.join = *target;
      r.value = *target;
      permission = size_t(roster::permissionIndex("join"));
    } else {
      fields(args, {"title", "user_ids", "reason"});
      r.value = string(str(args, "title"));
      require(!r.value.empty() && r.value.size() <= 128 &&
              r.value.find('\0') == string::npos &&
              r.value.find('\n') == string::npos);
      if (!args["user_ids"].error())
        for (auto u : simdjson::dom::array(args["user_ids"].get_array().value())) {
          auto text = u.get_string().value();
          api::int53 id = 0;
          auto parsed = from_chars(text.data(), text.data() + text.size(), id);
          require(parsed.ec == errc{} && parsed.ptr == text.end() && id > 0 &&
                  r.members.size() < 50 &&
                  std::find(r.members.begin(), r.members.end(), id) ==
                      r.members.end());
          r.members.push_back(id);
        }
      r.setting = "create_group";
      if (!r.members.empty())
        r.title = to_string(r.members.size()) + " member(s)";
      permission = size_t(roster::permissionIndex("groups"));
    }
    if (!args["reason"].error()) {
      r.reason = string(str(args, "reason"));
      require(r.reason.size() <= 500 && r.reason.find('\0') == string::npos);
    }
    roster::Level level;
    {
      unique_lock guard(delivery);
      require(bool(feed) && !Shutdown::stopping());
      level = liveRoster ? liveRoster->level(permission) : roster::off;
      if (level == roster::ask) {
        expireRequests();
        if (std::count_if(settingRequests.begin(), settingRequests.end(),
                          [](auto &q) {
                            return q.state == "waiting_for_owner";
                          }) >= 50)
          return reply(false, "\"reason\":\"too many requests are waiting\"");
        r.id = nextRequestId++;
        settingRequests.push_back(r);
        return reply(true, "\"state\":\"waiting_for_owner\",\"request_id\":" +
                               quoteText(to_string(r.id)) +
                               ",\"note\":\"The owner must approve this in "
                               "the control panel. Check with "
                               "admin_get_request.\"");
      }
    }
    if (level == roster::off)
      return reply(false, string("\"reason\":\"Agents may not ") +
                              (r.setting == "join_chat" ? "join chats"
                                                        : "create groups") +
                              " in this account. Only the owner can allow it "
                              "in the control panel.\"");
    auto out = runTelegramRequest(r);
    cout << "Agent " << (r.setting == "join_chat" ? "joined " : "created ")
         << r.value << endl;
    return content(out);
  }
  string command, setting, alias, value, reason, title;
  size_t key = chatsKey;
  auto readReason = [&] {
    if (!args["reason"].error()) {
      reason = string(str(args, "reason"));
      require(reason.size() <= 500 && reason.find('\0') == string::npos);
    }
  };
  if (name == "admin_add_chat") {
    fields(args, {"alias", "chat_id", "topic", "days", "reason"});
    alias = string(str(args, "alias"));
    auto chat = string(str(args, "chat_id"));
    int64_t peer = 0;
    auto r = from_chars(chat.data(), chat.data() + chat.size(), peer);
    require(r.ec == errc{} && r.ptr == chat.data() + chat.size());
    int64_t topic =
        args["topic"].error() ? 0 : args["topic"].get_int64().value();
    int64_t days = args["days"].get_int64().value();
    require(roster::validAlias(alias));
    {
      shared_lock guard(delivery);
      if (liveRoster && peer == liveRoster->account)
        return reply(false, "\"reason\":\"Only the owner can let agents "
                            "read Saved Messages.\"");
    }
    command = "roster add " + alias + " " + to_string(peer) + " " +
              to_string(topic) + " " + to_string(days);
    setting = "add_chat";
    // The real title, so the owner sees which chat, not just an ID.
    {
      shared_lock guard(delivery);
      if (feed) {
        auto *names = feed->known();
        std::lock_guard g(names->lock);
        if (auto it = names->chats.find(peer); it != names->chats.end())
          title = it->second;
      }
    }
    value = chat + (topic ? " topic " + to_string(topic) : "") + ", " +
            (days ? to_string(days) + " days" : "all history");
  } else if (name == "admin_remove_chat") {
    fields(args, {"alias", "reason"});
    alias = string(str(args, "alias"));
    require(roster::validAlias(alias));
    command = "roster remove " + alias;
    setting = "remove_chat";
  } else if (name == "admin_set_days") {
    fields(args, {"alias", "days", "reason"});
    alias = string(str(args, "alias"));
    require(roster::validAlias(alias));
    auto days = args["days"].get_int64().value();
    command = "roster days " + alias + " " + to_string(days);
    setting = "history_days";
    value = days ? to_string(days) + " days" : "all history";
    key = historyKey;
  } else if (name == "admin_set_sending") {
    fields(args, {"alias", "mode", "per_hour", "reason"});
    alias = string(str(args, "alias"));
    require(roster::validAlias(alias));
    auto mode = string(str(args, "mode"));
    require(mode == "off" || mode == "approval" || mode == "autonomous");
    unsigned perHour = 0;
    if (mode == "autonomous") {
      auto n = args["per_hour"].get_uint64().value();
      require(n >= 1 && n <= 60);
      perHour = unsigned(n);
      command = "roster auto " + alias + " " + to_string(perHour);
      key = autonomousKey;
      value = "autonomous, up to " + to_string(perHour) + "/hour";
    } else {
      key = sendingKey;
      value = mode == "off" ? "read only" : "send after approval";
    }
    setting = "sending";
    readReason();
    unique_lock guard(delivery);
    require(bool(feed) && !Shutdown::stopping());
    if (!liveRoster)
      return reply(false, "\"reason\":\"Agent changes are turned off: settings are fixed in this mode.\"");
    size_t slot = feed->scopes().size();
    for (size_t i = 0; i < feed->scopes().size(); ++i)
      if (feed->scopes()[i].alias == alias)
        slot = i;
    if (slot == feed->scopes().size())
      return reply(false, "\"reason\":\"unknown chat\"");
    auto level = liveRoster->level(key);
    // Allowed autonomous needs the chat already in "send after approval"
    // and a limit within the owner's ceiling; otherwise it asks.
    if (key == autonomousKey && level == roster::allowed &&
        (pilot->modeOf(slot) != "directed" || perHour > liveRoster->ceiling))
      level = roster::ask;
    if (level == roster::off)
      return reply(false, "\"reason\":\"Agents may not change sending for "
                          "this account. Only the owner can allow it in the "
                          "control panel.\"");
    if (level == roster::allowed) {
      const char *why;
      try {
        why = changeRoster(command);
      } catch (...) {
        _exit(1);
      }
      if (why)
        return reply(false, "\"reason\":" + quoteText(why));
      cout << "Agent changed a setting: " << command << endl;
      return reply(true, "\"state\":\"applied\"");
    }
    expireRequests();
    if (std::count_if(settingRequests.begin(), settingRequests.end(),
                      [](auto &r) { return r.state == "waiting_for_owner"; }) >=
        50)
      return reply(false, "\"reason\":\"too many requests are waiting\"");
    // Sending modes are owner policy changes the app applies itself.
    SettingRequest r{nextRequestId++, setting, alias, value, reason,
                     key == autonomousKey && pilot->modeOf(slot) == "directed"
                         ? command
                         : string(),
                     Id(History::unixSeconds())};
    r.mode = mode;
    r.perHour = perHour;
    settingRequests.push_back(r);
    return reply(true, "\"state\":\"waiting_for_owner\",\"request_id\":" +
                           quoteText(to_string(r.id)) +
                           ",\"note\":\"The owner must approve this in the "
                           "control panel. Check with admin_get_request.\"");
  } else
    require(false);
  readReason();
  unique_lock guard(delivery);
  require(bool(feed) && !Shutdown::stopping());
  if (!liveRoster)
    return reply(false, "\"reason\":\"Agent changes are turned off: the chat list is fixed in this mode.\"");
  auto level = liveRoster->level(key);
  // A chat the owner hid (then removed) comes back only with the owner's
  // approval, whatever the chats permission says.
  if (setting == "add_chat" && level == roster::allowed) {
    istringstream in(command.substr(11));
    string a;
    int64_t peer = 0, topic = 0;
    in >> a >> peer >> topic;
    // Remembered, or still listed and hidden, for this chat or an
    // overlapping topic (the whole chat covers every topic).
    bool hidden = liveRoster->overlapsHidden(peer, topic);
    for (size_t i = 0; !hidden && i < feed->scopes().size(); ++i)
      if (feed->scopes()[i].rules.visibility == Mode::hidden)
        for (auto &e : liveRoster->entries)
          if (e.alias == feed->scopes()[i].alias &&
              roster::Roster::overlaps(peer, topic, e.peer, e.topic))
            hidden = true;
    if (hidden)
      level = roster::ask;
  }
  if (level == roster::off)
    return reply(false, string("\"reason\":\"") +
                            (key == historyKey
                                 ? "Changing history windows"
                                 : "Changing which chats agents read") +
                            " is turned off. Only the owner can allow it in "
                            "the control panel.\"");
  {
    // Validate now so an impossible request never reaches the owner.
    auto trial = *liveRoster;
    if (auto why = roster::apply(trial, command))
      return reply(false, "\"reason\":" + quoteText(why));
  }
  if (level == roster::ask) {
    expireRequests();
    if (std::count_if(settingRequests.begin(), settingRequests.end(),
                      [](auto &r) { return r.state == "waiting_for_owner"; }) >=
        50)
      return reply(false, "\"reason\":\"too many requests are waiting\"");
    SettingRequest r{nextRequestId++, setting, alias, value, reason, command,
                     Id(History::unixSeconds())};
    r.title = title;
    settingRequests.push_back(r);
    return reply(true, "\"state\":\"waiting_for_owner\",\"request_id\":" +
                           quoteText(to_string(r.id)) +
                           ",\"note\":\"The owner must approve this in the "
                           "control panel. Check with admin_get_request.\"");
  }
  const char *why;
  try {
    why = changeRoster(command);
  } catch (...) {
    _exit(1); // never continue with a partly applied list
  }
  if (why)
    return reply(false, "\"reason\":" + quoteText(why));
  cout << "Agent changed the chat list: " << command << endl;
  return reply(true, "\"state\":\"applied\",\"restarting\":true,\"note\":\"The "
                     "worker restarts to apply this. Reconnect in a few "
                     "seconds. New chats are read-only until the owner allows "
                     "sending.\"");
}
#endif
#ifdef TG_TEST_WRITER
// Read-only owner queries inside an authenticated owner session (the session
// is opened with a signed challenge). They wait on Telegram, so they run
// before the delivery lock is taken.
string ownerQuery(const string &line) {
  if (line == "directory") {
    if (!chatDirectory)
      return ",\"directory\":[]";
    auto found = chatDirectory->query(chrono::seconds(15));
    if (!found)
      return "";
    shared_lock guard(delivery);
    string rows;
    for (auto &item : *found) {
      string alias;
      if (liveRoster)
        for (auto &e : liveRoster->entries)
          if (e.peer == item.id && e.topic == 0)
            alias = e.alias;
      if (!rows.empty())
        rows += ',';
      rows += "{\"chat_id\":" + quoteText(to_string(item.id)) +
              ",\"title\":" + quoteText(item.title) +
              ",\"type\":" + quoteText(item.type) +
              (alias.empty() ? "" : ",\"alias\":" + quoteText(alias)) + "}";
    }
    return ",\"directory\":[" + rows + "]";
  }
  // sticker FINGERPRINT: the image of a waiting sticker proposal.
  if (line.starts_with("sticker ")) {
    string remote;
    {
      shared_lock guard(delivery);
      if (pilot)
        remote = pilot->stickerOf(line.substr(8));
    }
    auto entry = remote.empty() ? nullopt : stickerCatalog.findRemote(remote);
    if (!entry)
      return ",\"stickerImage\":{\"error\":\"no preview\"}";
    auto out = broker.run(make_unique<jobs::StickerImage>(*entry),
                          chrono::seconds(10));
    return ",\"stickerImage\":" +
           (out ? *out : string("{\"error\":\"Telegram did not answer\"}"));
  }
  // details N: chat info, members and photo for roster entry N (1-based).
  size_t index = 0;
  auto number = line.substr(8);
  auto r = from_chars(number.data(), number.data() + number.size(), index);
  if (r.ec != errc{} || r.ptr != number.data() + number.size() || !index)
    return "";
  optional<pair<Scope, api::int53>> target;
  {
    shared_lock guard(delivery);
    if (feed && index <= feed->scopes().size()) {
      auto &e = feed->scopes()[index - 1];
      target = pair{e.rules.scope, e.chat()};
    }
  }
  if (!target)
    return "";
  // The three queries run at once: the owner connection waits for this
  // answer, so the slowest one bounds it (it once waited for all three).
  auto run = [&](unique_ptr<Broker::Job> job) {
    return std::async(std::launch::async, [job = std::move(job)]() mutable {
      return broker.run(std::move(job), chrono::seconds(10));
    });
  };
  auto infoJob =
      run(make_unique<jobs::ChatInfo>(target->first, target->second));
  auto membersJob = run(make_unique<jobs::Members>(target->second, feed->known()));
  auto photoJob = run(make_unique<jobs::Photo>(target->second, 0));
  auto info = infoJob.get(), members = membersJob.get(),
       photo = photoJob.get();
  string out = ",\"details\":{\"id\":" + quoteText(to_string(index));
  if (info)
    out += ",\"info\":" + *info;
  if (members)
    out += ",\"members\":" + *members;
  if (photo) {
    auto key = photo->find("\"data\":\"");
    if (key != string::npos) {
      auto start = key + 8;
      out += ",\"photo\":" +
             quoteText(photo->substr(start, photo->find('"', start) - start));
    }
  }
  return out + "}";
}
#endif
string readerResponseInner(string line, owner::Verifier *verifier);
// Every owner command, timed, with its verb (first two words, never its
// arguments or signature) and outcome. The panel's read-only polling is
// logged only when slow or refused.
string readerResponse(string line, owner::Verifier *verifier) {
  auto start = chrono::steady_clock::now();
  auto colon = line.find(':');
  bool signed_ = colon != string::npos;
  string command = signed_ ? line.substr(colon + 1) : line;
  string verb;
  {
    istringstream in(command);
    string a, b;
    in >> a >> b;
    // A number, digest or key in second place is an argument, not a verb.
    bool argument = b.empty() || b.size() > 16 ||
                    all_of(b.begin(), b.end(), ::isdigit);
    verb = argument ? a : a + " " + b;
  }
  auto response = readerResponseInner(std::move(line), verifier);
  bool accepted = response.starts_with("{\"accepted\":true");
  auto ms = telemetry::since(start);
  ++telemetry::ownerCommands;
  if (signed_ || !accepted || ms > 1000) {
    string error;
    if (auto e = response.find(",\"error\":\""); e != string::npos)
      error = response.substr(e + 10,
                              min<size_t>(200, response.find('"', e + 10) - e - 10));
    telemetry::Event("owner_command")
        .str("verb", verb.substr(0, 40))
        .flag("signed", signed_)
        .flag("accepted", accepted)
        .str("error", error)
        .num("ms", ms);
  }
  return response;
}
string readerResponseInner(string line, owner::Verifier *verifier) {
#ifdef TG_TEST_WRITER
  string extra;
  if (line == "directory" || line.starts_with("details ") ||
      line.starts_with("sticker "))
    extra = ownerQuery(line);
#endif
  unique_lock guard(delivery);
  require(bool(feed) && !Shutdown::stopping());
#ifdef TG_TEST_WRITER
  require(bool(pilot));
#endif
  bool accepted = line == "list";
#ifdef TG_TEST_WRITER
  accepted |= !extra.empty();
#endif
#ifdef TG_TEST_WRITER
  // listenOwner gives each authenticated connection a dedicated thread.
  thread_local size_t selected = 0;
  string preview;
  if (line.starts_with("select ")) {
    for (size_t i = 0; i < feed->scopes().size(); ++i)
      if (line == "select " + to_string(i + 1)) {
        selected = i;
        accepted = true;
        break;
      }
  } else if (line.starts_with("preview ")) {
    preview = pilot->at(selected).preview(line);
    accepted = !preview.empty();
  } else
#endif
      if (!accepted) {
    auto colon = line.find(':');
    if (colon != string::npos &&
        verifier->verify(line.substr(colon + 1), line.substr(0, colon),
                         ownerTime()) &&
        feed) {
      auto command = line.substr(colon + 1);
#ifdef TG_TEST_WRITER
      try {
        if (command.starts_with("offline auto ") && !liveRoster &&
            pilot->at(selected).simulated()) {
          // Offline fixture only: production sets autonomy via the roster.
          unsigned n = 0;
          auto v = command.substr(13);
          auto r = from_chars(v.data(), v.data() + v.size(), n);
          accepted = r.ec == errc{} && r.ptr == v.data() + v.size() && n <= 60;
          if (accepted)
            pilot->autonomous(selected, n);
        } else if (command.starts_with("pilot set ") ||
                   command.starts_with("offline set ")) {
          // Bulk: "pilot set readonly|directed N POLICY [N POLICY ...]" with
          // each chat's policy ID as the owner saw it (signed commands allow
          // only letters, digits, spaces, - and _). All or nothing.
          istringstream in(command.substr(command.find(" set ") + 5));
          string word;
          Mode value = Mode::hidden;
          if (in >> word)
            value = word == "readonly"   ? Mode::read_only
                    : word == "directed" ? Mode::directed
                                         : Mode::hidden;
          vector<size_t> chosen;
          bool valid = value != Mode::hidden &&
                       command.starts_with(pilot->at(0).simulated() ? "offline "
                                                                    : "pilot ");
          for (string number, policy; valid && (in >> number);) {
            size_t index = 0;
            auto r = from_chars(number.data(), number.data() + number.size(),
                                index);
            valid = (in >> policy) && r.ec == errc{} &&
                    r.ptr == number.data() + number.size() && index >= 1 &&
                    index <= feed->scopes().size() &&
                    std::find(chosen.begin(), chosen.end(), index - 1) ==
                        chosen.end() &&
                    pilot->at(index - 1).canSetMode(value, policy);
            chosen.push_back(index - 1);
          }
          valid = valid && !chosen.empty() && chosen.size() <= 128;
          if (!valid)
            ownerError = "some chats changed or cannot be set; refresh and try again";
          else {
            string off;
            for (auto i : chosen) {
              require(pilot->at(i).setMode(value));
              if (value != Mode::directed && liveRoster &&
                  i < liveRoster->entries.size() &&
                  liveRoster->entries[i].autonomous)
                off += " " + liveRoster->entries[i].alias + " 0";
            }
            // Read only ends autonomy too (a leftover limit never applies).
            if (!off.empty())
              changeRoster("roster auto" + off);
            accepted = true;
          }
        } else if (command.starts_with("pilot ") || command.starts_with("offline ")) {
          auto previous = pilot->at(selected).uploadScope();
          accepted = pilot->decideOwner(selected, command);
          // Autonomy exists only in "send after approval" mode; a leftover
          // limit must not make the chat autonomous again later.
          if (accepted && command.find(" policy ") != string::npos &&
              !pilot->at(selected).directed() && liveRoster &&
              selected < liveRoster->entries.size() &&
              liveRoster->entries[selected].autonomous)
            changeRoster("roster auto " + liveRoster->entries[selected].alias +
                         " 0");
          if (accepted && command.ends_with(" stop"))
            sweepUploads(UINT64_MAX);
          else if (accepted && previous &&
                   (command.find(" policy ") != string::npos ||
                    command.find(" hide ") != string::npos))
            sweepUploads(ownerTime(), previous);
        } else if (command == "revoke all" ||
                   (command == "revoke 1" && feed->scopes().size() == 1)) {
          pilot->revokeAll();
          // Revoke all also takes back every agent permission, so agents
          // cannot add chats or change settings until the owner allows it
          // again. Chats it hid are remembered if later removed.
          if (liveRoster) {
            auto next = *liveRoster;
            next.agentAdmin = false;
            next.permissions.fill(0);
            roster::save(stateDir, next);
            liveRoster = std::move(next);
          }
          accepted = true;
        } else if (command.starts_with("roster ")) {
          auto why = changeRoster(command);
          accepted = !why;
          if (why)
            ownerError = why;
        } else if (command.starts_with("owner rotate ")) {
          // Signed by the current key; the new key proved possession.
          istringstream in(command.substr(13));
          string pub, sig, extra;
          if (rotationFile.empty() || !(in >> pub >> sig) || (in >> extra) ||
              !owner::verifyRotation(pub, sig))
            ownerError = "the new key could not be verified";
          else {
            saveRotation(rotationFile, pub, sig);
            accepted = true;
            // Restart so every connection verifies with the new key only.
            if (liveRoster)
              restartRequested = true;
          }
        } else if (command.starts_with("request approve ") ||
                   command.starts_with("request reject ")) {
          // The owner decides an agent's setting request shown in the app.
          // An approval names the request's digest: exactly what was shown.
          bool approve = command.starts_with("request approve ");
          auto rest = command.substr(approve ? 16 : 15);
          string id = rest, digest;
          if (auto space = rest.find(' '); space != string::npos) {
            id = rest.substr(0, space);
            digest = rest.substr(space + 1);
          }
          expireRequests();
          for (auto &r : settingRequests)
            if (to_string(r.id) == id && r.state == "waiting_for_owner") {
              if (approve && digest != requestDigest(r)) {
                ownerError = "this request changed; review it again";
                break;
              }
              accepted = !approve || r.command.empty() ||
                         !changeRoster(r.command);
              if (accepted)
                r.state = approve ? "approved" : "rejected";
              // Joining and group creation run on Telegram after approval,
              // outside the delivery lock; the agent reads the result.
              if (accepted && approve &&
                  (r.setting == "join_chat" || r.setting == "create_group")) {
                r.state = "running";
                thread([copy = r] {
                  auto out = runTelegramRequest(copy);
                  unique_lock again(delivery);
                  for (auto &q : settingRequests)
                    if (q.id == copy.id) {
                      q.result = out;
                      q.state = "done";
                    }
                }).detach();
              }
            }
        }
      } catch (...) {
        // An owner storage failure must not release the delivery barrier
        // back to agents with only a subset of the new policy installed.
        _exit(1);
      }
#else
      try {
        require(bool(readerAccess));
        if (command == "revoke all") {
          readerAccess->revokeAll();
          feed->revoke();
          accepted = true;
        } else {
          for (size_t i = 0; i < feed->scopes().size(); ++i) {
            if (command == "revoke " + to_string(i + 1) &&
                !readerAccess->hidden(i)) {
              readerAccess->revoke(i);
              require(feed->revokeSlot(i));
              accepted = true;
              break;
            }
          }
        }
      } catch (...) {
        // Never release the delivery barrier with uncertain permissions.
        _exit(1);
      }
#endif
    }
  }
#ifdef TG_TEST_WRITER
  if (feed->scopes().empty())
    sweepUploads(UINT64_MAX);
#endif
  string rows;
  if (feed)
    for (size_t i = 0; i < feed->scopes().size(); ++i) {
      auto &e = feed->scopes()[i];
#ifndef TG_TEST_WRITER
      if (e.rules.visibility == Mode::hidden)
        continue;
#endif
      if (!rows.empty())
        rows += ',';
      rows +=
          "{\"id\":" + quoteText(to_string(i + 1)) +
          ",\"alias\":" + quoteText(e.alias) +
          ",\"peer\":" + quoteText(to_string(e.chat())) +
          ",\"topic\":" + quoteText(to_string(e.rules.scope.topic)) +
          ",\"days\":" + to_string(e.retentionSeconds / 86400) +
          (feed->title(e).empty() ? string()
                                  : ",\"title\":" + quoteText(feed->title(e))) +
#ifdef TG_TEST_WRITER
          pilot->summary(i) +
#endif
#ifdef TG_READ_ONLY
          ",\"clientUID\":" + quoteText(to_string(e.rules.scope.principal)) +
#endif
          ",\"visible\":" +
          (feed->fresh(continuousMs()) && feed->visible(e) ? "true" : "false") +
          "}";
    }
  return string("{\"accepted\":") + (accepted ? "true" : "false") +
#ifdef TG_TEST_WRITER
         (liveRoster ? string(",\"editable\":true,\"agentAdmin\":") +
                           (liveRoster->agentAdmin ? "true" : "false") +
                           ownerPermissions() +
                           (restartRequested ? ",\"restarting\":true" : "")
                     : string()) +
         (ownerError.empty()
              ? string()
              : ",\"error\":" + quoteText(std::exchange(ownerError, {}))) +
         pilot->at(selected).snapshot() + extra +
         ",\"selected\":" + quoteText(to_string(selected + 1)) + preview +
#else
         ",\"stopped\":true,\"items\":[]" +
#endif
         ",\"policies\":[],\"reader\":[" + rows +
         "],\"nonce\":" + quoteText(verifier->challenge(ownerTime())) + "}";
}
// Cache only the encoded, cursor-free page in the scope's History. Keep
// policy, feed freshness and the JSON-RPC request ID outside this cache.
string withCoverage(string_view page, string_view coverage) {
  require(page.ends_with('}'));
  string data(page.substr(0, page.size() - 1));
  data += ",\"coverage\":\"" + string(coverage) + "\"}";
  return content(data);
}
string partialContent(string_view page) {
  return withCoverage(page, "partial");
}
// The whole history window is loaded; older messages are outside it.
string completeContent(string_view page) {
  return withCoverage(page, "complete");
}
#if defined(TG_READ_ONLY) || defined(TG_TEST_WRITER)
Id dayStart(string_view day) {
  std::tm t{};
  if (day.size() != 10 || !strptime(string(day).c_str(), "%Y-%m-%d", &t))
    return 0;
  return Id(timegm(&t));
}
// Terms split on spaces; "double quoted" phrases stay together.
vector<string> splitTerms(string_view query) {
  require(query.size() <= 256 && query.find('\0') == string::npos);
  vector<string> terms;
  for (size_t i = 0; i < query.size();) {
    while (i < query.size() && query[i] == ' ')
      ++i;
    if (i >= query.size())
      break;
    size_t end;
    if (query[i] == '"') {
      end = query.find('"', i + 1);
      if (end == string::npos)
        end = query.size();
      if (end > i + 1)
        terms.emplace_back(query.substr(i + 1, end - i - 1));
      i = end + 1;
    } else {
      end = query.find(' ', i);
      if (end == string::npos)
        end = query.size();
      terms.emplace_back(query.substr(i, end - i));
      i = end;
    }
  }
  require(terms.size() <= 12);
  return terms;
}
// Check on serve. TDLib forwards edits and deletions only for messages it
// holds, and after a restart it holds none of the saved history. Before an
// agent receives a saved message from an earlier run, Telegram is asked for
// it by ID: deleted ones are dropped, the rest refreshed (text, edits,
// protection). Messages Telegram supplied during this run need no check, so
// steady-state reads cost nothing. All chats are checked in one job, in
// parallel. `locked`: the caller holds the request (shared delivery) lock,
// released while Telegram answers.
struct Checked {
  bool ok = true;     // false: Telegram could not be asked
  size_t asked = 0;   // messages checked with Telegram
  size_t dropped = 0; // of those, gone on Telegram
};
Checked checkServed(const map<string, vector<api::int53>> &served, bool locked) {
  vector<tuple<string, api::int53, vector<api::int53>>> need;
  Checked r;
  {
    optional<shared_lock<shared_mutex>> guard;
    if (!locked)
      guard.emplace(delivery);
    if (!feed)
      return {false};
    for (auto &[alias, ids] : served)
      for (auto &e : feed->scopes())
        if (e.alias == alias && e.view) {
          vector<api::int53> list;
          for (auto id : ids)
            if (id > 0 && e.view->needsCheck(Id(id)))
              list.push_back(id);
          r.asked += list.size();
          if (!list.empty())
            need.emplace_back(alias, e.chat(), std::move(list));
        }
  }
  if (need.empty())
    return r;
  auto start = chrono::steady_clock::now();
  optional<string> out;
  {
    optional<WithoutRequestLock> unlocked;
    if (locked)
      unlocked.emplace();
    out = broker.run(
        make_unique<jobs::CheckMessages>(
            need,
            [](const jobs::CheckMessages::Batch &b, const api::messages &got)
                -> optional<size_t> {
              auto applied = feed ? feed->applyCheck(b.alias, b.ids, got)
                                  : nullopt;
              if (!applied)
                return nullopt;
              return applied->second;
            }),
        chrono::seconds(20));
  }
  if (out)
    if (auto k = out->find("\"dropped\":"); k != string::npos)
      r.dropped = size_t(strtoull(out->c_str() + k + 10, nullptr, 10));
  r.ok = out.has_value();
  telemetry::Event("check")
      .num("chats", need.size())
      .num("asked", r.asked)
      .num("dropped", r.dropped)
      .flag("ok", r.ok)
      .num("ms", telemetry::since(start));
  return r;
}
// Message IDs in a tool reply, by chat: structuredContent[list][*].id, with
// the chat from each item's "chat" or else `alias`. Results found by deep
// search come straight from Telegram and need no check. Nothing parsed:
// nullopt (the caller refuses rather than serve unchecked).
optional<map<string, vector<api::int53>>>
servedIds(const string &reply, const char *list, const string &alias) {
  map<string, vector<api::int53>> out;
  thread_local simdjson::dom::parser parser;
  auto doc = parser.parse(reply);
  if (doc.error())
    return nullopt;
  auto items = doc["structuredContent"][list].get_array();
  if (items.error())
    return nullopt;
  for (auto item : items.value()) {
    if (auto deep = item["deep"].get_bool(); !deep.error() && deep.value())
      continue;
    auto id = item["id"].get_string();
    if (id.error())
      return nullopt;
    string chat = alias;
    if (auto c = item["chat"].get_string(); !c.error())
      chat = string(c.value());
    api::int53 n = 0;
    auto text = id.value();
    if (from_chars(text.data(), text.data() + text.size(), n).ec != errc{})
      return nullopt;
    out[chat].push_back(n);
  }
  return out;
}
constexpr string_view uncheckable =
    R"({"isError":true,"content":[{"type":"text","text":"Could not check these messages with Telegram. Try again shortly."}]})";
// Run a read; when any saved message in it had to be checked, run it again
// (under the lock again, so refreshed text is served and a chat hidden
// meanwhile is not). Each round only asks about messages not checked yet,
// so it ends; it refuses when Telegram cannot be asked. `run(true)` is a
// re-run: it must not wait again (wait_for_messages).
string checkedReply(const std::function<string(bool)> &run, const char *list,
                    const string &alias, bool locked) {
  for (int round = 0; round < 8; ++round) {
    auto out = run(round > 0);
    if (out.find("\"isError\":true") != string::npos)
      return out;
    auto served = servedIds(out, list, alias);
    if (!served)
      return string(uncheckable);
    auto r = checkServed(*served, locked);
    if (!r.ok)
      return string(uncheckable);
    if (!r.asked)
      return out;
  }
  return string(uncheckable);
}
// Ranked search across this client's visible chats.
string searchResult(uid_t principal, Json args) {
  fields(args, {"query", "match", "chats", "media", "sender", "since", "until",
                "sort", "limit", "deep"});
  SearchOptions o;
  if (!args["query"].error()) {
    o.terms = splitTerms(str(args, "query"));
    require(o.terms.size() <= 12);
  }
  if (!args["match"].error())
    o.any = str(args, "match") == "any";
  if (!args["media"].error())
    o.media = string(str(args, "media"));
  if (!args["sender"].error())
    o.sender = string(str(args, "sender"));
  if (!args["since"].error())
    require((o.after = dayStart(str(args, "since"))) != 0);
  if (!args["until"].error())
    require((o.before = dayStart(str(args, "until"))) != 0);
  if (!args["sort"].error())
    o.recent = str(args, "sort") == "recent";
  if (!args["limit"].error()) {
    auto n = args["limit"].get_uint64().value();
    require(n >= 1 && n <= 50);
    o.limit = unsigned(n);
  }
  require(!o.terms.empty() || !o.media.empty() || !o.sender.empty() ||
          o.after || o.before);
  bool deep = !args["deep"].error() && args["deep"].get_bool().value();
  set<string> wanted;
  if (!args["chats"].error())
    for (auto c : simdjson::dom::array(args["chats"].get_array().value()))
      wanted.insert(string(c.get_string().value()));

  struct Row {
    double rank;
    Id sent;
    string json;
    string alias;
    bool deep = false;
  };
  vector<Row> rows;
  vector<string> searched;
  set<string> cached; // chat head + id of every cached candidate, for deep
  vector<tuple<Scope, api::int53, string, string, Id>> deepTargets;
  bool ranked = !o.recent && !o.terms.empty();
  // Rank the saved history; when saved messages from an earlier run would
  // be served, check them with Telegram and rank again (under the lock, so
  // deletions, edits and a chat hidden meanwhile all count). Deep search
  // runs once, after.
  for (int round = 0;; ++round) {
  rows.clear();
  searched.clear();
  cached.clear();
  deepTargets.clear();
  {
    shared_lock guard(delivery);
    if (Shutdown::stopping() || !feed || !feed->fresh(continuousMs()))
      return R"({"isError":true,"content":[{"type":"text","text":"Unavailable"}]})";
    struct Target {
      Projection *view;
      Scope scope;
      string head;
      vector<RankedHit> hits;
      string alias;
    };
    vector<Target> targets;
    for (auto &e : feed->scopes()) {
#ifdef TG_READ_ONLY
      if (e.rules.scope.principal != principal)
        continue;
#endif
      if (!feed->visible(e) || (!wanted.empty() && !wanted.contains(e.alias)))
        continue;
      searched.push_back(e.alias);
      auto title = feed->title(e);
      targets.push_back(
          {e.view.get(), e.rules.scope,
           "{\"chat\":" + quoteText(e.alias) +
               (title.empty() ? string() : ",\"title\":" + quoteText(title)) +
               ",",
           {},
           e.alias});
      if (deep)
        deepTargets.emplace_back(e.rules.scope, e.chat(), e.alias,
                                 targets.back().head, e.retentionSeconds);
    }
    // Rank every chat at once (each has its own database), merge as before,
    // then build snippets and JSON for the winners only.
    // A failing chat (I/O error, corrupt page) fails this search as before,
    // never the process: errors are carried out of the threads.
    std::atomic<size_t> next{0};
    std::mutex failedMutex;
    std::exception_ptr failed;
    auto work = [&]() noexcept {
      try {
        for (size_t i; (i = next++) < targets.size();)
          if (auto hits = targets[i].view->rankTop(targets[i].scope, o))
            targets[i].hits = std::move(*hits);
      } catch (...) {
        std::lock_guard g(failedMutex);
        if (!failed)
          failed = std::current_exception();
        next = targets.size();
      }
    };
    vector<thread> pool;
    auto threads = min<size_t>(targets.size(),
                               max(1u, thread::hardware_concurrency()));
    for (size_t k = 1; k < threads; ++k) {
      try {
        pool.emplace_back(work);
      } catch (const std::system_error &) {
        break; // no more threads: the rest runs on this one
      }
    }
    work();
    for (auto &th : pool)
      th.join();
    if (failed)
      std::rethrow_exception(failed);
    struct Pick {
      RankedHit hit;
      size_t target;
    };
    vector<Pick> picks;
    for (size_t i = 0; i < targets.size(); ++i)
      for (auto &h : targets[i].hits)
        picks.push_back({h, i});
    stable_sort(picks.begin(), picks.end(), [&](const Pick &a, const Pick &b) {
      if (ranked && a.hit.rank != b.hit.rank)
        return a.hit.rank < b.hit.rank;
      return a.hit.sent > b.hit.sent;
    });
    // Deep search may add rows, so keep every chat's candidates for the
    // duplicate check below but render only what can still win.
    vector<vector<Id>> ids(targets.size());
    for (size_t k = 0; k < picks.size() && k < o.limit; ++k)
      ids[picks[k].target].push_back(picks[k].hit.id);
    vector<vector<string>> json(targets.size());
    for (size_t i = 0; i < targets.size(); ++i)
      if (!ids[i].empty())
        json[i] = targets[i].view->render(targets[i].scope, o, ids[i]);
    vector<size_t> used(targets.size());
    for (size_t k = 0; k < picks.size() && k < o.limit; ++k) {
      auto &t = targets[picks[k].target];
      auto &text = json[picks[k].target][used[picks[k].target]++];
      if (!text.empty())
        rows.push_back({picks[k].hit.rank, picks[k].hit.sent,
                        t.head + text.substr(1), t.alias});
    }
    // Every candidate, winner or not, counts as already found for deep.
    for (auto &pk : picks)
      cached.insert(targets[pk.target].head + "\"id\":\"" +
                    to_string(pk.hit.id) + "\"");
  }
  map<string, vector<api::int53>> served;
  for (auto &row : rows) {
    auto k = row.json.find("\"id\":\"");
    if (k == string::npos)
      return string(uncheckable);
    served[row.alias].push_back(
        api::int53(strtoll(row.json.c_str() + k + 6, nullptr, 10)));
  }
  auto check = checkServed(served, false);
  if (!check.ok)
    return string(uncheckable);
  if (!check.asked)
    break; // nothing left to check: serve this round
  if (round >= 7)
    return string(uncheckable);
  }
  // Server-side search for older history, one chat at a time, outside the
  // delivery lock. Results already in the cache are skipped.
  size_t deepFound = 0;
  if (deep) {
    auto &seen = cached;
    string text;
    for (auto &t : o.terms)
      text += (text.empty() ? "" : " ") + t;
    for (auto &[scope, chat, alias, head, retention] : deepTargets) {
      Id floor = retention ? Id(History::unixSeconds()) - retention : 0;
      auto out = broker.run(make_unique<jobs::DeepSearch>(
                                scope, chat, text, o.media, max(o.after, floor),
                                o.before, feed->known(), int(o.limit)),
                            chrono::seconds(20));
      if (!out || out->size() < 3)
        continue;
      simdjson::dom::parser parser;
      auto doc = parser.parse(*out);
      if (doc.error())
        continue;
      for (auto item : doc.get_array()) {
        auto json = string(simdjson::minify(item));
        auto id = string(item["id"].get_string().value());
        if (seen.contains(head + "\"id\":\"" + id + "\""))
          continue;
        auto date = string(item["date"].get_string().value_unsafe());
        rows.push_back(
            {0.0, dayStart(date.substr(0, 10)),
             head + json.substr(1, json.size() - 2) + ",\"deep\":true}",
             alias, true});
        ++deepFound;
      }
    }
    // Deep search runs unlocked for up to 20 s a chat: a chat the owner hid
    // or revoked meanwhile must not be delivered, cached rows included.
    shared_lock guard(delivery);
    if (Shutdown::stopping() || !feed || !feed->fresh(continuousMs()))
      return R"({"isError":true,"content":[{"type":"text","text":"Unavailable"}]})";
    set<string> still;
    for (auto &e : feed->scopes()) {
#ifdef TG_READ_ONLY
      if (e.rules.scope.principal != principal)
        continue;
#endif
      if (feed->visible(e))
        still.insert(e.alias);
    }
    erase_if(rows, [&](const Row &r) { return !still.contains(r.alias); });
    erase_if(searched, [&](const string &a) { return !still.contains(a); });
    deepFound = size_t(count_if(rows.begin(), rows.end(),
                                [](const Row &r) { return r.deep; }));
  }
  stable_sort(rows.begin(), rows.end(), [&](const Row &a, const Row &b) {
    if (ranked && a.rank != b.rank)
      return a.rank < b.rank;
    return a.sent > b.sent;
  });
  if (rows.size() > o.limit)
    rows.resize(o.limit);
  string out = "{\"results\":[";
  for (size_t i = 0; i < rows.size(); ++i)
    out += (i ? "," : "") + rows[i].json;
  out += "],\"searched\":[";
  for (size_t i = 0; i < searched.size(); ++i)
    out += (i ? "," : "") + quoteText(searched[i]);
  out += "],\"count\":" + to_string(rows.size());
  if (deep)
    out += ",\"deep_results\":" + to_string(deepFound);
  if (rows.empty())
    out += ",\"hint\":\"No match. Try fewer or different terms, synonyms, "
           "another language, match any, a media filter alone, a wider "
           "date range, or deep.\"";
  return content(out + "}");
}
#endif
#if defined(TG_READ_ONLY) || defined(TG_TEST_WRITER)
// Block until new messages arrive in visible chats (push for agents). The
// cursor maps each alias to the last Telegram message ID delivered, so it
// stays valid across worker restarts. Without a cursor it starts at the
// newest message and waits for the next one.
// `immediate`: a re-run after a check; answer at once instead of waiting.
string waitResult(uid_t principal, Json args, bool immediate = false) {
  fields(args, {"chats", "query", "match", "media", "sender", "cursor",
                "timeout", "limit", "include_outgoing"});
  SearchOptions o;
  if (!args["query"].error())
    o.terms = splitTerms(str(args, "query"));
  if (!args["match"].error())
    o.any = str(args, "match") == "any";
  if (!args["media"].error())
    o.media = string(str(args, "media"));
  if (!args["sender"].error()) {
    o.sender = string(str(args, "sender"));
    require(o.sender.size() <= 64 && o.sender.find('\0') == string::npos);
  }
  o.incomingOnly = args["include_outgoing"].error() ||
                   !args["include_outgoing"].get_bool().value();
  unsigned timeout = 30, limit = 20;
  if (!args["timeout"].error()) {
    auto n = args["timeout"].get_uint64().value();
    require(n <= 60);
    timeout = unsigned(n);
  }
  if (immediate)
    timeout = 0;
  if (!args["limit"].error()) {
    auto n = args["limit"].get_uint64().value();
    require(n >= 1 && n <= 100);
    limit = unsigned(n);
  }
  set<string> wanted;
  if (!args["chats"].error())
    for (auto c : simdjson::dom::array(args["chats"].get_array().value()))
      wanted.insert(string(c.get_string().value()));
  map<string, Id> position;
  bool fresh = args["cursor"].error();
  if (!fresh) {
    auto cursor = str(args, "cursor");
    require(cursor.size() <= 4096);
    for (size_t i = 0; i < cursor.size();) {
      auto end = cursor.find(',', i);
      if (end == string_view::npos)
        end = cursor.size();
      auto item = cursor.substr(i, end - i);
      auto colon = item.find(':');
      require(colon != string_view::npos && colon > 0 && colon <= 32);
      Id id = 0;
      auto digits = item.substr(colon + 1);
      require(!digits.empty() && digits.size() <= 19);
      for (char c : digits) {
        require(c >= '0' && c <= '9');
        id = id * 10 + Id(c - '0');
      }
      require(id <= INT64_MAX);
      position[string(item.substr(0, colon))] = id;
      i = end + 1;
    }
  }
  auto deadline = chrono::steady_clock::now() + chrono::seconds(timeout);
  vector<string> rows;
  for (;;) {
    auto seen = History::changes();
    {
      shared_lock guard(delivery);
      if (Shutdown::stopping() || !feed || !feed->fresh(continuousMs()))
        return R"({"isError":true,"content":[{"type":"text","text":"Unavailable"}]})";
      map<string, Id> next;
      for (auto &e : feed->scopes()) {
#ifdef TG_READ_ONLY
        if (e.rules.scope.principal != principal)
          continue;
#endif
        if (!feed->visible(e) || (!wanted.empty() && !wanted.contains(e.alias)))
          continue;
        auto head = e.view->latest(e.rules.scope);
        auto known = position.find(e.alias);
        // A chat new to this cursor starts at its newest message.
        Id after = fresh || known == position.end() ? head : known->second;
        next[e.alias] = after;
        if (head <= after || rows.size() >= limit)
          continue;
        auto q = o;
        q.afterId = after;
        q.uptoId = head;
        q.limit = unsigned(limit - rows.size());
        auto hits = e.view->search(e.rules.scope, q);
        if (!hits)
          continue;
        auto title = feed->title(e);
        auto prefix =
            "{\"chat\":" + quoteText(e.alias) +
            (title.empty() ? string() : ",\"title\":" + quoteText(title)) + ",";
        for (auto &h : *hits)
          rows.push_back(prefix + h.json.substr(1));
        // A full page resumes after its last hit; otherwise skip to head
        // (non-matching messages are passed over, not delivered later).
        next[e.alias] = hits->size() == q.limit && !hits->empty()
                            ? hits->back().id
                            : head;
      }
      position = std::move(next);
    }
    fresh = false;
    if (!rows.empty() || Shutdown::stopping())
      break;
    auto now = chrono::steady_clock::now();
    if (now >= deadline)
      break;
    History::awaitChange(seen, min<chrono::milliseconds>(
                                   chrono::duration_cast<chrono::milliseconds>(
                                       deadline - now),
                                   chrono::milliseconds(1000)));
  }
  string cursor;
  for (auto &[alias, id] : position)
    cursor += (cursor.empty() ? "" : ",") + alias + ":" + to_string(id);
  string out = "{\"messages\":[";
  for (size_t i = 0; i < rows.size(); ++i)
    out += (i ? "," : "") + rows[i];
  out += "],\"count\":" + to_string(rows.size()) +
         ",\"cursor\":" + quoteText(cursor) +
         ",\"timed_out\":" + (rows.empty() ? "true" : "false") + "}";
  return content(out);
}
#endif
#if defined(TG_READ_ONLY) || defined(TG_TEST_WRITER)
// On-demand chat information through the broker. The alias must be visible
// to this client before the query and again before the answer is returned.
string infoResult(uid_t principal, string_view name, Json args) {
  WithoutRequestLock unlocked;
  if (name == "search")
    return searchResult(principal, args); // checks inside, before deep
  if (name == "wait_for_messages")
    return checkedReply(
        [&](bool rerun) { return waitResult(principal, args, rerun); },
        "messages", "", false);
  constexpr string_view unavailable =
      R"({"isError":true,"content":[{"type":"text","text":"Unavailable"}]})";
  if (name == "get_photo")
    fields(args, {"chat", "user_id"});
  else if (name == "download_media")
    fields(args, {"chat", "message_id"});
  else
    fields(args, {"chat"});
  string alias(str(args, "chat"));
  Id retention = 0;
  auto locate = [&]() -> optional<pair<Scope, api::int53>> {
    shared_lock guard(delivery);
    if (Shutdown::stopping() || !feed || !feed->fresh(continuousMs()))
      return nullopt;
    for (auto &e : feed->scopes()) {
#ifdef TG_READ_ONLY
      if (e.rules.scope.principal != principal)
        continue;
#endif
      if (e.alias == alias && feed->visible(e)) {
        retention = e.retentionSeconds;
        return pair{e.rules.scope, e.chat()};
      }
    }
    return nullopt;
  };
  auto target = locate();
  if (!target)
    return string(unavailable);
  // Oldest message date agents may read here, as in history and deep search.
  api::int53 floor =
      retention ? api::int53(History::unixSeconds()) - api::int53(retention) : 0;
  unique_ptr<Broker::Job> job;
  if (name == "get_chat_info")
    job = make_unique<jobs::ChatInfo>(target->first, target->second, floor);
  else if (name == "list_members")
    job = make_unique<jobs::Members>(target->second, feed->known());
  else if (name == "download_media") {
    auto text = str(args, "message_id");
    api::int53 message = 0;
    auto r = from_chars(text.data(), text.data() + text.size(), message);
    require(r.ec == errc{} && r.ptr == text.data() + text.size() &&
            message > 0);
    job = make_unique<jobs::DownloadMedia>(target->first, target->second,
                                           message, mediaFolder, floor);
  } else {
    api::int53 user = 0;
    if (!args["user_id"].error()) {
      auto text = str(args, "user_id");
      auto r = from_chars(text.data(), text.data() + text.size(), user);
      require(r.ec == errc{} && r.ptr == text.data() + text.size() && user > 0);
    }
    job = make_unique<jobs::Photo>(target->second, user);
  }
  auto out = broker.run(std::move(job),
                        chrono::seconds(name == "download_media" ? 60 : 20));
  if (!out || !locate())
    return string(unavailable);
  if (name == "get_photo" || name == "download_media") {
    auto key = out->find("\"data\":\"");
    if (key == string::npos)
      return content(*out);
    string mime = "image/jpeg";
    if (auto m = out->find("\"mime\":\""); m != string::npos)
      mime = out->substr(m + 8, out->find('"', m + 8) - m - 8);
    auto start = key + 8;
    auto data = out->substr(start, out->find('"', start) - start);
    return R"({"content":[{"type":"image","data":")" + data +
           R"(","mimeType":")" + mime + R"("}]})";
  }
  return content(*out);
}
#endif
string readMessagesOnce(uid_t principal, bool list, string_view target,
                        optional<string_view> query, unsigned limit,
                        string_view cursor);
string readMessages(uid_t principal, bool list, string_view target,
                    optional<string_view> query, unsigned limit,
                    string_view cursor) {
  if (list)
    return readMessagesOnce(principal, list, target, query, limit, cursor);
#if defined(TG_READ_ONLY) || defined(TG_TEST_WRITER)
  return checkedReply(
      [&](bool) {
        return readMessagesOnce(principal, list, target, query, limit, cursor);
      },
      "messages", string(target), true);
#endif
}
string readMessagesOnce([[maybe_unused]] uid_t principal, bool list,
                        string_view target, optional<string_view> query,
                        unsigned limit, string_view cursor) {
  string result = R"({"chats":[)";
  if (!Shutdown::stopping() && feed && feed->fresh(continuousMs()))
    for (auto &e : feed->scopes()) {
#ifdef TG_READ_ONLY
      if (e.rules.scope.principal != principal)
        continue;
#endif
      if (!feed->visible(e))
        continue;
      if (list) {
        if (result.back() != '[')
          result += ',';
        result += "{\"chat\":" + quoteText(e.alias);
        if (auto title = feed->title(e); !title.empty())
          result += ",\"title\":" + quoteText(title);
#ifdef TG_TEST_WRITER
        auto *chat = pilot ? pilot->find(e.alias) : nullptr;
        result += ",\"manual\":" +
                  quoteText(chat ? chat->manualAccess() : "disabled");
#endif
        result += "}";
      } else if (target == e.alias) {
        auto page = e.view->read(e.rules.scope, query, limit, cursor,
                                 e.complete ? completeContent : partialContent);
        if (page && feed->fresh(continuousMs()))
          return std::move(*page);
      }
    }
  if (list)
    return content(feed && feed->fresh(continuousMs()) ? result + "]}"
                                                       : "{\"chats\":[]}");
  return R"({"isError":true,"content":[{"type":"text","text":"Unavailable"}]})";
}
// Saved Messages may only come from the production pilot's saved list.
bool liveRosterHas([[maybe_unused]] int64_t peer) {
#ifdef TG_TEST_WRITER
  if (liveRoster)
    for (auto &e : liveRoster->entries)
      if (e.peer == peer)
        return true;
#endif
  return false;
}
void init(Id account, const vector<login::ChatInput> &chats, Id principal,
          Feed::Submit send) {
  vector<Feed::Entry> entries;
  for (auto &input : chats) {
    auto peer = input.peer;
    require(peer && peer != INT64_MIN && account && account <= INT64_MAX);
    // The account's own chat is Saved Messages: only from the owner's saved
    // chat list (agents cannot add it), read-only.
    bool saved = peer == api::int53(account);
    require(!saved || liveRosterHas(peer));
    auto kind = saved ? Kind::self : peer < 0 ? Kind::group : Kind::user;
    Scope scope{account,
                input.client ? input.client : principal,
                kind,
                Id(peer < 0 ? -peer : peer),
                Id(input.topic),
                1};
    Rules policy{1, scope, Mode::read_only};
    policy.savedMessages = saved;
    Action read{{scope, 0, Op::read, 0, false}, {}, {}, {}};
    require(decide(policy, read, {}, 1) == Decision::ready && peer != 777000);
    entries.push_back({input.alias, policy, {}, false, Id(input.days) * 86400});
  }
  unique_lock guard(delivery);
  Feed::OnIncoming incoming;
  Feed::OnSourceChange changed;
#ifdef TG_TEST_WRITER
  incoming = [](const Outbox::Incoming &m) {
    if (pilot)
      pilot->incoming(m);
  };
  changed = [](Scope scope, Id message) {
    if (pilot)
      pilot->changed(scope, message);
  };
#endif
  feed = make_unique<Feed>(account, std::move(entries), std::move(send),
                           std::move(incoming), std::move(changed));
#ifdef TG_READ_ONLY
  if (readerAccess)
    for (size_t i = 0; i < feed->scopes().size(); ++i)
      if (readerAccess->hidden(i))
        require(feed->revokeSlot(i));
#endif
  feed->poll(continuousMs());
}
// Offline replay: answer broker jobs with fixed data on a helper thread so
// MCP info tools work without Telegram.
void replayBroker() {
  thread([] {
    for (;;) {
      vector<pair<Broker::Id, Broker::Request>> queue;
      auto push = [&](Broker::Id id, Broker::Request r) {
        queue.emplace_back(id, std::move(r));
      };
      // Like the live account loop, run jobs under the exclusive delivery
      // lock so a tool that waits while holding the request lock deadlocks
      // here instead of only in production.
      if (broker.idle()) {
        this_thread::sleep_for(chrono::milliseconds(5));
        continue;
      }
      unique_lock guard(delivery);
      broker.poll(push);
      while (!queue.empty()) {
        auto [id, q] = std::move(queue.front());
        queue.erase(queue.begin());
        api::object_ptr<api::Object> answer;
        switch (q->get_id()) {
        case api::getChat::ID: {
          auto c = api::make_object<api::chat>();
          c->id_ = static_cast<api::getChat &>(*q).chat_id_;
          c->type_ = api::make_object<api::chatTypeSupergroup>(7, false);
          c->title_ = "Fixture group";
          c->unread_count_ = 3;
          answer = std::move(c);
          break;
        }
        case api::getSupergroupFullInfo::ID: {
          auto i = api::make_object<api::supergroupFullInfo>();
          i->description_ = "Fixture description";
          i->member_count_ = 2;
          answer = std::move(i);
          break;
        }
        case api::getForumTopic::ID: {
          auto t = api::make_object<api::forumTopic>();
          t->info_ = api::make_object<api::forumTopicInfo>();
          t->info_->name_ = "Desk";
          answer = std::move(t);
          break;
        }
        case api::getSupergroupMembers::ID: {
          auto m = api::make_object<api::chatMembers>();
          m->total_count_ = 1;
          auto one = api::make_object<api::chatMember>();
          one->member_id_ = api::make_object<api::messageSenderUser>(10);
          one->status_ = api::make_object<api::chatMemberStatusCreator>();
          m->members_.push_back(std::move(one));
          answer = std::move(m);
          break;
        }
        case api::getChatMember::ID: {
          // Only user 10 (the fixture's owner) is a member.
          auto &m = static_cast<api::getChatMember &>(*q);
          if (m.member_id_ &&
              m.member_id_->get_id() == api::messageSenderUser::ID &&
              static_cast<api::messageSenderUser &>(*m.member_id_).user_id_ ==
                  10) {
            auto one = api::make_object<api::chatMember>();
            one->member_id_ = api::make_object<api::messageSenderUser>(10);
            one->status_ = api::make_object<api::chatMemberStatusCreator>();
            answer = std::move(one);
          } else
            answer = api::make_object<api::error>(400, "Member not found");
          break;
        }
        case api::getChatPinnedMessage::ID:
        case api::getMessage::ID: {
          // Topic 1 text messages: 70 and the pinned 72 are three days old
          // (outside a one-day history window), 71 is new. Others missing.
          api::int53 chat, id;
          if (q->get_id() == api::getMessage::ID) {
            chat = static_cast<api::getMessage &>(*q).chat_id_;
            id = static_cast<api::getMessage &>(*q).message_id_;
          } else {
            chat = static_cast<api::getChatPinnedMessage &>(*q).chat_id_;
            id = 72;
          }
          if (id < 70 || id > 72) {
            answer = api::make_object<api::error>(404, "Not Found");
            break;
          }
          auto m = api::make_object<api::message>();
          m->chat_id_ = chat;
          m->id_ = id;
          m->date_ = api::int32(History::unixSeconds()) -
                     (id == 71 ? 0 : 3 * 86400);
          m->can_be_saved_ = true;
          m->topic_id_ = api::make_object<api::messageTopicForum>(1);
          auto text = api::make_object<api::messageText>();
          text->text_ = api::make_object<api::formattedText>();
          text->text_->text_ = id == 72 ? "Old pin" : "Fixture text";
          m->content_ = std::move(text);
          answer = std::move(m);
          break;
        }
        case api::searchStickers::ID:
        case api::getRecentStickers::ID: {
          auto list = api::make_object<api::stickers>();
          auto st = api::make_object<api::sticker>();
          st->id_ = 1;
          st->set_id_ = 99;
          st->emoji_ = "😀";
          st->format_ = api::make_object<api::stickerFormatWebp>();
          st->sticker_ = api::make_object<api::file>();
          st->sticker_->id_ = 5;
          st->sticker_->remote_ = api::make_object<api::remoteFile>();
          st->sticker_->remote_->id_ = "CAACfixture";
          st->sticker_->remote_->unique_id_ = "AgADfixture";
          list->stickers_.push_back(std::move(st));
          answer = std::move(list);
          break;
        }
        case api::getInstalledStickerSets::ID: {
          auto sets = api::make_object<api::stickerSets>();
          auto set = api::make_object<api::stickerSetInfo>();
          set->id_ = 99;
          set->title_ = "Fixture stickers";
          set->name_ = "fixture";
          set->size_ = 1;
          sets->sets_.push_back(std::move(set));
          answer = std::move(sets);
          break;
        }
        default:
          answer = api::make_object<api::error>(404, "Not Found");
        }
        broker.receive(id, *answer, push);
      }
      this_thread::sleep_for(chrono::milliseconds(5));
    }
  }).detach();
}
#ifdef TG_TEST_WRITER
void pilotReplay(const string &path, bool list, const string &ownerKey) {
  replayBroker();
  PilotReplay wire;
  {
    unique_lock guard(delivery);
    replayTime = 1;
  }
  std::map<Id, Feed::Request> reads;
  vector<login::ChatInput> roster{{"approved", -3, 4, 1}};
  if (list) {
    roster.push_back({"sibling", -3, 5, 1});
    roster.push_back({"other", -8, 4, 1});
  }
  // Older history pages: the fixture has none, so answer them empty.
  vector<Id> olderPages;
  init(1, roster, 1, [&](Id id, Feed::Request q) {
    if (q->get_id() == api::getChatHistory::ID &&
        static_cast<api::getChatHistory &>(*q).from_message_id_)
      olderPages.push_back(id);
    else
      reads.emplace(id, std::move(q));
  });
  {
    unique_lock guard(delivery);
    pilot = make_unique<Pilot>(
        *feed, 1, path, true, pilotClock,
        [&](Id id, Feed::Request q) { wire.submit(id, std::move(q)); }, list,
        ownerKey);
    attachLedger(":memory:");
  }
  cout << "ready" << endl;
  char op;
  auto respond = [&](int expected, Collector::Result result) {
    require(!reads.empty());
    auto entry = reads.extract(reads.begin());
    require(entry.mapped()->get_id() == expected);
    pilot->receive(entry.key(), result);
    while (!olderPages.empty()) {
      auto page = olderPages.back();
      olderPages.pop_back();
      Collector::Result none = api::make_object<api::messages>();
      pilot->receive(page, none);
    }
  };
  while (cin.get(op)) {
    unique_lock guard(delivery);
    feed->poll(continuousMs());
    bool ok = true;
    if (op == 'u' || (list && op == 'R')) {
      if (op == 'u') {
        Collector::Result auth =
            api::make_object<api::updateAuthorizationState>(
                api::make_object<api::authorizationStateReady>());
        pilot->receive(0, auth);
        Collector::Result up = api::make_object<api::updateConnectionState>(
            api::make_object<api::connectionStateReady>());
        pilot->receive(0, up);
        auto me = api::make_object<api::user>();
        me->id_ = 1;
        respond(api::getMe::ID, std::move(me));
      }
      for (size_t i = 0; i < roster.size(); ++i) {
        if ((op == 'R' && i != 1) || i >= feed->scopes().size() ||
            feed->scopes()[i].rules.visibility == Mode::hidden)
          continue;
        auto &entry = roster[i];
        auto chat = api::make_object<api::chat>();
        chat->id_ = entry.peer;
        chat->type_ = api::make_object<api::chatTypeSupergroup>(7, false);
        respond(api::getChat::ID, std::move(chat));
      }
      for (size_t i = 0; i < roster.size(); ++i) {
        if ((op == 'R' && i != 1) || i >= feed->scopes().size() ||
            feed->scopes()[i].rules.visibility == Mode::hidden)
          continue;
        auto &entry = roster[i];
        auto history = api::make_object<api::messages>();
        for (auto topic : {4, 5}) {
          auto fixture = testPreflight({{1, 1, Kind::group, 3, 4, 1},
                                        1,
                                        Op::reply,
                                        topic == 4 ? Id(17) : Id(18)},
                                       History::unixSeconds());
          fixture.target->chat_id_ = entry.peer;
          fixture.target->topic_id_ =
              api::make_object<api::messageTopicForum>(topic);
          if (entry.peer == -8 || topic == 5)
            static_cast<api::messageText &>(*fixture.target->content_)
                .text_->text_ = entry.peer == -8 ? "other" : "sibling";
          history->messages_.push_back(std::move(fixture.target));
        }
        respond(api::getChatHistory::ID, std::move(history));
      }
    } else if (op == 'T' || op == 'U' || op == 'V') {
      replayLag = op == 'T' ? 5 : op == 'V' ? 905 : 0;
    } else if (std::string_view("LASWOGHN").find(op) !=
               std::string_view::npos) {
      auto source =
          testPreflight({{1, 1, Kind::group, 3, 4, 1}, 1, Op::reply, 27},
                        History::unixSeconds());
      auto &m = *source.target;
      if (op == 'N')
        m.id_ = 28;
      static_cast<api::messageText &>(*m.content_).text_->text_ =
          op == 'A'   ? "/ack"
          : op == 'S' ? "/status"
                      : "/like";
      if (op == 'W')
        m.sender_id_ = api::make_object<api::messageSenderUser>(43);
      if (op == 'O')
        m.is_outgoing_ = true;
      if (op == 'G')
        m.topic_id_ = api::make_object<api::messageTopicForum>(5);
      if (op == 'H')
        m.date_ -= 30;
      Collector::Result update =
          api::make_object<api::updateNewMessage>(std::move(source.target));
      pilot->receive(0, update);
    } else if (op == 'e' || op == 'z' || op == 'D') {
      Collector::Result update;
      if (op == 'e') {
        auto edit = api::make_object<api::updateMessageEdited>();
        edit->chat_id_ = -3;
        edit->message_id_ = 17;
        update = std::move(edit);
      } else {
        auto del = api::make_object<api::updateDeleteMessages>();
        del->chat_id_ = -3;
        del->message_ids_ = {op == 'D' ? 27 : 17};
        update = std::move(del);
      }
      pilot->receive(0, update);
      if (op == 'e') {
        auto refresh =
            testPreflight({{1, 1, Kind::group, 3, 4, 1}, 1, Op::reply, 17},
                          History::unixSeconds());
        static_cast<api::messageText &>(*refresh.target->content_)
            .text_->text_ = "Edited";
        respond(api::getMessage::ID, std::move(refresh.target));
      }
    } else if (op == '!') {
      // Test shutdown with the account loop stalled on the next stdin read.
      Shutdown::install();
    } else if (op == '<') {
      feed->revoke();
      Collector::Result closing =
          api::make_object<api::updateAuthorizationState>(
              api::make_object<api::authorizationStateClosing>());
      pilot->receive(0, closing);
    } else if (op == '>') {
      require(feed->scopes().empty());
      pilot->closed();
    } else if (op == 'd') {
      Collector::Result lost = api::make_object<api::updateConnectionState>(
          api::make_object<api::connectionStateConnecting>());
      pilot->receive(0, lost);
    } else
      ok = wire.step(*pilot, op);
    pilot->poll();
    sweepPilotUploads();
    cout << (ok ? "applied" : "ignored") << endl;
  }
  _exit(0);
}
#else
void replay(Id principal, bool list, uid_t second, const string &directory,
            const string &ownerKey) {
  replayBroker();
  {
    unique_lock lock(delivery);
    replayTime = 1;
  }
  vector<pair<Id, Feed::Request>> requests;
  vector<login::ChatInput> scopes{{"approved", -42, 1, 1}};
  if (list) {
    scopes.push_back({"updates", -42, 3, 7, second});
    scopes.push_back({"other", -43, 1, 1});
  }
  if (!ownerKey.empty())
    readerAccess = make_unique<ReaderAccess>(directory, ownerKey, 10, 0,
                                             principal, second, scopes);
  init(10, scopes, principal, [&](Id id, Feed::Request q) {
    requests.emplace_back(id, std::move(q));
  });
  cout << "ready" << endl;
  char cmd;
  while (cin.get(cmd)) {
    unique_lock guard(delivery);
    switch (cmd) {
    case 'l':
      replayTime = 0;
      feed->poll(continuousMs());
      break;
    case 'g':
      replayTime += 3000;
      break;
    case 't':
      replayTime += 1000;
      feed->poll(continuousMs());
      break;
    case 'h':
    case 'w':
    case 'n':
      feed->poll(continuousMs());
      break;
    case 'a':
      feed->receive(0, api::updateAuthorizationState(
                           api::make_object<api::authorizationStateReady>()));
      break;
    case 'd':
      feed->receive(0, api::updateConnectionState(
                           api::make_object<api::connectionStateConnecting>()));
      break;
    case 'u':
    case 'W':
    case 'b':
    case 'x':
      feed->receive(0, api::updateConnectionState(
                           api::make_object<api::connectionStateReady>()));
      break;
    case 'r':
      feed->revoke();
      break;
    case 'E':
    case 'v':
    case 'e': {
      api::updateMessageEdited edit;
      edit.chat_id_ = -42;
      edit.message_id_ = 17;
      feed->receive(0, edit);
      break;
    }
    case 'z': {
      api::updateDeleteMessages del;
      del.chat_id_ = -42;
      del.message_ids_ = {17};
      feed->receive(0, del);
      break;
    }
    case 'N':   // a new incoming message (wait_for_messages)
    case 'O': { // a new outgoing message
      static int next = 40;
      api::updateNewMessage update;
      auto m = api::make_object<api::message>();
      m->chat_id_ = -42;
      m->id_ = next++;
      m->date_ = History::unixSeconds();
      m->can_be_saved_ = true;
      m->is_outgoing_ = cmd == 'O';
      m->topic_id_ = api::make_object<api::messageTopicForum>(1);
      auto text = api::make_object<api::messageText>();
      text->text_ = api::make_object<api::formattedText>();
      text->text_->text_ =
          cmd == 'O' ? "my own note" : "listing notice " + to_string(m->id_);
      m->content_ = std::move(text);
      update.message_ = std::move(m);
      feed->receive(0, update);
      break;
    }
    default:
      _exit(2);
    }
    while (!requests.empty()) {
      auto [id, q] = std::move(requests.back());
      requests.pop_back();
      switch (q->get_id()) {
      case api::getAuthorizationState::ID:
        feed->receive(id, api::authorizationStateReady());
        break;
      case api::testNetwork::ID:
        if (cmd == 'w')
          break; // Drop the probe reply while continuing to poll.
        if (cmd == 'n')
          feed->receive(id, api::error(500, "offline"));
        else
          feed->receive(id, api::ok());
        break;
      case api::getMe::ID: {
        api::user me;
        me.id_ = cmd == 'x' ? 11 : 10;
        feed->receive(id, me);
        break;
      }
      case api::getChat::ID: {
        api::chat chat;
        chat.id_ = static_cast<api::getChat &>(*q).chat_id_;
        chat.type_ = api::make_object<api::chatTypeSupergroup>();
        feed->receive(id, chat);
        break;
      }
      case api::getChatHistory::ID:
        if (static_cast<api::getChatHistory &>(*q).from_message_id_) {
          feed->receive(id, api::messages()); // no older fixture pages
          break;
        }
        [[fallthrough]];
      case api::getMessage::ID: {
        auto chat = q->get_id() == api::getMessage::ID
                        ? static_cast<api::getMessage &>(*q).chat_id_
                        : static_cast<api::getChatHistory &>(*q).chat_id_;
        if (cmd == 'W' && chat == -43)
          break;
        auto mk = [chat](int topic, int id, string body) {
          auto m = api::make_object<api::message>();
          m->chat_id_ = chat;
          m->id_ = id;
          m->date_ = History::unixSeconds();
          m->can_be_saved_ = true;
          m->topic_id_ = api::make_object<api::messageTopicForum>(topic);
          auto text = api::make_object<api::messageText>();
          text->text_ = api::make_object<api::formattedText>();
          text->text_->text_ = std::move(body);
          m->content_ = std::move(text);
          return m;
        };
        if (q->get_id() == api::getMessage::ID) {
          if (cmd == 'E')
            break; // Lose the full-message response to a partial edit.
          auto m = mk(1, 17, cmd == 'v' ? "Updated" : "Edited");
          feed->receive(id, *m);
        } else {
          api::messages messages;
          messages.messages_.push_back(
              mk(1, 17, chat == -42 ? "거래소 check" : "Other group"));
          messages.messages_.push_back(mk(2, 18, "HIDDEN_MARKER"));
          if (list && chat == -42)
            messages.messages_.push_back(mk(3, 38, "Topic three"));
          if (list && chat == -42 && cmd == 'b') {
            auto recent = mk(3, 16, "Two days old");
            recent->date_ -= 172800;
            messages.messages_.push_back(std::move(recent));
            auto expired = mk(1, 15, "HIDDEN_MARKER");
            expired->date_ -= 172800;
            messages.messages_.push_back(std::move(expired));
          }
          if (cmd == 'b')
            for (int i = 19; i <= 37; ++i)
              messages.messages_.push_back(mk(1, i, string(112, 'x')));
          feed->receive(id, messages);
        }
        break;
      }
      default:
        _exit(3);
      }
    }
    cout << "applied" << endl;
  }
  _exit(0);
}
#endif
// Test network by default; --prod-list and --prod-send-list select the main
// network with a separate state directory. The private control stream is not
// the MCP transport. No access to the user's installed Telegram clients or
// their session files.
struct Startup {
  login::ScopeInput config;
  string hash, key;
};
// All interactive input. Production pilots run this once in the supervising
// parent so automatic restarts never prompt again.
Startup prepare(const string &directory, bool list, uid_t allowed,
                const string &ownerKey, uid_t second) {
#ifdef TG_TEST_WRITER
  optional<roster::Roster> stored;
  if (login::production) {
    try {
      stored = roster::load(directory);
    } catch (...) {
      cerr << "\nThe saved chat list in " << directory
           << " is unreadable or has unsafe permissions." << endl;
      throw;
    }
  }
  optional<roster::Secrets> saved;
  if (login::production && stored) {
    try {
      saved = roster::loadSecrets(directory);
    } catch (...) {
      cerr << "\nThe saved secrets in " << directory
           << " are unreadable or have unsafe permissions." << endl;
      throw;
    }
  }
  unattendedStart = stored && saved;
  auto config = [&] {
    if (!stored)
      return login::ScopeInput(list, allowed, second);
    if (!unattendedStart)
      login::terminal();
    vector<login::ChatInput> chats;
    cerr << "\nUsing the saved chat list (change it from the review app):"
         << endl;
    for (auto &e : stored->entries) {
      chats.push_back({e.alias, e.peer, e.topic, e.days, 0});
      cerr << "  " << e.alias << "  chat " << e.peer << "  topic " << e.topic
           << "  " << e.days << " days" << endl;
    }
    return login::ScopeInput(stored->account, stored->app, std::move(chats));
  }();
#else
  login::ScopeInput config(list, allowed, second);
#endif
  auto account = config.account, app = config.app;
#ifdef TG_TEST_WRITER
  // Saving secrets at setup already confirmed live sending for this folder.
  if (!unattendedStart) {
    const char *word = login::production ? "LIVE SEND" : "TEST SEND";
    login::help(
        login::production
            ? "Final safety check. Type LIVE SEND exactly (capitals, one "
              "space) to let this worker send after your approval. "
              "Hidden."
            : "Type TEST SEND exactly to allow signed test-network "
              "sends. Hidden.");
    bool confirmed = false;
    for (int i = 0; i < login::attempts && !confirmed; ++i) {
      confirmed =
          login::secret(
              login::production
                  ? "Type LIVE SEND to allow signed messages, attachments and "
                    "reactions on Telegram's main network including "
                    "owner-enabled automatic rules: "
                  : "Type TEST SEND to allow signed test-network messages, "
                    "attachments and reactions including owner-enabled "
                    "automatic rules: ") == word;
      if (!confirmed)
        login::retry("did not match exactly");
    }
    require(confirmed);
  }
#endif
  string rosterTag, legacy;
#ifdef TG_TEST_WRITER
  // Refuse a changed owner or destination before prompting for credentials.
  for (auto &e : config.chats)
    rosterTag += "/" + e.alias + "/" + to_string(e.peer) + "/" +
                 to_string(e.topic) + "/" + to_string(e.days);
  rosterTag = (list ? "/pilot-list/" : "/pilot-single/") +
              sha256("owner-v1/" + ownerKey + rosterTag);
  // A production folder binds only the owner key; the chat list lives in its
  // rosterTag file. Older production folders upgrade once from the full hash.
  if (login::production) {
    legacy = stored ? string{} : rosterTag;
    rosterTag = "/pilot-owner/" + sha256("owner-v2/" + ownerKey);
  }
#else
  if (second && ownerKey.empty()) {
    string assignments = "split-v1/" + to_string(second);
    for (auto &e : config.chats) {
      assignments += "/" + e.alias + "/" + to_string(e.peer) + "/" +
                     to_string(e.topic) + "/" + to_string(e.days) + "/" +
                     to_string(e.client);
    }
    rosterTag = "/split/" + sha256(assignments + rosterTag);
  }
#endif
#ifdef TG_READ_ONLY
  if (!ownerKey.empty())
    readerAccess = make_unique<ReaderAccess>(directory, ownerKey, account, app,
                                             allowed ? allowed : geteuid(),
                                             second, config.chats);
  else
#endif
    try {
      login::directory(directory, config, allowed, rosterTag, legacy);
#ifdef TG_TEST_WRITER
      if (login::production) {
        liveRoster = stored ? *stored : roster::fromInput(config);
        stateDir = directory;
        if (!stored)
          roster::save(directory, *liveRoster);
      }
#endif
    } catch (...) {
      cerr << "\nThese answers do not match the ones this state folder was "
              "created with (account ID, API ID, owner key, and each alias, "
              "chat ID, topic and history window must be identical), or the "
              "folder "
           << directory
           << " has wrong ownership or permissions. "
              "Restart with the original answers, or use a new socket name "
              "to start over."
           << endl;
      throw;
    }
#ifdef TG_TEST_WRITER
  if (unattendedStart) {
    cerr << "Using the saved API hash and database key." << endl;
    return {std::move(config), saved->hash, saved->key};
  }
#endif
  auto hash = login::hexSecret(login::net("Test API hash (32 lowercase hex): ",
                                          "API hash (32 lowercase hex): "),
                               32,
                               "API hash from my.telegram.org, next to the "
                               "API ID. Hidden while you type.");
  auto key = login::hexSecret(
      login::net("Dedicated test database key (64 lowercase hex): ",
                 "Dedicated database key (64 lowercase hex): "),
      64,
      "A random key you create once to encrypt the local Telegram "
      "database. Generate with  openssl rand -hex 32  and keep it in a "
      "password manager. Reuse the same key on every restart. Hidden.");
#ifdef TG_TEST_WRITER
  if (login::production) {
    auto answer = login::text(
        "Save the API hash and database key in the worker's private folder? "
        "Then restarts, updates and the background service need no typing. "
        "Only the worker user and root can read it.",
        "Save secrets for unattended restarts? (yes/no): ",
        [](const string &v) -> const char * {
          return v == "yes" || v == "no" ? nullptr : "answer yes or no";
        });
    if (answer == "yes") {
      roster::saveSecrets(directory, {hash, key});
      cerr << "Saved. Install the service with script/install_service.sh."
           << endl;
    }
  }
#endif
  return {std::move(config), std::move(hash), std::move(key)};
}
void accountLoop(const string &directory, bool check, bool list, uid_t allowed,
                 const string &ownerKey, uid_t second,
                 optional<Startup> preset = nullopt) {
  using namespace td;
  auto ready = preset ? std::move(*preset)
                      : prepare(directory, list, allowed, ownerKey, second);
  auto &config = ready.config;
  auto account = config.account, app = config.app;
  auto &hash = ready.hash;
  auto &key = ready.key;
  // TDLib's own warnings and errors go to tdlib.log beside the events (it
  // rotates at 32 MiB, keeping tdlib.log.old); otherwise nowhere.
  auto log = td::ClientManager::execute(api::make_object<api::setLogStream>(
      telemetry::enabled()
          ? api::object_ptr<api::LogStream>(api::make_object<api::logStreamFile>(
                telemetry::folder + "/tdlib.log", 32 << 20, false))
          : api::object_ptr<api::LogStream>(
                api::make_object<api::logStreamEmpty>())));
  require(log && log->get_id() == api::ok::ID);
  if (telemetry::enabled()) {
    td::ClientManager::execute(api::make_object<api::setLogVerbosityLevel>(2));
    telemetry::shareTdlibLog();
  }
  if (telemetry::enabled())
    telemetry::startStats();
  auto loopStarted = chrono::steady_clock::now();
  telemetry::Event("account_loop")
      .num("pid", getpid())
      .num("chats", config.chats.size())
      .flag("production", login::production);
  ClientManager manager;
  auto client = manager.create_client_id();
  constexpr Id control = INT64_MAX;
  Id principal = allowed ? allowed : 1;
#ifdef TG_READ_ONLY
  if (!allowed)
    principal = geteuid();
#endif
  init(account, config.chats, principal, [&](Id ticket, Feed::Request fn) {
    manager.send(client, ticket, std::move(fn));
  });
#ifdef TG_TEST_WRITER
  {
    unique_lock guard(delivery);
    if (liveRoster)
      feed->saveHistory(savedHistory(stateDir, *liveRoster));
    pilot = make_unique<Pilot>(
        *feed, client,
        std::filesystem::canonical(directory).string() + "/pilot.sqlite", false,
        pilotClock,
        [&](Id id, Feed::Request q) { manager.send(client, id, std::move(q)); },
        list, ownerKey, storageFiles());
    if (login::production)
      chatDirectory = make_unique<Directory>(account);
    attachLedger(login::production ? stateDir + "/ledger.sqlite" : ":memory:");
    if (liveRoster) {
      bool cleared = false;
      for (size_t i = 0; i < liveRoster->entries.size(); ++i) {
        auto &e = liveRoster->entries[i];
        // A chat the owner added with a starting mode begins in "send after
        // approval" (its storage is new, so this runs once).
        if (e.fresh && e.startDirected) {
          require(pilot->at(i).setMode(Mode::directed));
          e.startDirected = false;
          cleared = true;
        }
        // A limit left from before a mode change never applies.
        if (e.autonomous && !pilot->at(i).directed()) {
          e.autonomous = 0;
          cleared = true;
        }
        pilot->autonomous(i, e.autonomous);
      }
      if (cleared)
        roster::save(stateDir, *liveRoster);
    }
    // New chats now have storage; later restarts must find it.
    if (liveRoster) {
      bool changed = false;
      for (auto &e : liveRoster->entries)
        changed |= std::exchange(e.fresh, false);
      if (changed)
        roster::save(stateDir, *liveRoster);
    }
  }
#endif
  unique_ptr<PermissionProbe> probe;
  if (check) {
    unique_lock lock(delivery);
    probe = make_unique<PermissionProbe>(
        client, feed->scopes().front().rules.scope,
        [&](Id ticket, Collector::Request fn) {
          manager.send(client, ticket, std::move(fn));
        });
  }
  cout << login::net("Test network only. ", "Telegram main network. ")
       << "Waiting for authentication and identity verification." << endl;
  manager.send(client, control, api::make_object<api::getAuthorizationState>());
  Shutdown shutdown;
  bool closing = false, parameters = false, restarting = false;
  std::function<void()> prompt;
  unsigned loginErrors = 0;
  auto sweepAt = chrono::steady_clock::now();
  for (;;) {
    auto r = manager.receive(0.25);
    bool valid = r.object && r.client_id == client;
    size_t before, after;
    string missing; // chats not visible, when the count changed
    optional<bool> result;
    if (valid) {
      auto id = r.object->get_id();
      if (r.request_id == 0)
        ++telemetry::updates;
      if (id == api::error::ID && r.request_id != 0) {
        // Telegram's own error messages ("Chat not found", "FLOOD_WAIT_7")
        // carry no message content.
        auto &err = static_cast<const api::error &>(*r.object);
        ++telemetry::tdlibErrors;
        telemetry::Event("tdlib_error")
            .num("code", err.code_)
            .str("message", err.message_.substr(0, 200))
            .num("request", r.request_id);
      } else if (id == api::updateConnectionState::ID) {
        auto &u = static_cast<const api::updateConnectionState &>(*r.object);
        auto state = u.state_ ? u.state_->get_id() : 0;
        telemetry::Event("connection").str(
            "state", state == api::connectionStateReady::ID ? "ready"
                     : state == api::connectionStateUpdating::ID ? "updating"
                     : state == api::connectionStateConnecting::ID ? "connecting"
                     : state == api::connectionStateConnectingToProxy::ID
                         ? "connecting_to_proxy"
                     : state == api::connectionStateWaitingForNetwork::ID
                         ? "waiting_for_network"
                         : "unknown");
      } else if (id == api::updateAuthorizationState::ID) {
        auto &u = static_cast<const api::updateAuthorizationState &>(*r.object);
        auto state = u.authorization_state_ ? u.authorization_state_->get_id() : 0;
        telemetry::Event("authorization").str(
            "state", state == api::authorizationStateReady::ID ? "ready"
                     : state == api::authorizationStateClosing::ID ? "closing"
                     : state == api::authorizationStateClosed::ID ? "closed"
                     : state == api::authorizationStateWaitTdlibParameters::ID
                         ? "wait_parameters"
                     : state == api::authorizationStateLoggingOut::ID
                         ? "logging_out"
                         : "waiting_for_login");
      }
    }
    auto loopStart = chrono::steady_clock::now();
    {
      unique_lock lock(delivery);
      auto visible = []() {
        size_t count = 0;
        for (auto &e : feed->scopes())
          if (feed->visible(e))
            ++count;
        return count;
      };
      before = visible();
      if (shutdown.begin()) {
        feed->revoke();
        closing = true;
        manager.send(client, control, api::make_object<api::close>());
      }
#ifdef TG_TEST_WRITER
      // An owner changed the chat list: close TDLib cleanly, then exit with
      // 75 so the supervising parent starts a worker with the new list.
      else if (!closing && restartRequested) {
        feed->revoke();
        closing = restarting = true;
        cout << "Settings changed. Restarting the account worker." << endl;
        telemetry::Event("restart").str("why", "settings_changed");
        manager.send(client, control, api::make_object<api::close>());
      }
#endif
      feed->poll(continuousMs());
      if (chrono::steady_clock::now() >= sweepAt) {
        feed->sweep();
        sweepAt = chrono::steady_clock::now() + chrono::seconds(1);
        static auto mediaSweep = chrono::steady_clock::now();
        if (!mediaFolder.path.empty() &&
            chrono::steady_clock::now() >= mediaSweep) {
          mediaSweep = chrono::steady_clock::now() + chrono::minutes(1);
          error_code ec;
          auto cutoff =
              filesystem::file_time_type::clock::now() - chrono::hours(1);
          for (auto &item :
               filesystem::directory_iterator(mediaFolder.path, ec))
            if (item.is_regular_file(ec) && item.last_write_time(ec) < cutoff)
              filesystem::remove(item.path(), ec);
        }
      }
      {
        auto submit = [&](Broker::Id id, Broker::Request q) {
          manager.send(client, id, std::move(q));
        };
        if (valid && r.request_id != control &&
            broker.receive(r.request_id, *r.object, submit))
          valid = false;
        broker.poll(submit);
      }
#ifdef TG_TEST_WRITER
      if (chatDirectory) {
        auto submit = [&](Directory::Id id, Directory::Request q) {
          manager.send(client, id, std::move(q));
        };
        if (valid && r.request_id != control &&
            chatDirectory->receive(r.request_id, *r.object, submit))
          valid = false;
        chatDirectory->poll(submit);
      }
      if (valid && r.request_id != control &&
          pilot->receive(r.request_id, r.object))
        valid = false;
      pilot->poll();
      sweepPilotUploads();
#else
      if (valid && r.request_id != control) {
        if (probe && probe->receive(client, r.request_id, r.object, *feed,
                                    continuousMs()))
          valid = false;
        else
          feed->receive(r.request_id, *r.object);
      }
#endif
      after = visible();
      if (after != before && telemetry::enabled()) {
        missing.clear();
        size_t listed = 0;
        for (auto &e : feed->scopes())
          if (!feed->visible(e) && listed++ < 20)
            missing += (missing.empty() ? "" : ",") + e.alias;
      }
      if (probe)
        result = probe->poll(*feed, History::unixSeconds(), continuousMs());
    }
    // How long this step held the delivery lock: agents and the owner wait
    // meanwhile, and over 2 s the feed resynchronizes everything.
    {
      auto held = uint64_t(telemetry::since(loopStart));
      telemetry::raise(telemetry::maxLoopMs, held);
      if (held >= 250) {
        ++telemetry::slowLoops;
        telemetry::Event("slow_loop")
            .num("ms", held)
            .num("object", valid ? r.object->get_id() : 0)
            .flag("update", valid && r.request_id == 0);
      }
    }
    telemetry::visibleChats = int64_t(after);
    // Once per start: how long until every chat was readable, and what it
    // cost in history requests.
    static bool allReadable = false;
    size_t eligible = 0;
    if (!allReadable && feed)
      for (auto &e : feed->scopes())
        eligible += e.rules.visibility >= Mode::read_only;
    if (!allReadable && feed && after > 0 && after == eligible) {
      allReadable = true;
      telemetry::Event("startup")
          .num("chats", after)
          .num("ms_to_all_readable", telemetry::since(loopStarted))
          .num("history_requests", feed->historyRequests());
    }
    if (before != after) {
      cout << "Visible test scopes: " << after << endl;
      telemetry::Event("visible")
          .num("before", before)
          .num("after", after)
          .str("not_visible", missing);
    }
    if (feed)
      for (auto &note : feed->takeNotes()) {
        cout << note << endl;
        telemetry::Event("note").str("text", note.substr(0, 300));
      }
    if (result)
      cout << (*result ? "Text permission check passed. No message sent."
                       : "Text permission check unavailable. No message sent.")
           << endl;
    if (!valid)
      continue;
    if (r.request_id == control && r.object->get_id() == api::error::ID) {
      // A mistyped phone, code or password is recoverable: report Telegram's
      // reason and prompt again a bounded number of times.
      auto &err = static_cast<const api::error &>(*r.object);
      if (!prompt || ++loginErrors > 3)
        throw Invalid{};
      cout << "Telegram rejected the input: " << err.message_ << endl;
      prompt();
      continue;
    }
    if (r.object->get_id() != api::updateAuthorizationState::ID)
      continue;
    auto &state = static_cast<api::updateAuthorizationState &>(*r.object)
                      .authorization_state_;
    require(bool(state));
    if (closing && state->get_id() != api::authorizationStateClosing::ID &&
        state->get_id() != api::authorizationStateClosed::ID)
      continue;
    switch (state->get_id()) {
    case api::authorizationStateWaitTdlibParameters::ID:
      require(!parameters);
      parameters = true;
      manager.send(client, control,
                   api::make_object<api::setTdlibParameters>(
                       !login::production, directory, directory, key, false,
                       false, false, false, int(app), hash, "en", "Mac",
                       "macOS", "1.0"));
      login::wipe(hash.data(), hash.size());
      login::wipe(key.data(), key.size());
      break;
    case api::authorizationStateWaitPhoneNumber::ID:
#ifdef TG_TEST_WRITER
      if (unattendedStart && !foregroundTerminal()) {
        cerr << "Telegram needs an interactive login. Stop the service and "
                "run the worker once in a terminal."
             << endl;
        _exit(0); // a clean exit keeps launchd from retrying
      }
#endif
      login::help("Phone number in international format with country code, "
                  "for example +15551234567 (drop any leading 0 of the national number). "
                  "Hidden while you type. Telegram then sends a login code "
                  "to your Telegram app.");
      prompt = [&] {
        manager.send(client, control,
                     api::make_object<api::setAuthenticationPhoneNumber>(
                         login::secret(login::net("Test phone number: ",
                                                  "Phone number: ")),
                         nullptr));
      };
      prompt();
      break;
    case api::authorizationStateWaitCode::ID:
#ifdef TG_TEST_WRITER
      if (unattendedStart && !foregroundTerminal()) {
        cerr << "Telegram needs an interactive login. Stop the service and "
                "run the worker once in a terminal."
             << endl;
        _exit(0); // a clean exit keeps launchd from retrying
      }
#endif
      login::help("Login code Telegram just sent to your Telegram app (or "
                  "SMS). Hidden.");
      prompt = [&] {
        manager.send(
            client, control,
            api::make_object<api::checkAuthenticationCode>(login::secret(
                login::net("Test login code: ", "Login code: "))));
      };
      prompt();
      break;
    case api::authorizationStateWaitPassword::ID:
#ifdef TG_TEST_WRITER
      if (unattendedStart && !foregroundTerminal()) {
        cerr << "Telegram needs an interactive login. Stop the service and "
                "run the worker once in a terminal."
             << endl;
        _exit(0); // a clean exit keeps launchd from retrying
      }
#endif
      login::help("Your Telegram two-step verification password. Hidden. "
                  "A wrong entry can be retried.");
      prompt = [&] {
        manager.send(client, control,
                     api::make_object<api::checkAuthenticationPassword>(
                         login::secret(login::net("Test two-factor password: ",
                                                  "Two-factor password: "))));
      };
      prompt();
      break;
    case api::authorizationStateReady::ID:
      prompt = nullptr;
      Shutdown::install();
      cout << "Telegram authenticated. Checking expected identity." << endl;
      break;
    case api::authorizationStateClosing::ID:
      closing = true;
      break;
    case api::authorizationStateClosed::ID:
#ifdef TG_TEST_WRITER
    {
      unique_lock lock(delivery);
      pilot->closed();
    }
#endif
      _exit(restarting ? 75 : closing ? 0 : 1);
    default:
      throw Invalid{};
    }
  }
}
} // namespace
int main(int argc, char **argv) {
  // Diagnostic events (off unless the log folder exists and is ours).
  if (telemetry::open(telemetry::defaultFolder())) {
    errno = 0;
    int nice = getpriority(PRIO_PROCESS, 0);
    telemetry::Event("start")
        .str("program", argc > 0 ? std::filesystem::path(argv[0]).filename().string() : "")
        .str("mode", argc > 1 ? argv[1] : "")
        .num("pid", getpid())
        .num("uid", geteuid())
        .num("nice", errno ? 0 : nice)
        .str("built", __DATE__ " " __TIME__)
#ifdef __APPLE__
        .str("platform", "macos");
#else
        .str("platform", "linux");
#endif
  }
  // Each chat keeps its own SQLite files open; launchd's default soft limit
  // of 256 descriptors is too small for a long chat list.
  if (rlimit files{}; !getrlimit(RLIMIT_NOFILE, &files) && files.rlim_cur < 8192) {
    files.rlim_cur = std::min<rlim_t>(files.rlim_max, 8192);
    setrlimit(RLIMIT_NOFILE, &files);
  }
  string key;
  if (argc >= 5 && string_view(argv[argc - 2]) == "--owner-key") {
    key = argv[argc - 1];
    try {
      owner::Verifier check(key);
    } catch (...) {
      return 2;
    }
    argc -= 2;
  }
  // The Secure Enclave owner key needs user presence for every signature, so
  // a separate-user worker may let the operator's own UID attach the window.
  uid_t ownerUid = 0;
  if (!key.empty() && argc >= 5 &&
      string_view(argv[argc - 2]) == "--owner-uid") {
    auto uid = ipc::parseUid(argv[argc - 1]);
    if (!uid || *uid == geteuid() || !geteuid())
      return 2;
    ownerUid = *uid;
    argc -= 2;
  }
  // Production modes reuse the list paths with use_test_dc disabled.
  if (argc >= 3) {
    string_view m = argv[1];
#ifdef TG_TEST_WRITER
    if (m == "--prod-send-list") {
      login::production = pilotMainNetwork = true;
      argv[1] = const_cast<char *>("--test-dc-send-list");
    }
#else
    if (m == "--prod-list") {
      login::production = true;
      argv[1] = const_cast<char *>("--test-dc-list");
    }
#endif
  }
  uid_t allowed = 0, second = 0;
#ifndef TG_TEST_WRITER
  if (argc == 6 && string_view(argv[3]) == "--client-uids") {
    auto first = ipc::parseUid(argv[4]), other = ipc::parseUid(argv[5]);
    bool offline = string_view(argv[1]) == "--offline-replay-list";
    if ((!offline && string_view(argv[1]) != "--test-dc-list") || !first ||
        !other || *first == *other || !geteuid() ||
        (!offline && (*first == geteuid() || *other == geteuid())))
      return 2;
    allowed = *first;
    second = *other;
  }
#endif
  if (argc == 5) {
    auto uid = ipc::parseUid(argv[4]);
    if (string_view(argv[3]) != "--client-uid" || !uid || *uid == geteuid() ||
        !geteuid())
      return 2;
    allowed = *uid;
  } else if (argc != 3 && !second)
    return 2;
  string_view mode = argv[1];
#ifdef TG_TEST_WRITER
  bool fixture = mode == "--offline-send" || mode == "--offline-send-list";
  bool list = mode == "--test-dc-send-list" || mode == "--offline-send-list",
       check = false;
  if (key.empty() || (!fixture && !list && mode != "--test-dc-send") ||
      (fixture && allowed))
    return 2;
#else
  bool fixture = mode == "--offline-replay" || mode == "--offline-replay-list";
  bool list = mode == "--test-dc-list" || mode == "--offline-replay-list";
  if (!key.empty() && !list)
    return 2;
  bool check = string_view(argv[1]) == "--test-dc-check";
  if (!fixture && !check && !list && string_view(argv[1]) != "--test-dc")
    return 2;
#endif
#ifdef TG_TEST_WRITER
  bool canRunUnattended =
      login::production && !fixture &&
      roster::unattended(string(argv[2]) + ".prod" +
                         (allowed ? ".td-" + to_string(allowed) : ".td"));
#else
  bool canRunUnattended = false;
#endif
  if (!fixture && !canRunUnattended) {
    try {
      login::terminal();
    } catch (...) {
      cerr << "Test login requires a foreground terminal" << endl;
      return 2;
    }
  }
  signal(SIGPIPE, SIG_IGN);
  umask(0077);
  optional<Startup> preset;
#ifdef TG_TEST_WRITER
  // Production pilot: ask once here, then run the worker as a child process.
  // An owner chat-list change makes the child exit with 75 and the parent
  // starts a new child with the saved list and the secrets kept in memory.
  if (login::production && !fixture) {
    string dir = string(argv[2]) + ".prod" +
                 (allowed ? ".td-" + to_string(allowed) : ".td");
    try {
      preset = prepare(dir, list, allowed, key, second);
    } catch (...) {
      cerr << "Account worker stopped" << endl;
      return 1;
    }
    static pid_t child = 0;
    for (;;) {
      child = fork();
      if (child < 0)
        return 1;
      if (child == 0)
        break;
      signal(SIGINT, SIG_IGN); // the terminal delivers Control-C to the child
      signal(SIGTERM, [](int sig) {
        if (child > 0)
          kill(child, sig);
      });
      int status = 0;
      while (waitpid(child, &status, 0) < 0 && errno == EINTR) {
      }
      telemetry::Event("worker_exit")
          .num("pid", child)
          .num("code", WIFEXITED(status) ? WEXITSTATUS(status) : -1)
          .num("signal", WIFSIGNALED(status) ? WTERMSIG(status) : 0);
      if (!WIFEXITED(status) || WEXITSTATUS(status) != 75)
        return WIFEXITED(status) ? WEXITSTATUS(status) : 1;
      try {
        liveRoster = roster::load(dir);
        require(bool(liveRoster));
      } catch (...) {
        cerr << "The saved chat list could not be reloaded. Stopping." << endl;
        return 1;
      }
      vector<login::ChatInput> chats;
      for (auto &e : liveRoster->entries)
        chats.push_back({e.alias, e.peer, e.topic, e.days, 0});
      preset->config.chats = std::move(chats);
      cerr << "Restarting with " << liveRoster->entries.size() << " chat(s)."
           << endl;
      telemetry::Event("restart")
          .str("why", "chat_list_changed")
          .num("chats", liveRoster->entries.size());
    }
    signal(SIGINT, SIG_DFL);
    signal(SIGTERM, SIG_DFL);
  }
#endif
  ipc::Listener listener;
  auto fd = listener.start(argv[2], allowed != 0);
  if (fd < 0)
    return 1;
  // Downloaded media for agents, next to the socket. Files older than an
  // hour are removed by the account loop.
  if (!fixture) {
    mediaFolder.path = string(argv[2]) + ".media";
    mediaFolder.shared = allowed != 0;
    struct stat st{};
    mkdir(mediaFolder.path.c_str(), 0700);
    if (lstat(mediaFolder.path.c_str(), &st) || !S_ISDIR(st.st_mode) ||
        st.st_uid != geteuid() ||
        chmod(mediaFolder.path.c_str(), mediaFolder.shared ? 0710 : 0700))
      return 1;
  }
  ipc::Listener control;
  string signing = key;
#ifdef TG_TEST_WRITER
  if (!key.empty()) {
    rotationFile = login::production && !fixture
                       ? string(argv[2]) + ".prod" +
                             (allowed ? ".td-" + to_string(allowed) : ".td") +
                             "/owner-rotation"
                       : string(argv[2]) + ".owner-rotation";
    try {
      if (auto pub = loadRotation(rotationFile))
        signing = *pub;
    } catch (...) {
      // Never fall back to the replaced key. Exit 0 like an interactive
      // login: restarting cannot fix it, so launchd and systemd stay down.
      cerr << "The saved owner key change in " << rotationFile
           << " is invalid (made by another version, or damaged). The owner "
              "must replace the key or set up again. Stopping."
           << endl;
      return 0;
    }
  }
#endif
  if (!key.empty()) {
    auto endpoint = control.start(string(argv[2]) + ".owner", allowed != 0);
    if (endpoint < 0)
      return 1;
    if (ownerUid && !allowed)
      return 2; // A foreign owner needs the shared 0710 socket directory.
    thread(owner::server::listenOwner, endpoint, signing, ownerTime, readerResponse,
           ownerUid ? ownerUid : geteuid())
        .detach();
  }
  thread([&, fixture, check, list, allowed] {
    try {
      if (fixture)
#ifdef TG_TEST_WRITER
        pilotReplay((std::filesystem::canonical(
                         std::filesystem::path(argv[2]).parent_path()) /
                     std::filesystem::path(argv[2]).filename())
                            .string() +
                        (list ? ".list.offline.sqlite" : ".offline.sqlite"),
                    list, key);
#else
        replay(allowed ? allowed : geteuid(), list, second,
               string(argv[2]) + ".offline-owner", key);
#endif
      else
        accountLoop(string(argv[2]) + (login::production ? ".prod" : "") +
                        (allowed ? ".td-" + to_string(allowed) : ".td"),
                    check, list, allowed, key, second, std::move(preset));
    } catch (...) {
      cerr << "Account worker stopped" << endl;
      _exit(1);
    }
  }).detach();
  return acceptClients(fd, allowed ? allowed : geteuid(), second);
}
