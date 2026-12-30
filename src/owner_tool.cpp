// tgk-owner: the owner's terminal tool on Linux (the macOS Control Panel
// equivalent). It talks to the worker's owner socket (SOCKET.owner) with the
// same protocol as admin/Services/PersistentOwner.swift and signs every change
// with `ssh-keygen -Y sign`, normally using a FIDO2 security key, so each
// change needs a physical touch.
//
// Usage:
//   tgk-owner [--socket S] [--key K] [--service-uid U] COMMAND
//     status                 chats, pending actions and agent requests
//     review                 go through pending actions and requests
//     approve ID | reject ID pending action in the selected chat
//     request approve|reject REQUEST_ID
//     do WORDS...            any owner command, e.g. do roster perm chats 1
//     json WORDS...          same, printing the worker's JSON reply
//     mode ALIAS readonly|approval|autonomous [PER_HOUR]
//                            what agents can do in a chat (as the app does)
//     telegram-chats         your Telegram chats, to add with
//                            do roster addas MODE ALIAS CHAT_ID TOPIC DAYS
//     rotate NEW_KEY [--uv|--weak]  replace the owner key (proof by the
//                            new key); --uv if enrolled with --uv
//     sticker ID FILE        save the picture of waiting sticker action ID
//                            to FILE: its emoji label can hide any picture
//   tgk-owner enroll KEY [--uv | --software]   create a key, print pin
//   tgk-owner pin KEY.pub [--uv|--weak]        print the pin of a key
//     (an ordinary SSH key needs --weak: it removes the touch requirement)
// Defaults: --socket and --key from TGK_SOCKET and TGK_OWNER_KEY,
// --service-uid from TGK_WORKER_UID or the tgk user.
// Connections and changes are logged to the system log as "tgk-owner"
// (journalctl -t tgk-owner): verbs, outcomes and times, never content.
//
// Test fixture interface, built only into owner_tool_fixture (same as
// tests/persistent.swift):
//   tgk-owner COMMAND [--then COMMAND] --attach-pilot SOCKET KEY [UID]
//   tgk-owner enroll KEY        (software key in fixture builds)
//   tgk-owner rotate-proof KEY
#include "access.hpp"
#include "digest.hpp"
#include "worker_peer.hpp"
#include "owner_key.hpp"
#include "review_text.hpp"
#include <csignal>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <iostream>
#include <optional>
#include <pwd.h>
#include <simdjson.h>
#include <spawn.h>
#include <sstream>
#include <string>
#include <sys/socket.h>
#include <sys/stat.h>
#include <sys/wait.h>
#include <syslog.h>
#include <chrono>
#include <fcntl.h>
#include <unistd.h>
#include <vector>
extern char **environ;
using namespace std;
namespace {
struct Failure : runtime_error {
  using runtime_error::runtime_error;
};
void need(bool ok, const char *why) {
  if (!ok)
    throw Failure(why);
}

// Diagnostics in the system log, as the Control Panel's unified-log
// entries on macOS: the command's verb, outcome and time, never content.
// Test fixture builds log nothing.
void note(int priority, const string &message) {
#ifndef TG_OWNER_FIXTURE
  static bool opened = (openlog("tgk-owner", LOG_PID, LOG_USER), true);
  (void)opened;
  syslog(priority, "%s", tg::reviewText(message).c_str());
#else
  (void)priority;
  (void)message;
#endif
}
// The verb of a command, as OwnerChannel.swift commandVerb: the first word
// and a short non-numeric second word ("pilot submit", "roster auto").
string commandVerb(const string &command) {
  auto first = command.substr(0, command.find(' '));
  if (first.size() == command.size())
    return first;
  auto rest = command.substr(first.size() + 1);
  auto second = rest.substr(0, rest.find(' '));
  bool numeric = !second.empty() &&
                 second.find_first_not_of("0123456789") == string::npos;
  return second.size() <= 16 && !numeric ? first + " " + second : first;
}

// --- keys and signing through ssh-keygen ------------------------------------
const char *sshKeygen() {
  for (auto p : {"/usr/bin/ssh-keygen", "/usr/local/bin/ssh-keygen"})
    if (!access(p, X_OK))
      return p;
  throw Failure("ssh-keygen not found (install openssh-client)");
}
int runProgram(vector<string> args, bool quiet = false) {
  vector<char *> argv;
  for (auto &a : args)
    argv.push_back(a.data());
  argv.push_back(nullptr);
  // A minimal environment: security-key middleware, agent and prompts only.
  vector<string> keep;
  for (auto name : {"HOME", "TERM", "SSH_AUTH_SOCK", "SSH_SK_PROVIDER",
                    "SSH_ASKPASS", "SSH_ASKPASS_REQUIRE", "DISPLAY",
                    "WAYLAND_DISPLAY", "XDG_RUNTIME_DIR"})
    if (auto v = getenv(name))
      keep.push_back(string(name) + "=" + v);
  keep.push_back("PATH=/usr/bin:/bin");
  vector<char *> env;
  for (auto &e : keep)
    env.push_back(e.data());
  env.push_back(nullptr);
  posix_spawn_file_actions_t actions;
  posix_spawn_file_actions_init(&actions);
  if (quiet)
    posix_spawn_file_actions_addopen(&actions, 1, "/dev/null", O_WRONLY, 0);
  pid_t pid;
  int rc = posix_spawn(&pid, argv[0], &actions, nullptr, argv.data(),
                       env.data());
  posix_spawn_file_actions_destroy(&actions);
  need(rc == 0, "cannot start ssh-keygen");
  int status = 0;
  while (waitpid(pid, &status, 0) < 0 && errno == EINTR) {
  }
  return WIFEXITED(status) ? WEXITSTATUS(status) : 1;
}
string readFile(const string &path, size_t limit = 1 << 20) {
  ifstream in(path, ios::binary);
  need(bool(in), "cannot read file");
  stringstream s;
  s << in.rdbuf();
  auto v = s.str();
  need(v.size() <= limit, "file too large");
  return v;
}
string base64Decode(string_view in) {
  auto value = [](char c) -> int {
    if (c >= 'A' && c <= 'Z')
      return c - 'A';
    if (c >= 'a' && c <= 'z')
      return c - 'a' + 26;
    if (c >= '0' && c <= '9')
      return c - '0' + 52;
    return c == '+' ? 62 : c == '/' ? 63 : -1;
  };
  string out;
  int bits = 0, buffer = 0;
  for (char c : in) {
    if (c == '=' || c == '\n' || c == '\r' || c == ' ')
      continue;
    int v = value(c);
    need(v >= 0, "invalid base64");
    buffer = buffer << 6 | v;
    bits += 6;
    if (bits >= 8) {
      bits -= 8;
      out.push_back(char((buffer >> bits) & 0xff));
    }
  }
  return out;
}
// The same checks as PersistentOwner.keyFile in the macOS app: an absolute
// path whose parent is a real folder owned by us with mode 0700 and no extra
// ACL, and a regular file owned by us, mode 0600, one link, no extra ACL,
// 1 to 4096 bytes. A public key file (for signing through ssh-agent) may be
// 0644. With `creating`, the file must not exist yet.
void checkKeyFile(const string &path, bool creating = false) {
  auto slash = path.rfind('/');
  need(path.starts_with("/") && path.find('\0') == path.npos &&
           slash != path.npos,
       "owner key path must be absolute");
  auto name = path.substr(slash + 1), parent = path.substr(0, slash);
  need(!name.empty() && name != "." && name != ".." && !parent.empty() &&
           !parent.ends_with("/"),
       "invalid owner key path");
  int dir = open(parent.c_str(), O_RDONLY | O_DIRECTORY | O_NOFOLLOW | O_CLOEXEC);
  need(dir >= 0, "owner key folder must be a real folder, not a link");
  struct stat st{};
  bool ok = !fstat(dir, &st) && st.st_uid == geteuid() &&
            (st.st_mode & 07777) == 0700 &&
            ipc::noExtendedAcl(parent.c_str(), st);
  if (ok && creating) {
    ok = fstatat(dir, name.c_str(), &st, AT_SYMLINK_NOFOLLOW) != 0 &&
         errno == ENOENT;
    close(dir);
    need(ok, "owner key folder must be yours with mode 0700, and the key "
             "file must not exist yet");
    return;
  }
  int fd = ok ? openat(dir, name.c_str(),
                       O_RDONLY | O_NOFOLLOW | O_CLOEXEC | O_NONBLOCK)
              : -1;
  close(dir);
  bool pub = name.ends_with(".pub");
  ok = fd >= 0 && !fstat(fd, &st) && S_ISREG(st.st_mode) &&
       st.st_uid == geteuid() && st.st_nlink == 1 &&
       ((st.st_mode & 07777) == 0600 ||
        (pub && (st.st_mode & 07777) == 0644)) &&
       ipc::noExtendedAcl(path.c_str(), st) && st.st_size >= 1 &&
       st.st_size <= 4096;
  if (fd >= 0)
    close(fd);
  need(ok, "owner key must be yours, mode 0600, in a folder with mode 0700, "
           "with no links or extra ACLs");
}
// How a key is pinned: a security key (touch), one that also needs its PIN
// or fingerprint, or an ordinary key accepted only on explicit request.
enum class KeyKind { security, uv, weak };
KeyKind keyOption(const string &option) {
  if (option.empty())
    return KeyKind::security;
  if (option == "--uv")
    return KeyKind::uv;
  if (option == "--weak")
    return KeyKind::weak;
  throw Failure("unknown key option (use --uv or --weak)");
}
const char *weakWarning =
    "WARNING: this owner key needs no touch. Any program running as you can "
    "sign approvals with it, and so can anything that reaches it through SSH "
    "agent forwarding. Use it only if it lives on another machine and is "
    "never forwarded.";
// The pin the worker is installed with, from an OpenSSH public key file.
string pinOf(const string &pubPath, KeyKind kind) {
  istringstream in(readFile(pubPath, 16384));
  string type, b64;
  in >> type >> b64;
  auto blob = base64Decode(b64);
  bool security = type.starts_with("sk-");
  if (security)
    need(kind != KeyKind::weak, "a security key cannot be pinned as weak");
  else
    need(kind == KeyKind::weak,
         "not a security key: tgk accepts it only with --weak, which removes "
         "the touch that keeps agents from approving");
  if (kind == KeyKind::weak)
    cerr << weakWarning << "\n";
  string pin = (security ? (kind == KeyKind::uv ? "uv-" : "") : "weak-") +
               owner::ssh::hex(blob);
  // Parse it the way the worker will.
  owner::ssh::Key check(pin);
  return pin;
}
class TempDir {
public:
  string path;
  TempDir() {
    // The per-user runtime folder if it really is ours, else /tmp
    // (mkdtemp makes the folder 0700 either way).
    auto base = getenv("XDG_RUNTIME_DIR");
    struct stat st{};
    bool own = base && *base == '/' && !lstat(base, &st) && S_ISDIR(st.st_mode) &&
               st.st_uid == geteuid() && (st.st_mode & 077) == 0;
    string t = string(own ? base : "/tmp") + "/tgk-owner-XXXXXX";
    need(mkdtemp(t.data()) != nullptr, "cannot create a private folder");
    path = t;
  }
  ~TempDir() {
    error_code ignored;
    filesystem::remove_all(path, ignored);
  }
};
// Sign with ssh-keygen; returns the hex of the binary sshsig blob.
string signMessage(const string &key, const string &message) {
  checkKeyFile(key);
  TempDir dir;
  auto file = dir.path + "/message";
  {
    ofstream out(file, ios::binary);
    out << message;
    need(bool(out), "cannot write message");
  }
  // Signing a file keeps stdin for a PIN prompt when there is no terminal.
  int rc = runProgram({sshKeygen(), "-Y", "sign", "-q", "-f", key, "-n",
                       string(owner::sshNamespace), file});
  need(rc == 0, "signing failed (was the security key touched?)");
  string armored = readFile(file + ".sig", 65536), body;
  istringstream lines(armored);
  for (string l; getline(lines, l);)
    if (!l.starts_with("-----"))
      body += l;
  return owner::ssh::hex(base64Decode(body));
}

// --- owner socket ------------------------------------------------------------
class Channel {
  int fd = -1;
  string socketPath, key, nonce;
  uid_t service;
  std::chrono::steady_clock::time_point nonceTime;
  bool announced = false;
  void sendFrame(string v) {
    need(!v.empty() && v.size() <= 65536, "request too large");
    need(ipc::sendFrame(fd, v, 65536), "worker disconnected");
  }
  string receive() {
    auto f = ipc::frame(fd, 2097152);
    need(bool(f), "worker disconnected");
    return *f;
  }
  string signature(const string &command) {
    return signMessage(key, owner::payload(nonce, command));
  }

public:
  void open() {
    if (fd >= 0)
      close(fd);
    auto endpoint = socketPath + ".owner";
    auto addr = ipc::address(endpoint);
    need(socketPath.starts_with("/") && addr.has_value(), "invalid socket path");
    fd = socket(AF_UNIX, SOCK_STREAM | SOCK_CLOEXEC, 0);
    timeval timeout{65, 0};
    need(fd >= 0 &&
             !setsockopt(fd, SOL_SOCKET, SO_RCVTIMEO, &timeout, sizeof timeout) &&
             !setsockopt(fd, SOL_SOCKET, SO_SNDTIMEO, &timeout, sizeof timeout),
         "socket unavailable");
    // The worker is identified by its UID: only it can create this socket.
    if (ipc::connectWorker(fd, *addr, service, {}) != ipc::Connection::ready) {
      note(LOG_ERR, "connect failed: cannot reach the worker");
      throw Failure("cannot reach the worker (check the socket and --service-uid)");
    }
    try {
      nonce = receive();
      sendFrame(signature("open"));
    } catch (const exception &e) {
      note(LOG_ERR, string("connect failed: ") + e.what());
      throw;
    }
    announced = false; // logged once the worker answers (as the app does)
    // "open" used that nonce and the worker sends the next one with its
    // first reply, so the next signed command must fetch it first.
    nonceTime = {};
  }
  // A query, reopening the session once if the worker closed it (idle).
  string retrying(const string &frame) {
    try {
      return exchange(frame);
    } catch (const Failure &) {
      open();
      return exchange(frame);
    }
  }
  // The worker's nonce is single-use and expires 60 s after it was sent;
  // the Control Panel keeps it fresh by listing every second. Before
  // signing, fetch a new one if it is more than 30 s old (a slow read or
  // touch), reconnecting if the idle session was closed.
  void freshNonce() {
    if (std::chrono::steady_clock::now() - nonceTime > std::chrono::seconds(30))
      retrying("list");
  }
  string exchange(const string &frame) {
    sendFrame(frame);
    auto reply = receive();
    simdjson::dom::parser parser;
    auto doc = parser.parse(reply);
    string_view next;
    need(!doc["nonce"].get(next), "invalid reply");
    nonce = string(next);
    if (!announced) {
      announced = true;
      note(LOG_NOTICE, "connected to the worker");
    }
    nonceTime = std::chrono::steady_clock::now();
    return reply;
  }

