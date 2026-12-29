#pragma once
#include "../src/access.hpp"
#include <array>
#include <cerrno>
#include <charconv>
#include <cstdint>
#include <cstdio>
#include <fcntl.h>
#ifdef __APPLE__
#include <readpassphrase.h>
#else
#include <csignal>
#include <termios.h>
#endif
#include <stdexcept>
#include <cstring>
#include <string>
#include <string_view>
#include <sys/resource.h>
#include <sys/stat.h>
#include <unistd.h>
#include <vector>
namespace tg::login {
inline void requireValid(bool ok) {
  if (!ok)
    throw std::runtime_error("Unavailable test account configuration");
}
inline void terminal() {
  for (int fd = 0; fd < 3; ++fd)
    requireValid(isatty(fd) && tcgetpgrp(fd) == getpgrp());
  rlimit limit{0, 0};
  requireValid(setrlimit(RLIMIT_CORE, &limit) == 0);
}
inline void wipe(char *p, size_t n) {
  volatile char *v = p;
  while (n--)
    *v++ = 0;
}
#ifdef __APPLE__
inline bool readSecret(const char *prompt, char *out, size_t size, bool echo) {
  return readpassphrase(prompt, out, size,
                        RPP_REQUIRE_TTY | (echo ? RPP_ECHO_ON : RPP_ECHO_OFF));
}
#else
// readpassphrase(3) equivalent: read one line from the controlling
// terminal, without echo unless asked, restoring the terminal afterwards.
inline bool readSecret(const char *prompt, char *out, size_t size, bool echo) {
  int fd = open("/dev/tty", O_RDWR | O_CLOEXEC | O_NOCTTY);
  if (fd < 0 || size < 2) {
    if (fd >= 0)
      close(fd);
    return false;
  }
  termios saved{}, quiet{};
  bool changed = false;
  if (!echo && tcgetattr(fd, &saved) == 0) {
    quiet = saved;
    quiet.c_lflag &= ~tcflag_t(ECHO | ECHONL);
    changed = tcsetattr(fd, TCSAFLUSH, &quiet) == 0;
    if (!changed) {
      close(fd);
      return false;
    }
  }
  // Keep Ctrl-C from leaving the terminal silent.
  sigset_t block, previous;
  sigemptyset(&block);
  for (int s : {SIGINT, SIGQUIT, SIGTSTP, SIGTERM, SIGHUP})
    sigaddset(&block, s);
  sigprocmask(SIG_BLOCK, &block, &previous);
  auto ignored = write(fd, prompt, strlen(prompt));
  (void)ignored;
  size_t n = 0;
  bool ok = false;
  for (;;) {
    char c;
    auto r = read(fd, &c, 1);
    if (r < 0 && errno == EINTR)
      continue;
    if (r <= 0)
      break;
    if (c == '\n' || c == '\r') {
      ok = true;
      break;
    }
    if (n + 1 < size)
      out[n++] = c;
  }
  out[n] = 0;
  if (changed) {
    tcsetattr(fd, TCSAFLUSH, &saved);
    ignored = write(fd, "\n", 1);
  }
  sigprocmask(SIG_SETMASK, &previous, nullptr);
  close(fd);
  return ok;
}
#endif
struct Input {
  std::array<char, 514> bytes{};
  Input(const Input &) = delete;
  explicit Input(const char *prompt, bool echo = false) {
    if (!readSecret(prompt, bytes.data(), bytes.size(), echo)) {
      wipe(bytes.data(), bytes.size());
      requireValid(false);
    }
  }
  ~Input() { wipe(bytes.data(), bytes.size()); }
  std::string_view value() const {
    std::string_view s(bytes.data());
    requireValid(!s.empty() && s.size() <= 512);
    return s;
  }
};
// Guidance goes to the operator terminal before the prompt. Lines never end
// in ": " so they cannot be mistaken for a prompt.
inline void help(const char *text) {
  if (text && *text)
    std::fprintf(stderr, "\n%s\n", text);
}
inline void retry(const char *reason) {
  std::fprintf(stderr, "  Not accepted (%s). Try again.\n", reason);
}
constexpr int attempts = 3;
inline std::string secret(const char *prompt) {
  Input input(prompt);
  return std::string(input.value());
}
// Visible free text, validated by `check` which returns an error reason or
// nullptr. Three rejected answers abort startup.
template <class Check>
std::string text(const char *guide, const char *prompt, Check check) {
  help(guide);
  for (int i = 0; i < attempts; ++i) {
    std::string value;
    try {
      Input input(prompt, true);
      value = std::string(input.value());
    } catch (const std::runtime_error &) {
      value.clear();
    }
    const char *why = value.empty() ? "empty answer" : check(value);
    if (!why)
      return value;
    retry(why);
  }
  requireValid(false);
  return {};
}
// Visible number. Commas, spaces and underscores are ignored so values copied
// from Telegram Desktop (1,234,567,890) work.
template <class Check>
int64_t number(const char *guide, const char *prompt, int64_t low, int64_t high,
               Check check) {
  int64_t result = 0;
  text(guide, prompt, [&](const std::string &raw) -> const char * {
    std::string s;
    for (char c : raw)
      if (c != ',' && c != ' ' && c != '_')
        s += c;
    if (!s.empty() && s[0] == '+')
      s.erase(0, 1);
    int64_t v = 0;
    auto r = std::from_chars(s.data(), s.data() + s.size(), v);
    if (s.empty() || r.ec != std::errc{} || r.ptr != s.data() + s.size())
      return "digits only";
    if (v < low || v > high)
      return "out of range";
    if (auto why = check(v))
      return why;
    result = v;
    return nullptr;
  });
  return result;
}
inline int64_t number(const char *guide, const char *prompt, int64_t low,
                      int64_t high) {
  return number(guide, prompt, low, high,
                [](int64_t) -> const char * { return nullptr; });
}
struct ChatInput {
  std::string alias;
  int64_t peer, topic, days;
  uid_t client = 0;
};
// Set once in main before any prompt. Production uses Telegram's main
// network with a separate state directory and marker contents, so a test
// session can never be reopened as a production session or vice versa.
inline bool production = false;
inline const char *net(const char *test, const char *live) {
  return production ? live : test;
}
struct ScopeInput {
  int64_t account, app;
  std::vector<ChatInput> chats;
  // Preset values from a stored roster; no prompts.
  ScopeInput(int64_t acct, int64_t api, std::vector<ChatInput> list)
      : account(acct), app(api), chats(std::move(list)) {}
  explicit ScopeInput(bool list = false, uid_t first = 0, uid_t second = 0) {
    terminal();
    help(net("Test network setup. Answers that are not secret are shown as "
             "you type.",
             "Telegram main network setup. Answers that are not secret are "
             "shown as you type. Secrets (API hash, database key, phone, "
             "code, password) stay hidden."));
    account = number(
        "Numeric user ID of the Telegram account you will log in with "
        "(not a username). Telegram Desktop shows it in your profile after "
        "Settings > Advanced > Experimental settings > Show Peer IDs. "
        "Example 123456789",
        net("Expected test account user ID: ",
            "Expected Telegram account user ID: "),
        1, INT64_MAX);
    auto count =
        list ? number("How many chats or forum topics agents may access. "
                      "Each one gets its own alias. Start with 1.",
                      "Number of chat or topic entries (1-16): ", 1, 16)
             : 1;
    for (int i = 0; i < count; ++i) {
      if (count > 1)
        std::fprintf(stderr, "\n--- Entry %d of %d ---\n", i + 1, int(count));
      auto alias =
          list ? text("Short name agents will use for this chat instead of "
                      "its real title. Lowercase letters, digits, - or _, up "
                      "to 32 characters. Example team-chat",
                      "Public MCP alias (lowercase, digits, dash or "
                      "underscore): ",
                      [&](const std::string &a) -> const char * {
                        if (a.size() > 32 ||
                            a.find_first_not_of("abcdefghijklmnopqrstuvwxyz"
                                                "0123456789-_") != a.npos)
                          return "use lowercase letters, digits, - or _";
                        for (auto &c : chats)
                          if (c.alias == a)
                            return "alias already used";
                        return nullptr;
                      })
               : "approved";
      auto peer = number(
          "Telegram chat ID. Groups and channels are negative. "
          "Supergroups start with -100, for example -1001234567890. "
          "If Telegram Desktop shows 1,234,567,890 for a group, enter "
          "-1001234567890. Telegram Web shows the ID after # in the address "
          "bar. A direct chat with a person uses their positive user ID.",
          net("Allowed signed test chat ID: ", "Allowed signed chat ID: "),
          -INT64_MAX, INT64_MAX, [&](int64_t p) -> const char * {
            if (p == account)
              return "that is your own account (Saved Messages), which is "
                     "always excluded";
            if (p == 777000)
              return "the Telegram service account is always excluded";
            if (p == 0)
              return "zero is not a chat ID";
            if (p > 0) {
              auto yes =
                  text("A positive ID is a direct chat with one person. Groups "
                       "and channels are negative.",
                       "Is this a direct chat with one person? (yes/no): ",
                       [](const std::string &v) -> const char * {
                         return v == "yes" || v == "no" ? nullptr
                                                        : "answer yes or no";
                       });
              if (yes != "yes")
                return "for a group add -100 in front, e.g. 1234567890 "
                       "becomes -1001234567890";
            }
            return nullptr;
          });
      auto topic = number(
          "Forum topic ID. Enter 0 unless the group is split into topics. "
          "For a topic, open it in Telegram Web. The number after _ in "
          "#-1001234567890_15 is the topic ID (General is usually 1).",
          "Forum topic ID (0 for none): ", 0, INT32_MAX,
          [&](int64_t t) -> const char * {
            if (peer > 0 && t)
              return "direct chats have no topics, enter 0";
            for (auto &c : chats)
              if (c.peer == peer && c.topic == t)
                return "this chat and topic are already listed";
            return nullptr;
          });
      auto days = number("How many days of past messages agents may read "
                         "(1-3650, or 0 for all history). Example 7",
                         "History window in days (0 = all): ", 0, 3650);
      uid_t client = 0;
      if (second) {
        client = uid_t(number("Which agent macOS user ID may read this "
                              "entry. Must be one of the two given with "
                              "--client-uids.",
                              "Client UID for this chat or topic: ", 1,
                              INT32_MAX, [&](int64_t c) -> const char * {
                                return uid_t(c) == first || uid_t(c) == second
                                           ? nullptr
                                           : "not one of the two client UIDs";
                              }));
      }
      chats.push_back({alias, peer, topic, days, client});
    }
    app = number("API ID from my.telegram.org > API development tools "
                 "(a number, e.g. 1234567).",
                 net("Test API ID: ", "API ID: "), 1, INT32_MAX);
  }
};
inline std::string hexSecret(const char *prompt, size_t n,
                             const char *guide = nullptr) {
  help(guide);
  for (int i = 0; i < attempts; ++i) {
    std::string value;
    try {
      Input input(prompt);
      value = std::string(input.value());
    } catch (const std::runtime_error &) {
    }
    if (value.size() == n &&
        value.find_first_not_of("0123456789abcdef") == value.npos)
      return value;
    wipe(value.data(), value.size());
    std::fprintf(stderr,
                 "  Not accepted (expected %zu lowercase hex "
                 "characters). Try again.\n",
                 n);
  }
  requireValid(false);
  return {};
}
// Never adopt an unrelated directory, even if it belongs to the operator.
// The marker prevents accidental reuse. The live getMe check remains required.
inline bool privateDirectory(const std::string &path) {
  struct stat st{};
  bool created = mkdir(path.c_str(), 0700) == 0;
  requireValid((created || errno == EEXIST) && lstat(path.c_str(), &st) == 0 &&
               S_ISDIR(st.st_mode) && st.st_uid == geteuid() &&
               (st.st_mode & 07777) == 0700 &&
               ipc::noExtendedAcl(path.c_str(), st));
  return created;
}
// `legacy`, when given, is an older marker suffix that may be upgraded in
// place to `roster` once the operator has re-entered matching answers.
inline void directory(const std::string &path, const ScopeInput &config,
                      uid_t client = 0, const std::string &roster = {},
                      const std::string &legacy = {}) {
  bool created = privateDirectory(path);
  struct stat st{};
  auto marker = path + "/.tgairlock-test-v1";
  std::string expected = std::string(production ? "prod/" : "") +
                         std::to_string(config.account) + "/" +
                         std::to_string(config.app);
  if (client)
    expected += "/client/" + std::to_string(client);
  std::string old = expected + legacy;
  expected += roster;
  int flags = O_CLOEXEC | O_NOFOLLOW | O_NONBLOCK;
  int fd =
      open(marker.c_str(),
           flags | (created ? O_WRONLY | O_CREAT | O_EXCL : O_RDONLY), 0600);
  requireValid(fd >= 0);
  bool ok = fstat(fd, &st) == 0 && S_ISREG(st.st_mode) && st.st_nlink == 1 &&
            st.st_uid == geteuid() && (st.st_mode & 07777) == 0600 &&
            ipc::noExtendedAcl(marker.c_str(), st);
  if (ok && created) {
    ok = write(fd, expected.data(), expected.size()) ==
             ssize_t(expected.size()) &&
         fsync(fd) == 0;
  } else if (ok) {
    std::array<char, 256> data{};
    auto n = read(fd, data.data(), data.size());
    std::string_view found(data.data(), n > 0 ? size_t(n) : 0);
    bool upgrade = !legacy.empty() && found == old;
    ok = expected.size() < data.size() && (found == expected || upgrade);
    if (ok && upgrade) {
      auto tmp = marker + ".tmp";
      unlink(tmp.c_str());
      int out =
          open(tmp.c_str(),
               O_WRONLY | O_CREAT | O_EXCL | O_CLOEXEC | O_NOFOLLOW, 0600);
      ok = out >= 0 &&
           write(out, expected.data(), expected.size()) ==
               ssize_t(expected.size()) &&
           fsync(out) == 0;
      if (out >= 0)
        ok = close(out) == 0 && ok;
      ok = ok && rename(tmp.c_str(), marker.c_str()) == 0;
      if (!ok)
        unlink(tmp.c_str());
    }
  }
  requireValid(close(fd) == 0 && ok);
}
} // namespace tg::login
