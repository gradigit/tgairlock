#pragma once
#include <ctime>
#include "projection.hpp"
#include "telemetry.hpp"
#include <functional>
#include <map>
#include <memory>
#include <set>
#include <vector>
namespace tg {
// Single-threaded account event loop. Its owner holds the delivery barrier
// while applying updates. Never infer identity or peer type from MCP arguments.
class Feed {
public:
  using OnSourceChange = std::function<void(Scope, Id)>;
  using OnIncoming = std::function<void(const Outbox::Incoming &)>;
  using Request = api::object_ptr<api::Function>;
  using Submit = std::function<void(Id, Request)>;
  struct Entry {
    std::string alias;
    Rules rules;
    std::unique_ptr<Projection> view;
    bool ready = false;
    Id retentionSeconds = 86400;
    Id loadDeadline = 0;
    bool complete = false; // history reached the window start or chat start
    unsigned pages = 0;
    // Saved stores: first catch up from the newest message to what an
    // earlier run stored, then continue below the stored range.
    bool catchingUp = false;
    api::int53 lastFrom = 0;
    // A failed history request (e.g. a Telegram rate limit) is retried at
    // this poll time instead of leaving the chat hidden or half loaded.
    Id retryLoadAt = 0;
    api::int53 chat() const {
      auto &s = rules.scope;
      return s.kind == Kind::group ? -api::int53(s.peer) : api::int53(s.peer);
    }
  };

private:
  enum class Read { recovery, probe, identity, chat, history, refresh, list };
  // A fresh TDLib session does not know chats until the main list loads.
  // Unknown chats wait for that load, then get exactly one more lookup.
  bool listLoaded = false;
  unsigned listPages = 0;
  std::vector<size_t> awaitingList;
  std::vector<std::string> notes;
  Names names;
  Id lastPoll = 0, retryAt = 0;
  // A history page can wait out Telegram's rate limit (FLOOD_WAIT, often
  // 16-30 s) inside TDLib, so it gets longer than other requests; reloading
  // at 10 s only asked again and made the limit worse.
  static constexpr Id pollLimitMs = 2000, attemptMs = 10000,
                      historyMs = 90000, retryLoadMs = 30000;
  bool recovering = false;
  Id nextRefreshExpiry = 0, retryWindow = 0;
  unsigned retries = 0;
  struct Ticket {
    Read kind;
    size_t slot;
    Id sequence;
    api::int53 message;
    Id expires;
    bool retried;
  };
  Id account, serial = 0;
  Submit send;
  OnIncoming onIncoming;
  OnSourceChange onSourceChange;
  std::vector<Entry> entries;
  std::map<Id, Ticket> pending;
  // Apply deletion fences to snapshots, refresh replies and duplicate updates
  // even when the projection itself has been discarded on disconnect.
  std::set<std::pair<api::int53, api::int53>> deleted;
  bool removed(const api::message &m) const {
    return deleted.contains({m.chat_id_, m.id_});
  }
  bool authorized = false, connected = false, identified = false;
  // Production only: where each chat's history is saved (empty: memory).
  std::function<std::string(const Entry &)> storage;
  void reset() {
    retryAt = 0;
    pending.clear();
    nextRefreshExpiry = 0;
    awaitingList.clear();
    listPages = 0;
    listLoaded = false;
    identified = false;
    for (auto &e : entries) {
      e.view.reset();
      e.ready = false;
      e.loadDeadline = 0;
      e.retryLoadAt = 0;
    }
  }
  void issue(Read kind, size_t slot, Request request, api::int53 message = 0,
             Id original = 0) {
    if (kind == Read::chat || kind == Read::history)
      entries.at(slot).loadDeadline =
          lastPoll + (kind == Read::history ? historyMs : attemptMs);
    const Id id = ++serial;
    Id expires = kind == Read::refresh ? lastPoll + attemptMs : 0;
    if (expires && (!nextRefreshExpiry || expires < nextRefreshExpiry))
      nextRefreshExpiry = expires;
    // A retry gets a fresh transport ticket but retains the original
    // sequence so it cannot outrank newer full-message evidence.
    pending.emplace(id, Ticket{kind, slot, original ? original : id, message,
                               expires, original != 0});
    send(id, std::move(request));
  }
  void expireRefreshes(Id now) {
    if (!nextRefreshExpiry || now < nextRefreshExpiry)
      return;
    nextRefreshExpiry = 0;
    if (!retryWindow || now >= retryWindow + 1000) {
      retryWindow = now;
      retries = 0;
    }
    for (auto it = pending.begin(); it != pending.end();) {
      auto t = it->second;
      if (!t.expires || t.expires > now) {
        if (t.expires && (!nextRefreshExpiry || t.expires < nextRefreshExpiry))
          nextRefreshExpiry = t.expires;
        ++it;
        continue;
      }
      it = pending.erase(it);
      auto &e = entries.at(t.slot);
      if (t.retried || !e.view || !e.view->available() || retries >= 8 ||
          deleted.contains({e.chat(), t.message}))
        continue;
      ++retries;
      issue(Read::refresh, t.slot,
            api::make_object<api::getMessage>(e.chat(), t.message), t.message,
            t.sequence);
    }
  }
  void reload(size_t i, const char *why) {
    auto &entry = entries.at(i);
    telemetry::Event("reload")
        .str("chat", entry.alias)
        .str("why", why)
        .flag("was_visible", entry.ready && entry.view != nullptr);
    entry.view.reset();
    entry.ready = false;
    entry.retryLoadAt = 0;
    std::erase_if(pending, [i](auto &t) { return t.second.slot == i; });
    issue(Read::chat, i, api::make_object<api::getChat>(entry.chat()));
  }
  void synchronize() {
    reset();
    if (entries.empty() || !authorized || !connected)
      return;
    // Bound the full account handshake, including a missing getMe reply.
    // Expiry discards every old ticket before starting another attempt.
    retryAt = lastPoll + attemptMs;
    if (recovering) {
      issue(Read::recovery, 0, api::make_object<api::getAuthorizationState>());
    } else
      issue(Read::identity, 0, api::make_object<api::getMe>());
  }
  void reply(Id id, const api::Object &o) {
    auto node = pending.extract(id);
    if (!node)
      return;
    auto t = node.mapped();
    if (t.kind == Read::recovery) {
      if (o.get_id() == api::authorizationStateReady::ID)
        issue(Read::probe, 0, api::make_object<api::testNetwork>());
      return;
    }
    if (t.kind == Read::probe) {
      if (o.get_id() == api::ok::ID) {
        recovering = false;
        issue(Read::identity, 0, api::make_object<api::getMe>());
      }
      return;
    }
    if (t.kind == Read::identity) {
      retryAt = 0;
      if (o.get_id() != api::user::ID ||
          static_cast<const api::user &>(o).id_ != api::int53(account)) {
        if (o.get_id() == api::user::ID)
          notes.push_back("Logged-in account does not match the expected "
                          "account user ID. Reads stay blocked.");
        reset();
        return;
      }
      identified = true;
      for (size_t i = 0; i < entries.size(); ++i) {
        auto &e = entries[i];
        Action read{{e.rules.scope, 0, Op::read, 0, false}, {}, {}, {}};
        if (decide(e.rules, read, {}, 1) == Decision::ready)
          issue(Read::chat, i, api::make_object<api::getChat>(e.chat()));
      }
      return;
    }
    if (t.kind == Read::list) {
      if (o.get_id() == api::ok::ID && ++listPages < 20) {
        issue(Read::list, 0, api::make_object<api::loadChats>(nullptr, 100));
        return;
      }
      listLoaded = true;
      for (auto slot : std::exchange(awaitingList, {}))
        if (slot < entries.size())
          issue(Read::chat, slot,
                api::make_object<api::getChat>(entries[slot].chat()));
      return;
    }
    auto &e = entries.at(t.slot);
    if (t.kind == Read::chat || t.kind == Read::history)
      e.loadDeadline = 0;
    if (t.kind == Read::chat) {
      if (o.get_id() == api::error::ID) {
        if (!listLoaded) {
          bool idle = awaitingList.empty();
          awaitingList.push_back(t.slot);
          if (idle)
            issue(Read::list, 0,
                  api::make_object<api::loadChats>(nullptr, 100));
        } else
          notes.push_back("Alias " + e.alias +
                          ": chat not found or not accessible to this "
                          "account. Check the signed chat ID.");
        return;
      }
      if (o.get_id() != api::chat::ID)
        return;
      auto &c = static_cast<const api::chat &>(o);
      if (c.id_ != e.chat())
        return;
      {
        std::lock_guard guard(names.lock);
        names.chats[c.id_] = c.title_;
      }
      try {
        e.view = std::make_unique<Projection>(
            e.rules, account, c, e.retentionSeconds, &names,
            storage ? storage(e) : std::string());
      } catch (...) {
        notes.push_back("Alias " + e.alias +
                        ": saved history could not be opened.");
        return;
      }
      e.pages = 0;
      e.complete = false;
      e.catchingUp = e.view->saved() && e.view->previousTop();
      e.lastFrom = 0;
      if (!e.view->available()) {
        e.view.reset();
        return;
      }
      issue(Read::history, t.slot,
            api::make_object<api::getChatHistory>(c.id_, 0, 0, 100, false));
    } else if (e.view && t.kind == Read::history) {
      if (o.get_id() != api::messages::ID) {
        // A failed older page (e.g. Telegram rate limit) leaves a loaded
        // saved store usable; the same page is asked again later. A failed
        // first page reloads the chat later.
        if (!(e.view->saved() && e.ready))
          e.view.reset();
        e.retryLoadAt = lastPoll + retryLoadMs;
        return;
      }
      // Sequence at request time keeps delayed snapshots behind deletes and
      // edits.
      auto &page = static_cast<const api::messages &>(o).messages_;
      api::int53 oldest = 0;
      api::int32 oldestDate = 0;
      for (const auto &m : page)
        if (m) {
          if (!removed(*m))
            e.view->ingest(*m, t.sequence);
          if (!oldest || m->id_ < oldest) {
            oldest = m->id_;
            oldestDate = m->date_;
          }
        }
      e.ready = true;
      e.retryLoadAt = 0; // a late page answered after all
      // Keep paging back until the history window is covered. TDLib may
      // return fewer messages than asked, so an empty page marks the start.
      // A zero window means all history: page back to the chat's start.
      auto cutoff = e.retentionSeconds
                        ? Id(History::unixSeconds()) - e.retentionSeconds
                        : 0;
      bool reachedEnd = !oldest || Id(oldestDate) <= cutoff;
      if (e.view->saved()) {
        // Saved store: no page cap. Catch up to the stored range, then
        // resume below it unless an earlier run already loaded this window.
        api::int53 from = oldest;
        // No progress below the requested message: the chat start.
        if (!e.catchingUp && e.lastFrom && oldest >= e.lastFrom)
          reachedEnd = true;
        if (e.catchingUp && (reachedEnd || Id(oldest) <= e.view->previousTop())) {
          e.catchingUp = false;
          if (e.view->loadedTo(cutoff)) {
            e.complete = true;
            return;
          }
          from = api::int53(e.view->previousBottom());
          reachedEnd = false;
        }
        if (reachedEnd) {
          e.complete = true;
          e.view->markLoaded(cutoff);
          return;
        }
        ++e.pages;
        e.lastFrom = from;
        issue(Read::history, t.slot,
              api::make_object<api::getChatHistory>(e.chat(), from, 0, 100,
                                                    false));
      } else if (reachedEnd || ++e.pages >= 100)
        e.complete = reachedEnd;
      else
        issue(Read::history, t.slot,
              api::make_object<api::getChatHistory>(e.chat(), oldest, 0, 100,
                                                    false));
    } else if (e.view && t.kind == Read::refresh &&
               o.get_id() == api::message::ID) {
      auto &m = static_cast<const api::message &>(o);
      if (m.id_ == t.message && !removed(m))
        e.view->ingest(m, t.sequence);
    }
  }

public:
  // Save each chat's history at the returned path (production pilot).
  void saveHistory(std::function<std::string(const Entry &)> path) {
    storage = std::move(path);
  }
  const Names *known() const { return &names; }
  Names &knownMutable() { return names; }
  // Display title of an allowed chat, learned from TDLib updates.
  std::string title(const Entry &e) const {
    std::lock_guard guard(names.lock);
    auto it = names.chats.find(e.chat());
    return it == names.chats.end() ? std::string() : it->second;
  }
  // Operator-terminal diagnostics only; never exposed over MCP.
  std::vector<std::string> takeNotes() { return std::exchange(notes, {}); }
  Feed(Id expected, std::vector<Entry> policy, Submit submit,
       OnIncoming receiveNew = {}, OnSourceChange changed = {})
      : account(expected), send(std::move(submit)),
        onIncoming(std::move(receiveNew)), onSourceChange(std::move(changed)),
        entries(std::move(policy)) {
    if (!account || account > INT64_MAX || entries.empty())
      throw std::invalid_argument("invalid account");
    for (auto &e : entries) {
      auto &s = e.rules.scope;
      // 0 = all history; otherwise up to ten years.
      if (e.retentionSeconds > 3650 * 86400 || s.account != account ||
          !s.peer || s.peer > INT64_MAX || e.alias.empty() || e.view || e.ready)
        throw std::invalid_argument("invalid scope");
    }
  }
  // Poll only from the serialized test-DC account loop. Callers must also
  // check freshness on reads because an MCP thread can wake before the loop.
  bool fresh(Id nowMs) const {
    return lastPoll && nowMs >= lastPoll && nowMs - lastPoll < pollLimitMs;
  }
  void poll(Id nowMs) {
    bool gap = lastPoll && !fresh(nowMs);
    // Each gap hides every chat until it reloads; say how long the loop
    // stalled, with the time, so resets can be traced to their cause.
    if (gap && authorized && connected) {
      auto now = std::time(nullptr);
      std::tm local{};
      char when[32] = "?";
      if (localtime_r(&now, &local))
        std::strftime(when, sizeof when, "%Y-%m-%d %H:%M:%S", &local);
      notes.push_back(std::string(when) + " Account loop stalled for " +
                      std::to_string(nowMs - lastPoll) +
                      " ms; resynchronizing all chats.");
    }
    lastPoll = nowMs;
    if (authorized && connected && (gap || (retryAt && nowMs >= retryAt))) {
      recovering = true;
      synchronize();
    }
    expireRefreshes(nowMs);
    if (identified)
      for (size_t i = 0; i < entries.size(); ++i) {
        auto &e = entries[i];
        if (e.rules.visibility < Mode::read_only)
          continue;
        if (e.loadDeadline && nowMs >= e.loadDeadline) {
          // A chat already readable stays readable while an older page is
          // late; the page is asked again later if no answer comes.
          if (e.ready && e.view) {
            e.loadDeadline = 0;
            e.retryLoadAt = nowMs + retryLoadMs;
            telemetry::Event("history_late").str("chat", e.alias);
          } else
            reload(i, "no_answer");
        } else if (e.retryLoadAt && nowMs >= e.retryLoadAt) {
          e.retryLoadAt = 0;
          if (!e.view)
            reload(i, "retry");
          else {
            // Ask again; an answer to the earlier request, if it still
            // comes, is ignored, so paging never runs twice.
            std::erase_if(pending, [i](auto &t) {
              return t.second.slot == i && t.second.kind == Read::history;
            });
            issue(Read::history, i,
                  api::make_object<api::getChatHistory>(e.chat(), e.lastFrom,
                                                        0, 100, false));
          }
        }
      }
  }
  void sweep() {
    for (auto &entry : entries)
      if (entry.view)
        entry.view->sweep();
  }
  // Preserve slot numbers for outstanding tickets in other chats.
  bool revokeSlot(size_t index) {
    if (index >= entries.size() ||
        entries[index].rules.visibility == Mode::hidden)
      return false;
    auto &entry = entries[index];
    entry.rules.visibility = Mode::hidden;
    entry.loadDeadline = 0;
    // A hidden or removed chat's saved messages must not outlive the
    // decision, whether or not its store is open right now.
    if (entry.view)
      entry.view->revoke();
    if (storage)
      if (auto path = storage(entry); !path.empty())
        History::removeFiles(path);
    entry.view.reset();
    entry.ready = false;
    std::erase_if(pending, [index](auto &item) {
      auto &t = item.second;
      return t.slot == index &&
             (t.kind == Read::chat || t.kind == Read::history ||
              t.kind == Read::refresh);
    });
    return true;
  }
  // Only the signed pilot owner can re-enable a previously configured slot.
  bool restoreSlot(size_t index) {
    if (index >= entries.size() ||
        entries[index].rules.visibility != Mode::hidden)
      return false;
    auto &entry = entries[index];
    entry.rules.visibility = Mode::read_only;
    if (identified)
      issue(Read::chat, index, api::make_object<api::getChat>(entry.chat()));
    return true;
  }
  void revoke() {
    authorized = false;
    connected = false;
    reset();
    entries.clear();
    deleted.clear();
  }
  const auto &scopes() const { return entries; }
  bool visible(const Entry &e) const {
    return identified && e.ready && e.view && e.view->available();
  }
  void receive(Id id, const api::Object &o) {
    if (id) {
      reply(id, o);
      return;
    }
    if (o.get_id() == api::updateAuthorizationState::ID) {
      auto &s = static_cast<const api::updateAuthorizationState &>(o)
                    .authorization_state_;
      authorized = s && s->get_id() == api::authorizationStateReady::ID;
      synchronize();
      return;
    }
    if (o.get_id() == api::updateConnectionState::ID) {
      auto &s = static_cast<const api::updateConnectionState &>(o).state_;
      connected = s && s->get_id() == api::connectionStateReady::ID;
      synchronize();
      return;
    }
    // Names label senders; they never authorize anything.
    if (o.get_id() == api::updateUser::ID) {
      auto &u = static_cast<const api::updateUser &>(o).user_;
      if (u) {
        auto name = u->first_name_;
        if (!u->last_name_.empty())
          name += (name.empty() ? "" : " ") + u->last_name_;
        names.users[u->id_] = name;
        if (u->usernames_ && !u->usernames_->active_usernames_.empty())
          names.usernames[u->id_] = u->usernames_->active_usernames_.front();
      }
    } else if (o.get_id() == api::updateNewChat::ID) {
      auto &c = static_cast<const api::updateNewChat &>(o).chat_;
      if (c) {
        std::lock_guard guard(names.lock);
        names.chats[c->id_] = c->title_;
      }
    } else if (o.get_id() == api::updateChatTitle::ID) {
      auto &c = static_cast<const api::updateChatTitle &>(o);
      std::lock_guard guard(names.lock);
      names.chats[c.chat_id_] = c.title_;
    }
    // Telegram edit/delete updates identify a chat and message without
    // necessarily identifying the topic. Let each matching outbox check
    // its own action sources, even while projections are being rebuilt.
    if (onSourceChange) {
      auto changed = [&](api::int53 chat, api::int53 message) {
        if (message <= 0)
          return;
        for (auto &entry : entries)
          if (entry.chat() == chat && entry.rules.visibility >= Mode::read_only)
            onSourceChange(entry.rules.scope, Id(message));
      };
      if (o.get_id() == api::updateMessageEdited::ID) {
        auto &edit = static_cast<const api::updateMessageEdited &>(o);
        changed(edit.chat_id_, edit.message_id_);
      } else if (o.get_id() == api::updateMessageContent::ID) {
        auto &edit = static_cast<const api::updateMessageContent &>(o);
        changed(edit.chat_id_, edit.message_id_);
      } else if (o.get_id() == api::updateDeleteMessages::ID) {
        auto &del = static_cast<const api::updateDeleteMessages &>(o);
        for (auto message : del.message_ids_)
          changed(del.chat_id_, message);
      }
    }
    if (o.get_id() == api::updateDeleteMessages::ID) {
      const auto &del = static_cast<const api::updateDeleteMessages &>(o);
      for (auto &e : entries)
        if (e.chat() == del.chat_id_ && e.rules.visibility >= Mode::read_only) {
          for (auto msg : del.message_ids_) {
            if (deleted.size() >= 100000) {
              revoke();
              return;
            }
            deleted.emplace(del.chat_id_, msg);
          }
          break;
        }
    }
    if (!identified)
      return;
    if (o.get_id() == api::updateNewMessage::ID) {
      const auto &m = static_cast<const api::updateNewMessage &>(o).message_;
      if (!m || removed(*m))
        return;
    }
    if (o.get_id() == api::updateChatHasProtectedContent::ID ||
        o.get_id() == api::updateChatMessageAutoDeleteTime::ID) {
      bool restrictive;
      api::int53 chat;
      if (o.get_id() == api::updateChatHasProtectedContent::ID) {
        auto &u = static_cast<const api::updateChatHasProtectedContent &>(o);
        chat = u.chat_id_;
        restrictive = u.has_protected_content_;
      } else {
        auto &u = static_cast<const api::updateChatMessageAutoDeleteTime &>(o);
        chat = u.chat_id_;
        restrictive = u.message_auto_delete_time_ != 0;
      }
      // TDLib repeats these settings unchanged when full chat info loads.
      // Reload (and hide) only when a restriction is on, or when the chat is
      // currently hidden and may have become eligible again.
      for (size_t i = 0; i < entries.size(); ++i)
        if (entries[i].chat() == chat &&
            entries[i].rules.visibility >= Mode::read_only &&
            (restrictive || !entries[i].view))
          reload(i, restrictive ? "restriction_on" : "may_be_eligible");
      return;
    }
    switch (o.get_id()) {
    case api::updateNewMessage::ID:
    case api::updateMessageSendSucceeded::ID:
    case api::updateDeleteMessages::ID:
    case api::updateMessageContent::ID:
    case api::updateMessageEdited::ID:
    case api::updateMessageInteractionInfo::ID: // reactions changed
      break;
    default:
      return;
    }
    auto update = static_cast<const api::Update *>(&o);
    for (size_t i = 0; i < entries.size(); ++i) {
      auto &e = entries[i];
      if (!e.view)
        continue;
      e.view->apply(*update, ++serial);
      if (onIncoming && visible(e) && o.get_id() == api::updateNewMessage::ID) {
        auto &message = *static_cast<const api::updateNewMessage &>(o).message_;
        if (auto incoming = e.view->incoming(message))
          onIncoming(*incoming);
      }
      auto refresh = [&](const auto &v) {
        if (e.chat() != v.chat_id_ || v.message_id_ <= 0)
          return;
        std::erase_if(pending, [&](auto &item) {
          const auto &t = item.second;
          return t.kind == Read::refresh && t.slot == i &&
                 t.message == v.message_id_;
        });
        if (pending.size() < 256)
          issue(Read::refresh, i,
                api::make_object<api::getMessage>(v.chat_id_, v.message_id_),
                v.message_id_);
      };
      if (o.get_id() == api::updateMessageContent::ID)
        refresh(static_cast<const api::updateMessageContent &>(o));
      if (o.get_id() == api::updateMessageEdited::ID)
        refresh(static_cast<const api::updateMessageEdited &>(o));
      // New reaction counts: re-fetch without hiding the current text.
      if (o.get_id() == api::updateMessageInteractionInfo::ID)
        refresh(static_cast<const api::updateMessageInteractionInfo &>(o));
    }
  }
};
} // namespace tg
