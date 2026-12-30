#pragma once
#include "policy.hpp"
#include <chrono>
#include <deque>
#include <mutex>
#include <string>
#include <vector>
struct sqlite3;
struct sqlite3_stmt;
namespace tg {
// Each instance holds one authorized scope. Updates use a monotonic source
// sequence, not wall time. A null body tombstones a deletion or filtered edit.
using Encoder = std::string (*)(std::string_view);
// Ranked search over one scope. Terms match text, captions, file names and
// sender names (trigram index, so Korean and Chinese work without spaces).
struct SearchOptions {
  std::vector<std::string> terms; // empty: filters only, newest first
  bool any = false;               // any term instead of all terms
  std::string media;  // photo, video, document, voice, ... or "pdf", "link"
  std::string sender; // sender ID or part of a sender name
  Id after = 0, before = 0; // Unix seconds, inclusive / exclusive
  bool recent = false;      // newest first instead of relevance
  unsigned limit = 20;
  // Stream mode (either set): messages with afterId < id <= uptoId, oldest
  // first, unranked. incomingOnly drops this account's own messages.
  Id afterId = 0, uptoId = 0;
  bool incomingOnly = false;
};
// The ranking step of a search: enough to merge across chats before any
// result text is built.
struct RankedHit {
  double rank; // lower is better (BM25); 0 when not ranked
  Id sent;
  Id id;
};
struct SearchHit {
  double rank; // lower is better (BM25); 0 when not ranked
  Id sent;
  std::string json;
  Id id = 0;
};
class History {
  std::optional<std::vector<RankedHit>> rankLocked(Scope,
                                                   const SearchOptions &);
  std::vector<std::string> renderLocked(Scope, const SearchOptions &,
                                        const std::vector<Id> &);
  Encoder hot_encoder = nullptr;
  mutable std::mutex mutex;
  Rules rules;
  Id lifetime, floorId = 0, nextExpiry = UINT64_MAX, latestTime = 0;
  unsigned capacity;
  Id (*clockSeconds)();
  Id purgeLocked();
  void trimLocked();
  struct Page {
    std::string token, filter;
    Id before;
    unsigned limit;
    std::chrono::steady_clock::time_point expires;
  };
  std::deque<Page> pages;
  std::string hot;
  unsigned hot_limit = 0;
  void invalidate() {
    hot.clear();
    hot_limit = 0;
    pages.clear();
  }
  sqlite3 *db = nullptr;
  sqlite3_stmt *upsert = nullptr, *countRows = nullptr, *current = nullptr;
  // Saved on disk when set (production): no row cap, survives restarts and
  // is deleted on revoke. Empty: in memory, as in the test modes.
  std::string file;
  Id seqBase = 0; // stored sequences continue above the previous run's
  Id top = 0, bottom = 0; // highest and lowest ID stored before this run
  // Highest and lowest ID of any kind stored before this run, service and
  // other unreadable messages included (they are stored without a body).
  Id newest = 0, lowest = 0;
  bool bottomKnown = false; // `bottom` is computed on first use
  void releaseStatements();
  bool authorized(const Scope &) const;

public:
  static Id unixSeconds();
  // rows 0 means no cap (saved stores only).
  explicit History(Rules, Id lifetimeSeconds = 0, unsigned rows = 1024,
                   Id (*clock)() = unixSeconds, std::string path = {});
  bool saved() const { return !file.empty(); }
  // Range stored by earlier runs, for resuming the history load.
  Id previousTop() const { return top; }
  Id previousBottom();
  Id previousNewest() const { return newest; }
  Id previousOldest() const { return lowest; }
  // Whether an earlier run loaded everything back to `cutoff` (Unix
  // seconds, 0 = the chat start). Widening the window clears it.
  bool loadedTo(Id cutoff);
  void markLoaded(Id cutoff);
  static void removeFiles(const std::string &path);
  void sweep();
  ~History();
  History(const History &) = delete;
  History &operator=(const History &) = delete;
  // `meta` is a JSON object merged into the message when read (sender,
  // date, reply, forward, media). It is dropped with the body.
  // `keepCursors`: a check of a saved message after a restart; cursors
  // (only an ID to continue below) stay valid even when it changed.
  bool update(Scope, Id message, Id sequence,
              std::optional<std::string_view> text, Id sent = 0,
              std::string_view meta = {}, bool keepCursors = false);
  bool permits(Scope actor) const {
    std::lock_guard guard(mutex);
    return authorized(actor);
  }
  void revoke();
  std::optional<std::string> target(Scope, Id message);
  std::optional<std::string>
  read(Scope, std::optional<std::string_view> query = {}, unsigned limit = 50,
       std::string_view cursor = {}, Encoder encode = nullptr);
  std::optional<std::vector<SearchHit>> search(Scope, const SearchOptions &);
  // search() in two steps, for merging many chats: rank (cheap), then build
  // the result JSON for the chosen ids only (same order, "" if gone).
  std::optional<std::vector<RankedHit>> rankTop(Scope, const SearchOptions &);
  std::vector<std::string> render(Scope, const SearchOptions &,
                                  const std::vector<Id> &ids);
  // Oldest cached message time (Unix seconds), 0 when empty.
  Id oldest();
  // Highest readable message ID, 0 when empty or not authorized.
  Id latest(Scope);
  // Process-wide change counter for waiters: bumped on every stored change.
  static unsigned long long changes();
  // Wait until changes() differs from `seen` or the timeout passes.
  static void awaitChange(unsigned long long seen,
                          std::chrono::milliseconds timeout);
  static void wakeWaiters(); // shutdown or roster change
  // Mark a cached message as sent by an agent (sets meta.sent_by).
  void markAgent(Id message);
};
} // namespace tg