  Channel(string path, string keyPath, uid_t worker)
      : socketPath(std::move(path)), key(std::move(keyPath)), service(worker) {
    open();
  }
  ~Channel() {
    if (fd >= 0)
      close(fd);
  }
  string request(const string &command) {
    auto verb = commandVerb(command);
    auto start = std::chrono::steady_clock::now();
    // Read-only queries inside the signed session; changes are signed.
    bool polling = command == "list" || command == "directory" ||
                   command.starts_with("select ") ||
                   command.starts_with("preview ") ||
                   command.starts_with("details ") ||
                   command.starts_with("sticker ");
    string reply;
    try {
      if (polling) {
        reply = retrying(command);
      } else {
        freshNonce();
        reply = exchange(signature(command) + ":" + command);
      }
    } catch (const exception &e) {
      note(LOG_ERR, "command " + verb + " failed: " + e.what());
      throw;
    }
    auto ms = std::chrono::duration_cast<std::chrono::milliseconds>(
                  std::chrono::steady_clock::now() - start)
                  .count();
    simdjson::dom::parser parser;
    auto doc = parser.parse(reply);
    bool ok = false;
    bool accepted = !doc["accepted"].get(ok) && ok;
    string_view error;
    if (doc["error"].get(error))
      error = {};
    if (!polling || !accepted || ms > 1000)
      note(LOG_NOTICE, "command " + verb + " accepted=" +
                           (accepted ? "true" : "false") +
                           " ms=" + to_string(ms) + " error=" + string(error));
    return reply;
  }
};

// --- display -----------------------------------------------------------------
using simdjson::dom::element;
// Every string from the worker passes through reviewText before printing.
// A field shown on one line also escapes line breaks, so text from Telegram
// or an agent cannot start a line that looks like the tool's own output.
string text(element e, string_view field) {
  string_view v;
  if (e[field].get(v))
    return "";
  string out = tg::reviewText(v), flat;
  for (char c : out)
    flat += c == '\n' ? string("\\u{000A}") : string(1, c);
  return flat;
}
// Multi-line text (a message, the message it acts on, a request's reason):
// every continuation line starts with "| " under the label, so nothing in
// it can pass for a separate item.
string block(element e, string_view field, const string &indent) {
  string_view v;
  if (e[field].get(v))
    return "";
  string out;
  for (char c : tg::reviewText(v))
    out += c == '\n' ? "\n" + indent + "| " : string(1, c);
  return out;
}
bool has(element e, string_view field) {
  string_view v;
  return !e[field].get(v);
}
int64_t number(element e, string_view field, int64_t fallback = 0) {
  int64_t v;
  if (!e[field].get(v))
    return v;
  uint64_t u;
  if (!e[field].get(u))
    return int64_t(u);
  return fallback;
}
bool flag(element e, string_view field) {
  bool v = false;
  return !e[field].get(v) && v;
}
void printChats(element snap) {
  simdjson::dom::array chats;
  if (snap["reader"].get(chats))
    return;
  cout << "Chats:\n";
  for (auto c : chats) {
    cout << "  " << text(c, "alias") << "  " << text(c, "title") << "  mode "
         << text(c, "mode");
    if (auto n = number(c, "auto"))
      cout << " (autonomous " << n << "/h)";
    if (auto n = number(c, "pending"))
      cout << "  pending " << n;
    cout << "  [id " << text(c, "id") << "]\n";
  }
}
// What the operation does to an existing message, as the app labels it.
string contextLabel(element i) {
  auto op = text(i, "operation");
  if (op == "react")
    return "Reacting to";
  if (op == "edit")
    return "Current text";
  if (op == "delete")
    return "Message to delete";
  if (op == "forward")
    return "Forwarding from " +
           (has(i, "sourceChat") ? text(i, "sourceChat") : "another chat");
  return "Replying to";
}
bool hasTarget(element i) {
  auto op = text(i, "operation");
  return op == "reply" || op == "react" || op == "edit" || op == "delete" ||
         op == "forward";
}
void printItem(element i) {
  cout << "  #" << text(i, "id") << "  " << text(i, "operation") << " in "
       << text(i, "peer") << "  stage " << text(i, "stage") << "  expires in "
       << number(i, "remaining") << "s\n";
  if (hasTarget(i))
    cout << "    " << contextLabel(i) << ": "
         << (has(i, "replyContext")
                 ? (text(i, "replyContext").empty()
                        ? "(media without text)"
                        : block(i, "replyContext", "      "))
                 : "ORIGINAL UNAVAILABLE")
         << "\n";
  if (auto when = number(i, "scheduleAt"))
    cout << "    scheduled: unix time " << when << "\n";
  if (has(i, "sticker"))
    cout << "    sticker: " << text(i, "sticker")
         << " (the label can hide any picture; see it with: tgk-owner sticker "
         << text(i, "id") << " FILE)\n";
  if (has(i, "fileName"))
    cout << "    file: " << text(i, "fileName") << ", " << number(i, "byteCount")
         << " bytes, " << text(i, "media") << ", sha256 " << text(i, "digest")
         << "\n    first bytes: " << text(i, "prefixHex") << "\n";
  if (auto f = text(i, "format"); !f.empty())
    cout << "    format: " << f << "\n";
  if (auto t = text(i, "target"); !t.empty() && t != "0")
    cout << "    target message: " << t << "\n";
  cout << "    " << (text(i, "operation") == "edit" ? "new text" : "text")
       << ": " << block(i, "text", "      ") << "\n";
}
void printItems(element snap) {
  simdjson::dom::array items;
  if (snap["items"].get(items) || items.size() == 0)
    return;
  cout << "Pending actions in the selected chat:\n";
  for (auto i : items)
    printItem(i);
}
// The worker lists only requests waiting for the owner.
bool waiting(element r) { return text(r, "state") == "waiting_for_owner"; }
void printRequest(element r);
void printRequests(element snap) {
  simdjson::dom::array requests;
  if (snap["requests"].get(requests))
    return;
  bool any = false;
  for (auto r : requests) {
    if (!waiting(r))
      continue;
    if (!any)
      cout << "Agent requests:\n";
    any = true;
    printRequest(r);
  }
}
void printRequest(element r) {
  cout << "  " << text(r, "request_id") << "  " << text(r, "setting") << " "
       << text(r, "chat") << " = " << text(r, "value");
  if (auto m = text(r, "mode"); !m.empty())
    cout << " (" << m
         << (number(r, "per_hour") ? ", " + to_string(number(r, "per_hour")) + "/h" : "")
         << ")";
  if (auto t = text(r, "title"); !t.empty())
    cout << " [" << t << "]";
  cout << "\n";
  // create_group: every user the group would add (the Control Panel's
  // member list). Approving signs this request's digest, members included.
  simdjson::dom::array members;
  if (text(r, "setting") == "create_group" && !r["members"].get(members))
    for (auto m : members)
      cout << "    member " << text(m, "id") << "  "
           << (has(m, "name") ? text(m, "name") : "Unknown user") << "\n";
  cout << "    reason: " << block(r, "reason", "      ") << "\n";
}
void printStatus(const string &reply) {
  simdjson::dom::parser parser;
  element snap = parser.parse(reply);
  if (flag(snap, "stopped"))
    cout << "STOPPED: agents cannot send.\n";
  if (auto e = text(snap, "error"); !e.empty())
    cout << "Refused: " << e << "\n";
  printChats(snap);
  printItems(snap);
  printRequests(snap);
}
bool accepted(const string &reply) {
  simdjson::dom::parser parser;
  bool ok = false;
  return !parser.parse(reply)["accepted"].get(ok) && ok;
}

// --- commands ----------------------------------------------------------------
string joinWords(const vector<string> &w, size_t from) {
  string s;
  for (size_t i = from; i < w.size(); ++i)
    s += (s.empty() ? "" : " ") + w[i];
  return s;
}
bool confirm(const string &question) {
  cout << question << " [y/N] " << flush;
  string answer;
  getline(cin, answer);
  return answer == "y" || answer == "yes";
}
// Pilot and offline workers take "pilot "/"offline " commands; the
// simulation takes bare ones, as the Control Panel's simulation view sends.
bool isPilot(element snap) {
  string_view p;
  return !snap["pilot"].get(p);
}
string pilotPrefix(element snap) {
  string_view p;
  if (snap["pilot"].get(p))
    return "";
  return p == "offline" ? "offline " : "pilot ";
}
// Whether the selected chat sends after one approval ("directed").
bool directed(element snap) {
  string_view mode;
  return !snap["pilotMode"].get(mode) && mode == "directed";
}
string rejectCommand(element snap, const string &id) {
  return pilotPrefix(snap) + "reject " + id;
}
// Print a reply and turn "accepted" into the exit status.
int report(const string &reply) {
  printStatus(reply);
  return accepted(reply) ? 0 : 1;
}
// The selected chat's entry in the chat list.
optional<element> selectedScope(element snap) {
  string_view id;
  simdjson::dom::array chats;
  if (snap["selected"].get(id) || snap["reader"].get(chats))
    return nullopt;
  for (auto c : chats) {
    string_view cid;
    if (!c["id"].get(cid) && cid == id)
      return c;
  }
  return nullopt;
}
// Same conditions under which the Control Panel enables Approve
// (SettingsAppView ApprovalCard.usable); empty if it may be approved.
string notApprovable(element snap, element item) {
  if (!isPilot(snap)) // the simulation has no chat list to check against
    return "";
  auto scope = selectedScope(snap);
  if (!scope)
    return "its chat is not selected";
  string_view mode;
  if (!directed(snap) &&
      (snap["pilotMode"].get(mode) || mode != "confirmed"))
    return "the chat is read only";
  if (flag(snap, "stopped"))
    return "sending is stopped";
  bool visible = false;
  if ((*scope)["visible"].get(visible) || !visible)
    return "the chat is hidden";
  if (text(*scope, "peer") != text(item, "peer"))
    return "the chat changed";
  int64_t topic;
  if (item["topic"].get(topic) || to_string(topic) != text(*scope, "topic"))
    return "the topic changed";
  if (hasTarget(item) && !has(item, "replyContext"))
    return "the message it acts on is unavailable";
  return "";
}
// approve: the same command the Control Panel sends for the shown item.
string approveCommand(element snap, element item) {
  string_view stage;
  if (item["stage"].get(stage))
    stage = {};
  // The simulation takes the bare stage (ProposalView); pilots add "file".
  return pilotPrefix(snap) + (directed(snap) ? string("submit") : string(stage)) +
         (isPilot(snap) && has(item, "fileName") ? "file" : "") + " " +
         text(item, "id");
}
// Approve one waiting agent request as the Control Panel does: sending
// modes are the owner's own policy change, made first; the worker applies
// everything else on approval. The digest binds what was shown: `shown` is
// the digest of the request as printed, and a request that changed since
// (for example a new request with the same ID after a worker restart) is
// refused rather than signed unseen.
string approveRequest(Channel &ch, const string &id, const string &shown) {
  simdjson::dom::parser parser;
  element snap = parser.parse(ch.request("list"));
  simdjson::dom::array requests;
  need(!snap["requests"].get(requests), "no requests");
  for (auto r : requests) {
    if (text(r, "request_id") != id || !waiting(r))
      continue;
    string chat = text(r, "chat"), digest = text(r, "digest"),
           mode = text(r, "mode");
    need(digest == shown,
         "the request changed since it was shown; review it again");
    if (!flag(r, "applied_by_worker") && text(r, "setting") == "sending") {
      simdjson::dom::array chats;
      need(!snap["reader"].get(chats), "no chat list");
      string entry;
      int64_t autonomous = 0;
      for (auto c : chats)
        if (text(c, "alias") == chat) {
          entry = text(c, "id");
          autonomous = number(c, "auto");
        }
      need(!entry.empty(), "the request's chat is gone");
      simdjson::dom::parser p2;
      element sel = p2.parse(ch.request("select " + entry));
      string policy = text(sel, "policyId"), current = text(sel, "pilotMode"),
             prefix = pilotPrefix(sel);
      need(!policy.empty() && !current.empty(), "no policy for that chat");
      auto run = [&](const string &c) {
        need(accepted(ch.request(c)), "the worker refused the change");
      };
      if (mode == "off") {
        if (autonomous > 0)
          run("roster auto " + chat + " 0");
        if (current != "readonly")
          run(prefix + "policy readonly " + policy);
      } else if (mode == "approval") {
        if (current != "directed")
          run(prefix + "policy directed " + policy);
      } else if (mode == "autonomous") {
        if (current != "directed")
          run(prefix + "policy directed " + policy);
        run("roster auto " + chat + " " + to_string(number(r, "per_hour")));
      } else {
        throw Failure("unknown sending mode in request");
      }
    }
    return ch.request("request approve " + id +
                      (digest.empty() ? "" : " " + digest));
  }
  throw Failure("no such waiting request");
}
// Ask approve, then reject; returns what happened, for the transcript.
string decide(Channel &ch, const string &yes, const string &no,
              const string &blocked = "") {
  if (!blocked.empty())
    cout << "cannot be approved (" << blocked << "). ";
  if (blocked.empty() && confirm("approve?"))
    return accepted(ch.request(yes)) ? "approved\n" : "refused\n";
  if (confirm("reject it?"))
    return accepted(ch.request(no)) ? "rejected\n" : "refused\n";
  return "";
}
void reviewActions(Channel &ch, const string &list) {
  simdjson::dom::parser parser;
  element snap = parser.parse(list);
  // A pilot worker lists pending actions per selected chat; the simulation
  // lists them all in this snapshot (an empty id).
  vector<string> chatIds;
  simdjson::dom::array chats;
  if (!snap["reader"].get(chats)) {
    for (auto c : chats)
      if (number(c, "pending"))
        chatIds.push_back(text(c, "id"));
  } else {
    chatIds.push_back("");
  }
  for (auto &chat : chatIds) {
    auto reply = chat.empty() ? list : ch.request("select " + chat);
    simdjson::dom::parser p2;
    element s2 = p2.parse(reply);
    simdjson::dom::array items;
    if (s2["items"].get(items))
      continue;
    struct Todo {
      string id, yes, no, blocked;
    };
    vector<Todo> todo;
    for (auto i : items) {
      printItem(i);
      auto id = text(i, "id");
      todo.push_back({id, approveCommand(s2, i), rejectCommand(s2, id),
                      notApprovable(s2, i)});
    }
    for (auto &t : todo) {
      cout << "Action " << t.id << ": ";
      cout << decide(ch, t.yes, t.no, t.blocked);
    }
  }
}
void reviewRequests(Channel &ch, const string &list) {
  simdjson::dom::parser parser;
  element snap = parser.parse(list);
  simdjson::dom::array requests;
  if (snap["requests"].get(requests))
    return;
  printRequests(snap);
  vector<pair<string, string>> shown; // request ID, digest as printed
  for (auto r : requests)
    if (waiting(r))
      shown.push_back({text(r, "request_id"), text(r, "digest")});
  for (auto &[id, digest] : shown) {
    cout << "Request " << id << ": ";
    if (confirm("approve?"))
      cout << (accepted(approveRequest(ch, id, digest)) ? "approved\n"
                                                         : "refused\n");
    else if (confirm("reject it?"))
      cout << (accepted(ch.request("request reject " + id)) ? "rejected\n"
                                                             : "refused\n");
  }
}
// The image of a waiting sticker action, written to a new private file
// (the Control Panel shows it on the approval card).
int saveSticker(Channel &ch, const string &id, const string &path) {
  simdjson::dom::parser parser;
  element answer;
  need(!parser.parse(ch.request("sticker " + id))["stickerImage"].get(answer),
       "no sticker image in the reply");
  string_view data;
  if (answer["data"].get(data) || data.empty()) {
    cerr << "Sticker image unavailable ("
         << (has(answer, "error") ? text(answer, "error") : "no data")
         << "): check the sticker another way before approving.\n";
    return 1;
  }
  auto bytes = base64Decode(data);
  int fd = ::open(path.c_str(), O_WRONLY | O_CREAT | O_EXCL | O_CLOEXEC, 0600);
  need(fd >= 0, "cannot create the file (it must not exist yet)");
  bool ok = ::write(fd, bytes.data(), bytes.size()) == ssize_t(bytes.size());
  ok = close(fd) == 0 && ok;
  if (!ok)
    unlink(path.c_str()); // ours: O_EXCL created it
  need(ok, "cannot write the file");
  cout << "Saved " << bytes.size() << " bytes ("
       << (has(answer, "mime") ? text(answer, "mime") : "image") << ") to "
       << tg::reviewText(path) << "\n";
  return 0;
}
int review(Channel &ch) {
  auto list = ch.request("list");
  reviewActions(ch, list);
  reviewRequests(ch, list);
  return 0;
}
int enroll(const string &path, const string &option) {
#ifdef TG_OWNER_FIXTURE
  (void)option;
  auto kind = KeyKind::weak; // tests use software keys
#else
  auto kind = option == "--software" ? KeyKind::weak : keyOption(option);
  need(option != "--weak", "unknown enroll option (use --uv or --software)");
#endif
  checkKeyFile(path, true);
  vector<string> args{sshKeygen(), "-q", "-f", path, "-C", "tgk owner"};
  if (kind == KeyKind::weak) {
    args.insert(args.end(), {"-t", "ed25519"});
#ifdef TG_OWNER_FIXTURE
    args.insert(args.end(), {"-N", ""});
#endif
  } else {
    args.insert(args.end(), {"-t", "ecdsa-sk", "-N", ""});
    if (kind == KeyKind::uv)
      args.insert(args.end(), {"-O", "verify-required"});
    cerr << "Touch your security key when it blinks.\n";
  }
  need(runProgram(args, true) == 0, "ssh-keygen could not create the key");
  checkKeyFile(path);
  cout << pinOf(path + ".pub", kind) << "\n";
  return 0;
}
// Proof for `owner rotate PUB SIG`: the new key signs its own pin.
pair<string, string> rotationProof(const string &key, KeyKind kind) {
  auto pub = pinOf(key + ".pub", kind);
  return {pub, signMessage(key, owner::rotationPayload(pub))};
}
// The worker's UID is the only identity Linux can check, so take it from
// the installed settings or the `tgk` account, never from the socket.
uid_t workerUid() {
  if (auto v = getenv("TGK_WORKER_UID"))
    if (auto uid = ipc::parseUid(v))
      return *uid;
  if (auto pw = getpwnam("tgk"))
    return pw->pw_uid;
  throw Failure("no worker user: set TGK_WORKER_UID or --service-uid");
}
#ifdef TG_OWNER_FIXTURE
int fixture(vector<string> &w) {
  // COMMAND [--then COMMAND] --attach-pilot SOCKET KEY [UID]
  size_t at = 0;
  while (at < w.size() && w[at] != "--attach-pilot" &&
         w[at] != "--attach-reader" && w[at] != "--attach-simulation")
    ++at;
  need(at + 3 == w.size() || at + 4 == w.size(), "usage");
  uid_t service = geteuid();
  if (at + 4 == w.size()) {
    auto uid = ipc::parseUid(w[at + 3]);
    need(bool(uid), "usage");
    service = *uid;
  }
  Channel ch(w[at + 1], w[at + 2], service);
  auto first = ch.request("list");
  // Refuse a worker of a different kind than requested, as the Swift
  // fixture does (OwnerChannel.start).
  {
    simdjson::dom::parser parser;
    element snap = parser.parse(first);
    auto present = [&](const char *field) {
      simdjson::dom::element v;
      return !snap[field].get(v) && !v.is_null();
    };
    string expected = present("pilot")    ? "--attach-pilot"
                      : present("reader") ? "--attach-reader"
                                          : "--attach-simulation";
    need(w[at] == expected, "different worker kind");
  }
  // approve-request ID DIGEST: the terminal's request approval, with the
  // digest of the request as the owner was shown it.
  if (w[0].starts_with("approve-request ")) {
    istringstream in(w[0].substr(16));
    string id, digest;
    in >> id >> digest;
    cout << approveRequest(ch, id, digest) << "\n";
    return 0;
  }
  auto reply = ch.request(w[0]);
  if (at > 2 && w[1] == "--then") {
    if (!accepted(reply))
      return 1;
    reply = ch.request(w[2]);
  }
  cout << reply << "\n";
  return 0;
}
#endif
} // namespace

