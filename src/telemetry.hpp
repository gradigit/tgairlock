#pragma once
// Diagnostic event log: one JSON object per line, each with a UTC timestamp,
// so a problem can be traced after the fact (who called what, how long it
// took, what Telegram answered, what the owner decided, how the process was
// doing). It never records message text, captions, file contents, keys or
// signatures: only IDs, sizes, short hashes, timings and outcomes.
//
// Off unless opened. The worker opens it in TGK_LOG_DIR, else in
// /Library/Logs/tgk (macOS) or /var/log/tgk (Linux) when that folder exists,
// belongs to the worker and is not writable by others. Files rotate at
// 32 MiB, keeping four older ones (events.1.jsonl ... events.4.jsonl).
#include "platform.hpp"
#include "quote.hpp"
#include <atomic>
#include <chrono>
#include <cstdio>
#include <cstring>
#include <ctime>
#include <dirent.h>
#include <fcntl.h>
#include <sys/resource.h>
#include <thread>
#ifdef __APPLE__
#include <mach/mach.h>
#endif
#include <mutex>
#include <string>
#include <string_view>
#include <sys/stat.h>
#include <unistd.h>
namespace telemetry {
using std::string;
using std::string_view;

inline std::mutex writer;
inline int fd = -1;
inline string folder;
inline uint64_t written = 0;
inline constexpr uint64_t rotateAt = 32ull << 20;
inline constexpr int keep = 4;

// Counters the periodic "stats" event reports (and resets the max values).
inline std::atomic<uint64_t> toolCalls{}, toolErrors{}, ownerCommands{},
    tdlibErrors{}, updates{}, jobs{}, jobTimeouts{}, slowLoops{},
    historyRequests{};
inline std::atomic<uint64_t> maxLoopMs{}, maxLockWaitMs{};
inline std::atomic<int64_t> visibleChats{-1}, agentClients{}, ownerSessions{};

inline void raise(std::atomic<uint64_t> &max, uint64_t value) {
  for (auto seen = max.load(); value > seen;)
    if (max.compare_exchange_weak(seen, value))
      break;
}

inline bool enabled() { return fd >= 0; }

inline string path(int generation) {
  return folder + (generation ? "/events." + std::to_string(generation) +
                                    ".jsonl"
                              : string("/events.jsonl"));
}

// Caller holds `writer`.
inline bool reopen() {
  if (fd >= 0)
    close(fd);
  fd = ::open(path(0).c_str(),
              O_WRONLY | O_CREAT | O_APPEND | O_CLOEXEC | O_NOFOLLOW, 0640);
  struct stat st{};
  if (fd < 0 || fstat(fd, &st) || !S_ISREG(st.st_mode) ||
      st.st_uid != geteuid() || st.st_nlink != 1) {
    if (fd >= 0)
      close(fd);
    fd = -1;
    return false;
  }
  written = uint64_t(st.st_size);
  return true;
}

// Caller holds `writer`.
inline void rotate() {
  for (int g = keep; g > 0; --g)
    std::rename(path(g - 1).c_str(), path(g).c_str());
  reopen();
}

// A folder the worker owns and nobody else can write to; else stays off.
inline bool open(const string &directory) {
  std::lock_guard g(writer);
  struct stat st{};
  if (directory.empty() || lstat(directory.c_str(), &st) ||
      !S_ISDIR(st.st_mode) || st.st_uid != geteuid() || (st.st_mode & 002))
    return false;
  folder = directory;
  return reopen();
}

inline string defaultFolder() {
  if (auto *env = getenv("TGK_LOG_DIR"); env && *env)
    return env;
#ifdef __APPLE__
  return "/Library/Logs/tgk";
#else
  return "/var/log/tgk";
#endif
}

inline string timestamp() {
  using namespace std::chrono;
  auto now = system_clock::now();
  auto t = system_clock::to_time_t(now);
  auto ms = duration_cast<milliseconds>(now.time_since_epoch()).count() % 1000;
  std::tm tm{};
  gmtime_r(&t, &tm);
  char out[32];
  snprintf(out, sizeof out, "%04d-%02d-%02dT%02d:%02d:%02d.%03dZ",
           tm.tm_year + 1900, tm.tm_mon + 1, tm.tm_mday, tm.tm_hour,
           tm.tm_min, tm.tm_sec, int(ms));
  return out;
}

inline void write(string line) {
  line += '\n';
  std::lock_guard g(writer);
  if (fd < 0)
    return;
  if (written + line.size() > rotateAt)
    rotate();
  if (fd < 0)
    return;
  for (size_t done = 0; done < line.size();) {
    auto n = ::write(fd, line.data() + done, line.size() - done);
    if (n < 0 && errno == EINTR)
      continue;
    if (n <= 0)
      return; // a full disk must not stop the worker
    done += size_t(n);
  }
  written += line.size();
}

// Event("tool").str("name", n).num("ms", 3); written when it goes out of
// scope. Building it costs nothing when the log is off.
class Event {
  string line;
  bool on;

public:
  explicit Event(string_view kind) : on(enabled()) {
    if (on)
      line = "{\"t\":\"" + timestamp() + "\",\"ev\":" + tg::quoteText(kind);
  }
  Event(const Event &) = delete;
  Event &str(string_view key, string_view value) {
    if (on)
      line += "," + tg::quoteText(key) + ":" + tg::quoteText(value);
    return *this;
  }
  template <class Number> Event &num(string_view key, Number value) {
    if (on)
      line += "," + tg::quoteText(key) + ":" + std::to_string(value);
    return *this;
  }
  Event &flag(string_view key, bool value) {
    if (on)
      line += "," + tg::quoteText(key) + ":" + (value ? "true" : "false");
    return *this;
  }
  ~Event() {
    if (on)
      write(line + "}");
  }
};

// Milliseconds since `start`, for timings.
inline int64_t since(std::chrono::steady_clock::time_point start) {
  return std::chrono::duration_cast<std::chrono::milliseconds>(
             std::chrono::steady_clock::now() - start)
      .count();
}

// Short fingerprint of private text: enough to tell whether two events of
// this process concern the same text, useless for reading or guessing it
// (salted with a random value chosen at start, so it changes per run).
inline uint64_t salt() {
  static const uint64_t value = [] {
    uint64_t v;
    platform::randomBytes(&v, sizeof v);
    return v;
  }();
  return value;
}
inline string fingerprint(string_view text) {
  uint64_t h = 1469598103934665603ull ^ salt();
  for (unsigned char c : text) {
    h ^= c;
    h *= 1099511628211ull;
  }
  char out[17];
  snprintf(out, sizeof out, "%016llx", (unsigned long long)h);
  return out;
}
// Process health, for the periodic "stats" event.
struct Health {
  int64_t rssKb = -1, threads = -1, fds = -1, cpuUserMs = -1, cpuSysMs = -1;
  double load1 = -1;
};
inline Health health() {
  Health h;
  rusage ru{};
  if (!getrusage(RUSAGE_SELF, &ru)) {
    h.cpuUserMs = int64_t(ru.ru_utime.tv_sec) * 1000 + ru.ru_utime.tv_usec / 1000;
    h.cpuSysMs = int64_t(ru.ru_stime.tv_sec) * 1000 + ru.ru_stime.tv_usec / 1000;
  }
  double loads[1];
  if (getloadavg(loads, 1) == 1)
    h.load1 = loads[0];
#ifdef __APPLE__
  mach_task_basic_info info{};
  mach_msg_type_number_t count = MACH_TASK_BASIC_INFO_COUNT;
  if (task_info(mach_task_self(), MACH_TASK_BASIC_INFO, (task_info_t)&info,
                &count) == KERN_SUCCESS)
    h.rssKb = int64_t(info.resident_size / 1024);
  thread_act_array_t list;
  mach_msg_type_number_t n = 0;
  if (task_threads(mach_task_self(), &list, &n) == KERN_SUCCESS) {
    h.threads = n;
    for (mach_msg_type_number_t i = 0; i < n; ++i)
      mach_port_deallocate(mach_task_self(), list[i]);
    vm_deallocate(mach_task_self(), vm_address_t(list), n * sizeof *list);
  }
  const char *fdDir = "/dev/fd";
#else
  if (FILE *f = fopen("/proc/self/status", "re")) {
    char row[256];
    while (fgets(row, sizeof row, f)) {
      long v;
      if (sscanf(row, "VmRSS: %ld", &v) == 1)
        h.rssKb = v;
      else if (sscanf(row, "Threads: %ld", &v) == 1)
        h.threads = v;
    }
    fclose(f);
  }
  const char *fdDir = "/proc/self/fd";
#endif
  if (DIR *d = opendir(fdDir)) {
    h.fds = 0;
    while (auto *e = readdir(d))
      if (e->d_name[0] != '.')
        ++h.fds;
    closedir(d);
  }
  return h;
}

// TDLib creates its log 0600; make it (and its rotated copy) readable by
// the folder's group, like the events.
inline void shareTdlibLog() {
  if (folder.empty())
    return;
  chmod((folder + "/tdlib.log").c_str(), 0640);
  chmod((folder + "/tdlib.log.old").c_str(), 0640);
}

// Every minute: process health and what happened since the last one.
inline void startStats() {
  std::thread([] {
    auto started = std::chrono::steady_clock::now();
    uint64_t last[9] = {};
    for (;;) {
      std::this_thread::sleep_for(std::chrono::seconds(60));
      shareTdlibLog();
      auto h = health();
      uint64_t now[9] = {toolCalls,  toolErrors,  ownerCommands,
                         tdlibErrors, updates,    jobs,
                         jobTimeouts, slowLoops,  historyRequests};
      auto delta = [&](int i) { return now[i] - last[i]; };
      Event("stats")
          .num("uptime_s", since(started) / 1000)
          .num("rss_kb", h.rssKb)
          .num("threads", h.threads)
          .num("fds", h.fds)
          .num("cpu_user_ms", h.cpuUserMs)
          .num("cpu_sys_ms", h.cpuSysMs)
          .num("load1", h.load1)
          .num("visible_chats", visibleChats.load())
          .num("agent_clients", agentClients.load())
          .num("owner_sessions", ownerSessions.load())
          .num("tool_calls", delta(0))
          .num("tool_errors", delta(1))
          .num("owner_commands", delta(2))
          .num("tdlib_errors", delta(3))
          .num("tdlib_updates", delta(4))
          .num("jobs", delta(5))
          .num("job_timeouts", delta(6))
          .num("slow_loops", delta(7))
          .num("history_requests", delta(8))
          .num("max_loop_ms", maxLoopMs.exchange(0))
          .num("max_lock_wait_ms", maxLockWaitMs.exchange(0));
      std::copy(std::begin(now), std::end(now), std::begin(last));
    }
  }).detach();
}
} // namespace telemetry
