#pragma once
#include <chrono>
#include <condition_variable>
#include <functional>
#include <mutex>
#include <optional>
#include <string>
#include <td/telegram/td_api.h>
#include <vector>
namespace tg {
namespace api = td::td_api;
// On-demand chat directory for the agent-admin tools. An MCP thread asks for
// it; the serialized account loop issues getChats and one getChat per ID and
// hands back titles. Only used when the owner enabled agent changes.
class Directory {
public:
  using Id = std::uint64_t;
  using Request = api::object_ptr<api::Function>;
  using Submit = std::function<void(Id, Request)>;
  struct Item {
    std::int64_t id;
    std::string title, type;
  };
  // Tickets live above the collector (2^60) and delivery (2^61) ranges and
  // below the control ticket (INT64_MAX). A shared range once swallowed
  // send confirmations, leaving delivered messages marked unknown.
  static constexpr Id base = Id(1) << 62, span = 1024;
  static constexpr int limit = 200;

  explicit Directory(std::int64_t self) : account(self) {}

  // MCP thread. Returns nullopt on timeout or failure.
  std::optional<std::vector<Item>> query(std::chrono::milliseconds wait) {
    std::unique_lock lock(m);
    if (state == State::idle) {
      state = State::requested;
      ++generation;
      items.clear();
    }
    auto mine = generation;
    if (!cv.wait_for(
            lock, wait,
            [&] { return generation != mine || state == State::done; }) ||
        generation != mine) {
      if (generation == mine)
        state = State::idle; // abandon; late replies are ignored
      return std::nullopt;
    }
    auto out = items;
    state = State::idle;
    return out;
  }
  // Account loop, every iteration.
  void poll(const Submit &send) {
    std::lock_guard lock(m);
    if (state != State::requested)
      return;
    state = State::listing;
    send(ticket(0), api::make_object<api::getChats>(nullptr, limit));
  }
  // Account loop. Returns true when the response belonged to the directory.
  bool receive(Id id, const api::Object &o, const Submit &send) {
    // Own range only: base .. base + 2^51. The broker starts above it; an
    // open-ended check once swallowed every broker reply.
    if (id < base || id >= base + (Id(1) << 51))
      return false;
    std::lock_guard lock(m);
    if ((id - base) / span != generation % (Id(1) << 40))
      return true; // stale generation
    auto index = (id - base) % span;
    if (index == 0 && state == State::listing) {
      if (o.get_id() != api::chats::ID) {
        finish();
        return true;
      }
      auto &ids = static_cast<const api::chats &>(o).chat_ids_;
      pending = 0;
      for (size_t i = 0; i < ids.size() && i < size_t(limit); ++i) {
        ++pending;
        send(ticket(i + 1), api::make_object<api::getChat>(ids[i]));
      }
      state = State::details;
      if (!pending)
        finish();
      return true;
    }
    if (index == 0 || state != State::details)
      return true;
    if (o.get_id() == api::chat::ID)
      add(static_cast<const api::chat &>(o));
    if (--pending == 0)
      finish();
    return true;
  }
  // Classify a chat; empty type means it must never be offered to agents.
  static std::string kind(const api::chat &c, std::int64_t account) {
    if (!c.type_ || c.id_ == account || c.id_ == 777000)
      return {};
    switch (c.type_->get_id()) {
    case api::chatTypePrivate::ID:
      return "private";
    case api::chatTypeBasicGroup::ID:
      return "group";
    case api::chatTypeSupergroup::ID:
      return static_cast<const api::chatTypeSupergroup &>(*c.type_).is_channel_
                 ? "channel"
                 : "supergroup";
    default: // secret chats and anything unknown stay hidden
      return {};
    }
  }

private:
  enum class State { idle, requested, listing, details, done };
  std::mutex m;
  std::condition_variable cv;
  State state = State::idle;
  Id generation = 0;
  size_t pending = 0;
  std::int64_t account;
  std::vector<Item> items;
  Id ticket(size_t i) const {
    return base + (generation % (Id(1) << 40)) * span + i;
  }
  void add(const api::chat &c) {
    auto type = kind(c, account);
    if (!type.empty())
      items.push_back({c.id_, c.title_, type});
  }
  void finish() {
    state = State::done;
    cv.notify_all();
  }
};
} // namespace tg
