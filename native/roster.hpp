#pragma once
#include "login.hpp"
#include <algorithm>
#include <array>
#include <iterator>
#include <cstdio>
#include <fcntl.h>
#include <optional>
#include <sstream>
#include <string>
#include <sys/stat.h>
#include <unistd.h>
#include <vector>
namespace tg::roster {
// The production pilot keeps its chat list in the worker's private state
// folder so it can change without a new folder or login. Agents cannot write
// it: the folder belongs to the worker user and is checked for 0700.
// Each entry keeps a permanent storage number so per-chat SQLite files never
// move when other entries are added or removed. Number 0 is the coordinator
// store and must stay first.
struct Entry {
  std::string alias;
  int64_t peer = 0, topic = 0, days = 0;
  unsigned file = 0;
  bool fresh = false; // storage not yet created
  // Owner-only: sends per hour the worker approves on its own (0 = off).
  unsigned autonomous = 0;
  // Owner-only, for a chat added with a starting mode: begin in "send after
  // approval" instead of read only. Applied once when its storage is new.
  bool startDirected = false;
};
// What agents may change, each Off, Ask (owner approves in the app) or
// Allowed. Only signed owner commands change these; agents never can.
enum Level : unsigned { off = 0, ask = 1, allowed = 2 };
// Appended only: the index is stored nowhere, but the order is the order
// the control panel lists them in. The action keys (edit to schedule) gate a
// kind of proposal: off refuses it, ask always waits for the owner (even in
// an autonomous chat), allowed follows the chat's sending mode. All start off.
inline constexpr const char *permissionKeys[] = {
    "chats",      // add or remove chats agents read
    "history",    // change a chat's history window
    "sending",    // turn on sending with approval (never Allowed: asks)
    "autonomous", // autonomous sending up to the owner's ceiling
    "edit",       // edit this account's own messages
    "delete",     // delete this account's own messages
    "forward",    // forward a visible message into another chat
    "schedule",   // schedule messages for later
    "join",       // join public channels and groups
    "groups",     // create new groups
};
inline constexpr size_t permissionCount = std::size(permissionKeys);
inline int permissionIndex(const std::string &key) {
  for (size_t i = 0; i < permissionCount; ++i)
    if (key == permissionKeys[i])
      return int(i);
  return -1;
}
struct Roster {
  int64_t account = 0, app = 0;
  unsigned next = 0; // never reuse a storage number
  // "Agent is admin": chat list and history Allowed; anything that lets
  // agents send (sending, autonomous) still asks the owner.
  bool agentAdmin = false;
  std::array<unsigned, permissionCount> permissions{};
  unsigned ceiling = 10; // highest autonomous sends/hour agents may set
  std::vector<Entry> entries;
  // Chats (peer, topic) the owner had hidden when they left the list. An
  // agent cannot add one back on its own, even with the chats permission
  // Allowed: that would undo the hide or a "revoke all". Only an owner add
  // (direct or an approved request) clears an entry.
  std::vector<std::pair<int64_t, int64_t>> hidden;
  static constexpr size_t hiddenLimit = 1024;
  bool wasHidden(int64_t peer, int64_t topic) const {
    return std::find(hidden.begin(), hidden.end(),
                     std::pair{peer, topic}) != hidden.end();
  }
  // The whole chat (topic 0) overlaps each of its topics, so hiding one
  // cannot be undone by adding the other.
  static bool overlaps(int64_t peer, int64_t topic, int64_t otherPeer,
                       int64_t otherTopic) {
    return peer == otherPeer &&
           (topic == otherTopic || topic == 0 || otherTopic == 0);
  }
  bool overlapsHidden(int64_t peer, int64_t topic) const {
    return std::any_of(hidden.begin(), hidden.end(), [&](auto &h) {
      return overlaps(peer, topic, h.first, h.second);
    });
  }
  void rememberHidden(int64_t peer, int64_t topic) {
    if (wasHidden(peer, topic))
      return;
    if (hidden.size() >= hiddenLimit)
      hidden.erase(hidden.begin());
    hidden.emplace_back(peer, topic);
  }
  Level level(size_t key) const {
    if (agentAdmin)
      return key >= 2 ? ask : allowed;
    return Level(std::min(permissions[key], key == 2 ? 1u : 2u));
  }
};
inline bool validAlias(const std::string &a) {
  return !a.empty() && a.size() <= 32 &&
         a.find_first_not_of("abcdefghijklmnopqrstuvwxyz0123456789-_") ==
             a.npos;
}
// Returns an error reason or nullptr.
inline const char *validate(const Roster &r) {
  if (r.account <= 0 || r.app <= 0 || r.app > INT32_MAX)
    return "invalid account or API ID";
  if (r.entries.empty() || r.entries.size() > 128)
    return "the list needs 1 to 128 entries";
  if (r.entries.front().file != 0)
    return "the first entry cannot change";
  for (size_t i = 0; i < r.entries.size(); ++i) {
    auto &e = r.entries[i];
    if (!validAlias(e.alias))
      return "invalid alias";
    // Own account = Saved Messages, read-only (the worker refuses it from
    // agents); never the first entry, which holds the coordinator store.
    if (!e.peer || e.peer == 777000 || (e.peer == r.account && i == 0))
      return "chat not allowed";
    if (e.topic < 0 || e.topic > INT32_MAX || (e.peer > 0 && e.topic))
      return "invalid topic";
    if (e.days < 0 || e.days > 3650)
      return "days must be 0 (all history) to 3650";
    if (e.file >= r.next)
      return "invalid storage number";
    for (size_t j = 0; j < i; ++j) {
      auto &o = r.entries[j];
      if (o.alias == e.alias)
        return "alias already used";
      if (o.peer == e.peer && o.topic == e.topic)
        return "chat and topic already listed";
      if (o.file == e.file)
        return "duplicate storage number";
    }
  }
  return nullptr;
}
inline std::string encode(const Roster &r) {
  std::ostringstream s;
  s << "tgk-roster-v1\n"
    << "account " << r.account << "\napp " << r.app << "\nnext " << r.next
    << "\nadmin 0\n";
  for (auto &e : r.entries)
    s << "chat " << e.alias << ' ' << e.peer << ' ' << e.topic << ' ' << e.days
      << ' ' << e.file << ' ' << (e.fresh ? 1 : 0) << "\n";
  for (auto &e : r.entries)
    if (e.autonomous)
      s << "auto " << e.alias << ' ' << e.autonomous << "\n";
  for (auto &e : r.entries)
    if (e.startDirected && e.fresh)
      s << "start " << e.alias << " directed\n";
  for (size_t i = 0; i < permissionCount; ++i)
    if (r.permissions[i])
      s << "perm " << permissionKeys[i] << ' ' << r.permissions[i] << "\n";
  if (r.agentAdmin)
    s << "agentadmin 1\n";
  if (r.ceiling != 10)
    s << "ceiling " << r.ceiling << "\n";
  for (auto &[peer, topic] : r.hidden)
    s << "hidden " << peer << ' ' << topic << "\n";
  return s.str();
}
inline std::optional<Roster> decode(const std::string &text) {
  std::istringstream s(text);
  std::string word;
  Roster r;
  int admin = -1;
  if (!std::getline(s, word) || word != "tgk-roster-v1")
    return std::nullopt;
  if (!(s >> word) || word != "account" || !(s >> r.account) || !(s >> word) ||
      word != "app" || !(s >> r.app) || !(s >> word) || word != "next" ||
      !(s >> r.next) || !(s >> word) || word != "admin" || !(s >> admin) ||
      (admin != 0 && admin != 1))
    return std::nullopt;
  // Before graded permissions, "admin 1" meant agents could change the chat
  // list and history windows; keep exactly that, nothing broader.
  if (admin == 1)
    r.permissions[0] = r.permissions[1] = allowed;
  while (s >> word) {
    if (word == "perm") {
      std::string key;
      unsigned level = 0;
      int i;
      if (!(s >> key >> level) || (i = permissionIndex(key)) < 0 ||
          level > allowed)
        return std::nullopt;
      r.permissions[size_t(i)] = level;
      continue;
    }
    if (word == "agentadmin") {
      int on = 0;
      if (!(s >> on) || on != 1)
        return std::nullopt;
      r.agentAdmin = true;
      continue;
    }
    if (word == "ceiling") {
      if (!(s >> r.ceiling) || r.ceiling > 60)
        return std::nullopt;
      continue;
    }
    if (word == "hidden") {
      int64_t peer = 0, topic = 0;
      if (!(s >> peer >> topic) || !peer || topic < 0 ||
          r.hidden.size() >= Roster::hiddenLimit || r.wasHidden(peer, topic))
        return std::nullopt;
      r.hidden.emplace_back(peer, topic);
      continue;
    }
    if (word == "start") {
      std::string alias, mode;
      if (!(s >> alias >> mode) || mode != "directed")
        return std::nullopt;
      auto it = std::find_if(r.entries.begin(), r.entries.end(),
                             [&](auto &e) { return e.alias == alias; });
      if (it == r.entries.end() || !it->fresh)
        return std::nullopt;
      it->startDirected = true;
      continue;
    }
    if (word == "auto") {
      std::string alias;
      unsigned limit = 0;
      if (!(s >> alias >> limit) || !limit || limit > 60)
        return std::nullopt;
      auto it = std::find_if(r.entries.begin(), r.entries.end(),
                             [&](auto &e) { return e.alias == alias; });
      if (it == r.entries.end() || it->autonomous)
        return std::nullopt;
      it->autonomous = limit;
      continue;
    }
    if (word != "chat")
      return std::nullopt;
    Entry e;
    int fresh = -1;
    if (!(s >> e.alias >> e.peer >> e.topic >> e.days >> e.file >> fresh) ||
        (fresh != 0 && fresh != 1))
      return std::nullopt;
    e.fresh = fresh == 1;
    r.entries.push_back(e);
  }
  if (validate(r))
    return std::nullopt;
  return r;
}
inline std::string path(const std::string &directory) {
  return directory + "/roster";
}
// Missing file returns nullopt; a present but invalid file throws.
inline std::optional<Roster> load(const std::string &directory) {
  auto file = path(directory);
  int fd = open(file.c_str(), O_RDONLY | O_CLOEXEC | O_NOFOLLOW);
  if (fd < 0) {
    if (errno == ENOENT)
      return std::nullopt;
    throw std::runtime_error("unreadable roster");
  }
  struct stat st{};
  std::string text;
  bool ok = fstat(fd, &st) == 0 && S_ISREG(st.st_mode) && st.st_nlink == 1 &&
            st.st_uid == geteuid() && (st.st_mode & 07777) == 0600 &&
            ipc::noExtendedAcl(file.c_str(), st) && st.st_size < 65536;
  if (ok) {
    text.resize(size_t(st.st_size));
    ok = read(fd, text.data(), text.size()) == ssize_t(text.size());
  }
  close(fd);
  if (!ok)
    throw std::runtime_error("unsafe roster file");
  auto r = decode(text);
  if (!r)
    throw std::runtime_error("invalid roster file");
  return r;
}
// Atomic replace: write a private temporary file, flush, then rename.
inline void save(const std::string &directory, const Roster &r) {
  if (validate(r))
    throw std::runtime_error("invalid roster");
  auto text = encode(r);
  auto tmp = path(directory) + ".tmp";
  unlink(tmp.c_str());
  int fd = open(tmp.c_str(),
                O_WRONLY | O_CREAT | O_EXCL | O_CLOEXEC | O_NOFOLLOW, 0600);
  if (fd < 0)
    throw std::runtime_error("cannot write roster");
  bool ok = write(fd, text.data(), text.size()) == ssize_t(text.size()) &&
            fsync(fd) == 0;
  ok = close(fd) == 0 && ok;
  if (!ok || rename(tmp.c_str(), path(directory).c_str()) != 0) {
    unlink(tmp.c_str());
    throw std::runtime_error("cannot write roster");
  }
  int dir = open(directory.c_str(), O_RDONLY | O_DIRECTORY | O_CLOEXEC);
  if (dir >= 0) {
    fsync(dir);
    close(dir);
  }
}
inline Roster fromInput(const login::ScopeInput &config) {
  Roster r;
  r.account = config.account;
  r.app = config.app;
  for (auto &c : config.chats)
    r.entries.push_back({c.alias, c.peer, c.topic, c.days, r.next++, true});
  return r;
}
// Owner command grammar (already signature-checked by the caller):
//   roster add ALIAS PEER TOPIC DAYS
//   roster remove ALIAS
//   roster days ALIAS DAYS
//   roster admin on|off
// Returns an error reason or nullptr; `r` changes only on success.
inline const char *apply(Roster &r, const std::string &command) {
  std::istringstream s(command);
  std::string word, op, alias, extra;
  if (!(s >> word) || word != "roster" || !(s >> op))
    return "not a roster command";
  Roster next = r;
  // Owner only: "addas MODE ..." adds like "add" with a starting mode for
  // every chat in the batch: readonly, directed, or auto-N (directed plus
  // N autonomous sends per hour). Agent tools only ever build "add".
  bool startDirected = false;
  unsigned startAuto = 0;
  if (op == "addas") {
    std::string mode;
    if (!(s >> mode))
      return "usage: roster addas readonly|directed|auto-N ALIAS PEER TOPIC DAYS ...";
    if (mode == "directed")
      startDirected = true;
    else if (mode.starts_with("auto-")) {
      auto n = mode.substr(5);
      if (n.empty() || n.size() > 2 ||
          n.find_first_not_of("0123456789") != std::string::npos ||
          (startAuto = unsigned(std::stoul(n))) < 1 || startAuto > 60)
        return "autonomous rate must be 1 to 60 per hour";
      startDirected = true;
    } else if (mode != "readonly")
      return "usage: roster addas readonly|directed|auto-N ALIAS PEER TOPIC DAYS ...";
    op = "add";
  }
  if (op == "add") {
    // One or more ALIAS PEER TOPIC DAYS groups: a multi-select in the owner
    // app is one signed change and one restart.
    size_t added = 0;
    for (Entry e; s >> e.alias; e = Entry{}) {
      if (!(s >> e.peer >> e.topic >> e.days))
        return "usage: roster add ALIAS PEER TOPIC DAYS [ALIAS PEER TOPIC DAYS "
               "...]";
      e.file = next.next++;
      e.fresh = true;
      e.startDirected = startDirected;
      e.autonomous = startAuto;
      // Reaches here only as the owner's own change: agents' adds of a
      // hidden chat go to the owner for approval (reader.cpp adminResult).
      std::erase(next.hidden, std::pair{e.peer, e.topic});
      next.entries.push_back(e);
      ++added;
    }
    if (!added)
      return "usage: roster add ALIAS PEER TOPIC DAYS [ALIAS PEER TOPIC DAYS "
             "...]";
  } else if (op == "remove") {
    if (!(s >> alias))
      return "usage: roster remove ALIAS";
    auto &v = next.entries;
    auto it = std::find_if(v.begin(), v.end(),
                           [&](auto &e) { return e.alias == alias; });
    if (it == v.end())
      return "unknown alias";
    if (it == v.begin())
      return "the first entry cannot be removed";
    v.erase(it);
  } else if (op == "days") {
    int64_t days = 0;
    if (!(s >> alias >> days))
      return "usage: roster days ALIAS DAYS";
    auto &v = next.entries;
    auto it = std::find_if(v.begin(), v.end(),
                           [&](auto &e) { return e.alias == alias; });
    if (it == v.end())
      return "unknown alias";
    it->days = days;
  } else if (op == "auto") {
    // Owner only; agent tools build it only for one chat, run on approval.
    // One or more ALIAS SENDS_PER_HOUR pairs (a bulk change is one command).
    size_t changed = 0;
    for (unsigned limit = 0; s >> alias; ++changed) {
      if (!(s >> limit) || limit > 60)
        return "usage: roster auto ALIAS SENDS_PER_HOUR [ALIAS N ...] (0-60, 0 = off)";
      auto &v = next.entries;
      auto it = std::find_if(v.begin(), v.end(),
                             [&](auto &e) { return e.alias == alias; });
      if (it == v.end())
        return "unknown alias";
      it->autonomous = limit;
    }
    if (!changed)
      return "usage: roster auto ALIAS SENDS_PER_HOUR [ALIAS N ...] (0-60, 0 = off)";
  } else if (op == "admin") {
    // Owner only: "agent is admin" (every permission Allowed).
    if (!(s >> word) || (word != "on" && word != "off"))
      return "usage: roster admin on|off";
    next.agentAdmin = word == "on";
  } else if (op == "perm") {
    std::string key;
    unsigned level = 0;
    int i;
    if (!(s >> key >> level) || (i = permissionIndex(key)) < 0 ||
        level > allowed)
      return "usage: roster perm chats|history|sending|autonomous|edit|"
             "delete|forward|schedule|join|groups 0|1|2";
    next.permissions[size_t(i)] = level;
  } else if (op == "ceiling") {
    unsigned n = 0;
    if (!(s >> n) || n > 60)
      return "usage: roster ceiling SENDS_PER_HOUR (0-60)";
    next.ceiling = n;
  } else
    return "unknown roster command";
  if (s >> extra)
    return "unexpected extra words";
  if (auto why = validate(next))
    return why;
  r = std::move(next);
  return nullptr;
}
// Optional saved credentials so restarts, updates and the background
// service need no typing. Same folder and checks as the roster: owned by the
// worker user, 0600, single link, no ACLs. Your own user and agents cannot
// read it; root and the worker user can.
struct Secrets {
  std::string hash, key;
};
inline std::string secretsPath(const std::string &directory) {
  return directory + "/secrets";
}
inline bool hexOf(const std::string &v, size_t n) {
  return v.size() == n &&
         v.find_first_not_of("0123456789abcdef") == std::string::npos;
}
inline std::optional<Secrets> loadSecrets(const std::string &directory) {
  auto file = secretsPath(directory);
  int fd = open(file.c_str(), O_RDONLY | O_CLOEXEC | O_NOFOLLOW);
  if (fd < 0)
    return std::nullopt;
  struct stat st{};
  std::string text;
  bool ok = fstat(fd, &st) == 0 && S_ISREG(st.st_mode) && st.st_nlink == 1 &&
            st.st_uid == geteuid() && (st.st_mode & 07777) == 0600 &&
            ipc::noExtendedAcl(file.c_str(), st) && st.st_size < 1024;
  if (ok) {
    text.resize(size_t(st.st_size));
    ok = read(fd, text.data(), text.size()) == ssize_t(text.size());
  }
  close(fd);
  std::istringstream s(text);
  std::string magic, word;
  Secrets out;
  if (!ok || !std::getline(s, magic) || magic != "tgk-secrets-v1" ||
      !(s >> word) || word != "hash" || !(s >> out.hash) || !(s >> word) ||
      word != "key" || !(s >> out.key) || !hexOf(out.hash, 32) ||
      !hexOf(out.key, 64))
    throw std::runtime_error("unsafe or invalid secrets file");
  login::wipe(text.data(), text.size());
  return out;
}
inline void saveSecrets(const std::string &directory, const Secrets &v) {
  if (!hexOf(v.hash, 32) || !hexOf(v.key, 64))
    throw std::runtime_error("invalid secrets");
  auto text = "tgk-secrets-v1\nhash " + v.hash + "\nkey " + v.key + "\n";
  auto tmp = secretsPath(directory) + ".tmp";
  unlink(tmp.c_str());
  int fd = open(tmp.c_str(),
                O_WRONLY | O_CREAT | O_EXCL | O_CLOEXEC | O_NOFOLLOW, 0600);
  if (fd < 0)
    throw std::runtime_error("cannot write secrets");
  bool ok = write(fd, text.data(), text.size()) == ssize_t(text.size()) &&
            fsync(fd) == 0;
  ok = close(fd) == 0 && ok;
  login::wipe(text.data(), text.size());
  if (!ok || rename(tmp.c_str(), secretsPath(directory).c_str()) != 0) {
    unlink(tmp.c_str());
    throw std::runtime_error("cannot write secrets");
  }
}
// True when a saved list and saved secrets allow a start with no terminal.
inline bool unattended(const std::string &directory) {
  try {
    return load(directory) && loadSecrets(directory);
  } catch (...) {
    return false;
  }
}
} // namespace tg::roster