int main(int argc, char **argv) try {
  umask(077);
  signal(SIGPIPE, SIG_IGN);
  vector<string> w(argv + 1, argv + argc);
  if (w.empty()) {
    cerr << "Usage: tgk-owner [--socket S] [--key K] [--service-uid U] "
            "status|review|approve ID|reject ID|request approve|reject "
            "ID|mode ALIAS MODE [N]|telegram-chats|sticker ID FILE|do "
            "WORDS|json WORDS|rotate NEW_KEY\n"
            "       tgk-owner enroll KEY [--uv|--software]\n"
            "       tgk-owner pin KEY.pub [--uv|--weak]\n";
    return 2;
  }
  if (w[0] == "enroll" && (w.size() == 2 || w.size() == 3))
    return enroll(w[1], w.size() == 3 ? w[2] : "");
  if (w[0] == "pin" && (w.size() == 2 || w.size() == 3)) {
    cout << pinOf(w[1], keyOption(w.size() == 3 ? w[2] : "")) << "\n";
    return 0;
  }
#ifdef TG_OWNER_FIXTURE
  // Test fixture interface only; the installed tool never attaches to a
  // worker running as the owner's own user.
  if (w[0] == "rotate-proof" && w.size() == 2) {
    auto [pub, proof] = rotationProof(w[1], KeyKind::weak);
    cout << pub << " " << proof << "\n";
    return 0;
  }
  for (auto &a : w)
    if (a.starts_with("--attach-"))
      return fixture(w);
  // render: print a worker snapshot from stdin as `status` would.
  if (w[0] == "render" && w.size() == 1) {
    stringstream in;
    in << cin.rdbuf();
    printStatus(in.str());
    return 0;
  }
#endif

  string socketPath = getenv("TGK_SOCKET") ? getenv("TGK_SOCKET") : "";
  string key = getenv("TGK_OWNER_KEY") ? getenv("TGK_OWNER_KEY") : "";
  optional<uid_t> service;
  while (w.size() >= 2 && w[0].starts_with("--")) {
    if (w[0] == "--socket")
      socketPath = w[1];
    else if (w[0] == "--key")
      key = w[1];
    else if (w[0] == "--service-uid") {
      service = ipc::parseUid(w[1]);
      need(bool(service), "invalid --service-uid");
    } else
      break;
    w.erase(w.begin(), w.begin() + 2);
  }
  need(!socketPath.empty() && !key.empty() && !w.empty(),
       "set --socket and --key (or TGK_SOCKET and TGK_OWNER_KEY)");
  uid_t worker = service ? *service : workerUid();
  // A worker running as you could be any process of yours.
  need(service || worker != geteuid(),
       "the worker must run as its own user (pass --service-uid to override)");
  Channel ch(socketPath, key, worker);
  const auto &cmd = w[0];
  if (cmd == "status") {
    printStatus(ch.request("list"));
    return 0;
  }
  if (cmd == "review")
    return review(ch);
  if ((cmd == "approve" || cmd == "reject") && w.size() == 2) {
    auto list = ch.request("list");
    simdjson::dom::parser parser;
    element snap = parser.parse(list);
    simdjson::dom::array items;
    if (!snap["items"].get(items))
      for (auto i : items)
        if (text(i, "id") == w[1]) {
          printItem(i);
          if (cmd == "approve") {
            auto why = notApprovable(snap, i);
            need(why.empty(), ("cannot be approved: " + why).c_str());
          }
          return report(ch.request(cmd == "approve" ? approveCommand(snap, i)
                                                    : rejectCommand(snap, w[1])));
        }
    cerr << "No such pending action in the selected chat (select it with: do "
            "select CHAT_ID)\n";
    return 1;
  }
  if (cmd == "mode" && (w.size() == 3 || w.size() == 4)) {
    auto list = ch.request("list");
    simdjson::dom::parser parser;
    element snap = parser.parse(list);
    simdjson::dom::array chats;
    need(!snap["reader"].get(chats), "no chat list");
    for (auto c : chats) {
      if (text(c, "alias") != w[1])
        continue;
      string id = text(c, "id"), policy = text(c, "policyId"),
             current = text(c, "mode"), prefix = pilotPrefix(snap);
      auto autonomous = number(c, "auto");
      need(!policy.empty(), "this chat has no policy yet; try again shortly");
      string reply;
      auto run = [&](const string &command) {
        reply = ch.request(command);
        need(accepted(reply), "the worker refused the change");
      };
      // Same order as the Control Panel (SettingsAppView setLevel).
      if (w[2] == "readonly" && w.size() == 3) {
        if (current != "readonly")
          run(prefix + "set readonly " + id + " " + policy);
      } else if (w[2] == "approval" && w.size() == 3) {
        if (autonomous > 0)
          run("roster auto " + w[1] + " 0");
        if (current != "directed")
          run(prefix + "set directed " + id + " " + policy);
      } else if (w[2] == "autonomous") {
        string rate = w.size() == 4 ? w[3] : "10";
        need(rate.find_first_not_of("0123456789") == rate.npos &&
                 !rate.empty() && rate.size() <= 2 && stoi(rate) >= 1 &&
                 stoi(rate) <= 60,
             "per hour must be 1 to 60");
        if (!confirm("Let agents send to " + w[1] + " up to " + rate +
                     " times an hour as you, without asking?"))
          return 1;
        if (current != "directed")
          run(prefix + "set directed " + id + " " + policy);
        run("roster auto " + w[1] + " " + rate);
      } else {
        cerr << "Usage: mode ALIAS readonly|approval|autonomous [PER_HOUR]\n";
        return 2;
      }
      printStatus(reply.empty() ? ch.request("list") : reply);
      return 0;
    }
    cerr << "Unknown alias\n";
    return 1;
  }
  if (cmd == "telegram-chats") {
    simdjson::dom::parser parser;
    element snap = parser.parse(ch.request("directory"));
    simdjson::dom::array chats;
    need(!snap["directory"].get(chats), "no chat directory");
    for (auto c : chats)
      cout << text(c, "chat_id") << "  " << text(c, "type") << "  "
           << text(c, "title")
           << (text(c, "alias").empty() ? "" : "  (added as " + text(c, "alias") + ")")
           << "\n";
    return 0;
  }
  if (cmd == "sticker" && w.size() == 3)
    return saveSticker(ch, w[1], w[2]);
  if (cmd == "rotate" && (w.size() == 2 || w.size() == 3)) {
    auto [pub, proof] = rotationProof(w[1], keyOption(w.size() == 3 ? w[2] : ""));
    auto status = report(ch.request("owner rotate " + pub + " " + proof));
    if (status == 0)
      cout << "Owner key replaced. Use " << w[1]
           << " from now on: set TGK_OWNER_KEY in "
              "~/.config/tgk/owner.env.\n";
    return status;
  }
  if (cmd == "request" && w.size() == 3 && w[1] == "approve") {
    // Show the request, then approve exactly what was shown.
    auto list = ch.request("list");
    simdjson::dom::parser parser;
    element snap = parser.parse(list);
    simdjson::dom::array requests;
    need(!snap["requests"].get(requests), "no requests");
    for (auto r : requests)
      if (text(r, "request_id") == w[2] && waiting(r)) {
        printRequest(r);
        return report(approveRequest(ch, w[2], text(r, "digest")));
      }
    throw Failure("no such waiting request");
  }
  if ((cmd == "do" || cmd == "json" || cmd == "request") && w.size() >= 2) {
    auto command = cmd == "request" ? joinWords(w, 0) : joinWords(w, 1);
    auto reply = ch.request(command);
    if (cmd != "json")
      return report(reply);
    // Raw JSON for scripts; on a terminal, escape what could control it.
    cout << (isatty(STDOUT_FILENO) ? tg::reviewText(reply) : reply) << "\n";
    return accepted(reply) ? 0 : 1;
  }
  cerr << "Unknown command\n";
  return 2;
} catch (const exception &e) {
  cerr << "tgk-owner: " << tg::reviewText(e.what()) << "\n";
  return 1;
}
