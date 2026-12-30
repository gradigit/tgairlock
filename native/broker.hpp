#pragma once
#include <chrono>
#include <condition_variable>
#include <functional>
#include <map>
#include <memory>
#include <mutex>
#include <optional>
#include <string>
#include "telemetry.hpp"
#include <cxxabi.h>
#include <td/telegram/td_api.h>
#include <typeinfo>
namespace tg {
namespace api = td::td_api;
// Gated on-demand TDLib queries for agent tools (chat info, members, photos,
// media, stickers). The caller checks policy before submitting a job and
// again before returning its result. Jobs run on the serialized account loop
// in their own ticket range and produce agent JSON, never raw TDLib objects.
class Broker {
public:
  using Id = std::uint64_t;
  using Request = api::object_ptr<api::Function>;
  using Submit = std::function<void(Id, Request)>;
  // Above the collector (2^60), delivery (2^61) and chat directory
  // (2^62 .. 2^62 + 2^50) ranges; below the control ticket (INT64_MAX).
  static constexpr Id base = (Id(1) << 62) + (Id(1) << 56), span = 4096;

  class Job {
  public:
    virtual ~Job() = default;
    // Loop thread. Issue requests with `send(tag, request)`.
    virtual void start(const std::function<void(size_t, Request)> &send) = 0;
    // Loop thread. Return true when finished; set `result` (JSON) or leave
    // it empty for failure.
    virtual bool reply(size_t tag, const api::Object &o,
                       const std::function<void(size_t, Request)> &send) = 0;
    std::string result;
  };

  // MCP thread. Returns the job's JSON, or nullopt on failure or timeout.
  std::optional<std::string> run(std::unique_ptr<Job> job,
                                 std::chrono::milliseconds wait) {
    auto start = std::chrono::steady_clock::now();
    auto kind = name(*job);
    auto out = runInner(std::move(job), wait);
    ++telemetry::jobs;
    auto ms = telemetry::since(start);
    const char *outcome = out ? "ok" : ms >= wait.count() ? "timeout" : "failed";
    if (!out && ms >= wait.count())
      ++telemetry::jobTimeouts;
    telemetry::Event("job").str("kind", kind).num("ms", ms).str("outcome",
                                                                 outcome);
    return out;
  }
  // The job's class, e.g. "DownloadMedia".
  static std::string name(const Job &job) {
    int status = 0;
    auto *raw = abi::__cxa_demangle(typeid(job).name(), nullptr, nullptr,
                                    &status);
    std::string full = raw && !status ? raw : typeid(job).name();
    free(raw);
    auto colon = full.rfind("::");
    return colon == std::string::npos ? full : full.substr(colon + 2);
  }
  std::optional<std::string> runInner(std::unique_ptr<Job> job,
                                      std::chrono::milliseconds wait) {
    std::unique_lock lock(m);
    if (queued.size() + active.size() >= 16)
      return std::nullopt;
    auto id = ++serial;
    auto *raw = job.get();
    queued.emplace(id, std::move(job));
    if (!cv.wait_for(lock, wait, [&] { return done.contains(id); })) {
      queued.erase(id);
      active.erase(id); // late replies are dropped
      return std::nullopt;
    }
    (void)raw;
    auto out = std::move(done[id]);
    done.erase(id);
    if (out.empty())
      return std::nullopt;
    return out;
  }
  bool idle() {
    std::lock_guard lock(m);
    return queued.empty();
  }
  // Loop thread, every iteration.
  void poll(const Submit &submit) {
    std::lock_guard lock(m);
    while (!queued.empty()) {
      auto node = queued.extract(queued.begin());
      auto id = node.key();
      auto &job = *node.mapped();
      active.insert(std::move(node));
      job.start(sender(id, submit));
    }
  }
  // Loop thread. True when the response belonged to the broker.
  bool receive(Id ticket, const api::Object &o, const Submit &submit) {
    if (ticket < base || ticket >= base + (Id(1) << 55))
      return false;
    std::lock_guard lock(m);
    auto id = (ticket - base) / span;
    auto it = active.find(id);
    if (it == active.end())
      return true; // abandoned job
    if (it->second->reply((ticket - base) % span, o, sender(id, submit))) {
      done[id] = std::move(it->second->result);
      active.erase(it);
      cv.notify_all();
    }
    return true;
  }

private:
  std::mutex m;
  std::condition_variable cv;
  Id serial = 0;
  std::map<Id, std::unique_ptr<Job>> queued, active;
  std::map<Id, std::string> done;
  std::function<void(size_t, Request)> sender(Id id, const Submit &submit) {
    return [id, &submit](size_t tag, Request r) {
      if (tag < span)
        submit(base + (id % (Id(1) << 40)) * span + tag, std::move(r));
    };
  }
};
} // namespace tg
