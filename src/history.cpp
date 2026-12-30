#include "platform.hpp"
#include "history.hpp"
#include <algorithm>
#include <condition_variable>
#include <cstdlib>
#include <sqlite3.h>
#include <stdexcept>
#include <sys/stat.h>
#include <unistd.h>
namespace tg {
namespace {
void check(int rc) {
  if (rc != SQLITE_OK)
    throw std::runtime_error("history storage failure");
}
struct Statement {
  sqlite3_stmt *s = nullptr;
  sqlite3_stmt **cache;
  Statement(sqlite3 *db, const char *sql, sqlite3_stmt **slot = nullptr)
      : cache(slot) {
    if (cache && *cache)
      s = *cache;
    else {
      check(sqlite3_prepare_v2(db, sql, -1, &s, nullptr));
      if (cache)
        *cache = s;
    }
  }
  Statement(const Statement &) = delete;
  ~Statement() {
    // Reset alone retains text and expiry values. Never carry either into a
    // deletion, hidden message or subsequent update.
    if (cache && sqlite3_reset(s) == SQLITE_OK &&
        sqlite3_clear_bindings(s) == SQLITE_OK)
      return;
    if (cache)
      *cache = nullptr;
    sqlite3_finalize(s);
  }
  void integer(int i, Id n) { check(sqlite3_bind_int64(s, i, n)); }
  void text(int i, std::string_view t) {
    // An empty view may have a null data pointer, which SQLite binds as
    // NULL (a tombstone). Captionless media must stay an empty string.
    check(sqlite3_bind_text(s, i, t.data() ? t.data() : "",
                            static_cast<int>(t.size()), SQLITE_TRANSIENT));
  }
};
std::mutex changeMutex;
std::condition_variable changeSignal;
unsigned long long changeCount = 0;
} // namespace
unsigned long long History::changes() {
  std::lock_guard guard(changeMutex);
  return changeCount;
}
void History::wakeWaiters() {
  {
    std::lock_guard guard(changeMutex);
    ++changeCount;
  }
  changeSignal.notify_all();
}
void History::awaitChange(unsigned long long seen,
                          std::chrono::milliseconds timeout) {
  std::unique_lock guard(changeMutex);
  changeSignal.wait_for(guard, timeout, [&] { return changeCount != seen; });
}
Id History::latest(Scope scope) {
  std::lock_guard guard(mutex);
  if (!authorized(scope))
    return 0;
  purgeLocked();
  Statement q(db, "SELECT max(id) FROM m WHERE body IS NOT NULL");
  return sqlite3_step(q.s) == SQLITE_ROW &&
                 sqlite3_column_type(q.s, 0) != SQLITE_NULL
             ? Id(sqlite3_column_int64(q.s, 0))
             : 0;
}
bool History::authorized(const Scope &s) const {
  Action read{{s, 0, Op::read, 0, false}, {}, {}, {}};
  return db && decide(rules, read, {}, 1) == Decision::ready;
}
Id History::unixSeconds() {
  auto time = std::chrono::duration_cast<std::chrono::seconds>(
                  std::chrono::system_clock::now().time_since_epoch())
                  .count();
  if (time <= 0)
    throw std::runtime_error("invalid system time");
  return Id(time);
}
void History::removeFiles(const std::string &path) {
  for (auto suffix : {"", "-wal", "-shm", "-journal"})
    unlink((path + suffix).c_str());
}
History::History(Rules r, Id ttl, unsigned rows, Id (*clock)(),
                 std::string path)
    : rules(r), lifetime(ttl), capacity(rows), clockSeconds(clock),
      file(std::move(path)) {
  if (!clock || (!rows && file.empty()) || rows > 1000000 ||
      ttl > 315360000)
    throw std::invalid_argument("invalid retention");
  int flags = SQLITE_OPEN_READWRITE | SQLITE_OPEN_CREATE |
              SQLITE_OPEN_NOFOLLOW | SQLITE_OPEN_FULLMUTEX;
  if (sqlite3_open_v2(file.empty() ? ":memory:" : file.c_str(), &db, flags,
                      nullptr) != SQLITE_OK) {
    sqlite3_close(db);
    db = nullptr;
    throw std::runtime_error("open history");
  }
  if (!file.empty())
    chmod(file.c_str(), 0600);
  if (!authorized(r.scope)) {
    revoke();
    return;
  }
  // change_message re-indexes only when the text or metadata really changed:
  // a reload resends known messages with a new sequence number, and
  // rewriting their index entries under the delivery lock stalled the
  // account loop into resynchronizing every chat.
  auto rc = sqlite3_exec(db, R"(
 PRAGMA temp_store=MEMORY;
 PRAGMA journal_mode=WAL;
 PRAGMA synchronous=NORMAL;
 CREATE TABLE IF NOT EXISTS m(id INTEGER PRIMARY KEY,seq INTEGER NOT NULL,body TEXT,expires INTEGER,meta TEXT,sent INTEGER);
 CREATE INDEX IF NOT EXISTS expiry ON m(expires) WHERE expires IS NOT NULL;
 CREATE INDEX IF NOT EXISTS byseq ON m(seq);
 CREATE TABLE IF NOT EXISTS loaded(id INTEGER PRIMARY KEY CHECK(id=1),cutoff INTEGER NOT NULL);
 CREATE TABLE IF NOT EXISTS applied(id INTEGER PRIMARY KEY CHECK(id=1),lifetime INTEGER NOT NULL);
 CREATE VIRTUAL TABLE IF NOT EXISTS ft USING fts5(body,extra,tokenize='trigram');
 CREATE TRIGGER IF NOT EXISTS add_message AFTER INSERT ON m WHEN new.body IS NOT NULL BEGIN
 INSERT INTO ft(rowid,body,extra) VALUES(new.id,new.body,coalesce(json_extract(new.meta,'$.file_name'),'')||' '||coalesce(json_extract(new.meta,'$.sender'),'')); END;
 CREATE TRIGGER IF NOT EXISTS remove_message AFTER DELETE ON m WHEN old.body IS NOT NULL BEGIN
 DELETE FROM ft WHERE rowid=old.id; END;
 DROP TRIGGER IF EXISTS change_message;
 CREATE TRIGGER change_message AFTER UPDATE OF body,meta ON m WHEN old.body IS NOT new.body OR old.meta IS NOT new.meta BEGIN
 DELETE FROM ft WHERE rowid=old.id;
 INSERT INTO ft(rowid,body,extra) SELECT new.id,new.body,coalesce(json_extract(new.meta,'$.file_name'),'')||' '||coalesce(json_extract(new.meta,'$.sender'),'') WHERE new.body IS NOT NULL; END;
 )",
                         nullptr, nullptr, nullptr);
  if (rc != SQLITE_OK) {
    revoke();
    check(rc);
  }
  if (file.empty())
    return;
  // Resume a saved store: continue sequences above the stored ones, note
  // the stored range, and re-date expiry for the current window.
  // Each answered from the primary key (walking from one end to the first
  // message with text) or the small seq index, instead of reading every
  // row: a full scan of a large store, cold from disk, took 2 s under the
  // account loop's lock and forced a resynchronization of every chat.
  {
    auto one = [&](const char *sql) {
      Statement q(db, sql);
      return sqlite3_step(q.s) == SQLITE_ROW ? Id(sqlite3_column_int64(q.s, 0))
                                             : Id(0);
    };
    top = one("SELECT id FROM m WHERE body IS NOT NULL ORDER BY id DESC LIMIT 1");
    seqBase = one("SELECT coalesce(max(seq),0) FROM m");
    newest = one("SELECT coalesce(max(id),0) FROM m");
    lowest = one("SELECT coalesce(min(id),0) FROM m");
    // Expiry depends only on the window: re-date only when it changed since
    // the last open (that update reads every row).
    if (one("SELECT coalesce((SELECT lifetime FROM applied WHERE id=1),-1)") ==
        Id(lifetime)) {
      nextExpiry = 0; // purge on first use
      return;
    }
  }
  // Touch only rows whose expiry changes (a window change), and never the
  // search index: re-indexing a large saved store on every open stalled the
  // account loop past its freshness limit and made it reconnect in a loop.
  Statement redate(db, lifetime ? "UPDATE m SET expires=sent+?1 WHERE body IS "
                                  "NOT NULL AND sent IS NOT NULL AND expires "
                                  "IS NOT sent+?1"
                                : "UPDATE m SET expires=NULL WHERE expires IS "
                                  "NOT NULL");
  if (lifetime)
    redate.integer(1, lifetime);
  if (sqlite3_step(redate.s) != SQLITE_DONE) {
    revoke();
    throw std::runtime_error("history expiry");
  }
  Statement mark(db, "INSERT INTO applied VALUES(1,?) ON CONFLICT(id) DO "
                     "UPDATE SET lifetime=excluded.lifetime");
  mark.integer(1, lifetime);
  if (sqlite3_step(mark.s) != SQLITE_DONE) {
    revoke();
    throw std::runtime_error("history expiry mark");
  }
  nextExpiry = 0; // purge on first use
}
// Lowest readable ID stored before this run. Computed on first use: it
// walks past rows without text (expired or deleted) from the bottom.
Id History::previousBottom() {
  std::lock_guard guard(mutex);
  if (!bottomKnown && db && !file.empty()) {
    Statement q(db, "SELECT id FROM m WHERE body IS NOT NULL AND id<=? "
                    "ORDER BY id LIMIT 1");
    q.integer(1, top);
    bottom = sqlite3_step(q.s) == SQLITE_ROW ? Id(sqlite3_column_int64(q.s, 0))
                                              : 0;
    bottomKnown = true;
  }
  return bottom;
}
bool History::loadedTo(Id cutoff) {
  std::lock_guard guard(mutex);
  if (!db || file.empty())
    return false;
  Statement q(db, "SELECT cutoff FROM loaded WHERE id=1");
  if (sqlite3_step(q.s) != SQLITE_ROW)
    return false;
  // Loaded to an earlier (or equal) point covers this window.
  return Id(sqlite3_column_int64(q.s, 0)) <= cutoff;
}
void History::markLoaded(Id cutoff) {
  std::lock_guard guard(mutex);
  if (!db || file.empty())
    return;
  Statement q(db, "INSERT INTO loaded VALUES(1,?) ON CONFLICT(id) DO UPDATE "
                  "SET cutoff=excluded.cutoff");
  q.integer(1, cutoff);
  if (sqlite3_step(q.s) != SQLITE_DONE)
    throw std::runtime_error("history load mark");
}
void History::releaseStatements() {
  sqlite3_finalize(upsert);
  sqlite3_finalize(countRows);
  sqlite3_finalize(current);
  upsert = countRows = current = nullptr;
}
History::~History() {
  releaseStatements();
  sqlite3_close(db);
}
void History::revoke() {
  std::lock_guard guard(mutex);
  invalidate();
  rules.visibility = Mode::hidden;
  if (db) {
    releaseStatements();
    sqlite3_close_v2(db);
    db = nullptr;
  }
  // A revoked chat's saved messages must not outlive the decision.
  if (!file.empty())
    removeFiles(file);
}
Id History::purgeLocked() {
  if (!lifetime)
    return 0;
  latestTime = std::max(latestTime, clockSeconds());
  if (!latestTime || latestTime > INT64_MAX - lifetime)
    throw std::runtime_error("invalid history clock");
  if (latestTime < nextExpiry)
    return latestTime;
  invalidate();
  Statement clear(db, "UPDATE m SET body=NULL,expires=NULL,meta=NULL,sent=NULL "
                      "WHERE expires<=?");
  clear.integer(1, latestTime);
  if (sqlite3_step(clear.s) != SQLITE_DONE)
    throw std::runtime_error("history expiry");
  Statement next(db, "SELECT min(expires) FROM m WHERE expires IS NOT NULL");
  if (sqlite3_step(next.s) != SQLITE_ROW)
    throw std::runtime_error("history expiry");
  nextExpiry = sqlite3_column_type(next.s, 0) == SQLITE_NULL
                   ? UINT64_MAX
                   : Id(sqlite3_column_int64(next.s, 0));
  return latestTime;
}
std::optional<std::string> History::target(Scope scope, Id message) {
  std::lock_guard guard(mutex);
  if (!authorized(scope) || message <= floorId || message > INT64_MAX)
    return {};
  purgeLocked();
  Statement q(db, "SELECT body FROM m WHERE id=? AND body IS NOT NULL");
  q.integer(1, message);
  if (sqlite3_step(q.s) != SQLITE_ROW)
    return {};
  auto body = sqlite3_column_text(q.s, 0);
  if (!body)
    return {};
  return std::string(reinterpret_cast<const char *>(body),
                     sqlite3_column_bytes(q.s, 0));
}
void History::sweep() {
  std::lock_guard guard(mutex);
  if (db)
    purgeLocked();
}
void History::trimLocked() {
  if (!capacity)
    return; // saved stores keep everything in the window
  // Keep newer IDs, including tombstones. The floor rejects delayed
  // refresh results even after the corresponding tombstone has been pruned.
  Statement count(db, "SELECT count(*) FROM m", &countRows);
  if (sqlite3_step(count.s) != SQLITE_ROW)
    throw std::runtime_error("history size");
  if (sqlite3_column_int64(count.s, 0) <= capacity)
    return;
  Statement first(db, "SELECT min(id) FROM m");
  if (sqlite3_step(first.s) != SQLITE_ROW)
    throw std::runtime_error("history floor");
  auto oldest = Id(sqlite3_column_int64(first.s, 0));
  Statement trim(db, "DELETE FROM m WHERE id=?");
  trim.integer(1, oldest);
  if (sqlite3_step(trim.s) != SQLITE_DONE)
    throw std::runtime_error("history trim");
  floorId = oldest;
}
bool History::update(Scope scope, Id message, Id seq,
                     std::optional<std::string_view> body, Id sent,
                     std::string_view meta, bool keepCursors) {
  std::lock_guard guard(mutex);
  if (!authorized(scope) || message <= floorId || !seq || message > INT64_MAX ||
      seq > INT64_MAX - seqBase)
    return false;
  seq += seqBase;
  const auto now = purgeLocked();
  if (lifetime && (!sent || sent > now || now - sent >= lifetime))
    body.reset();
  if (body && (body->size() > 16384 || body->find('\0') != body->npos))
    body.reset();
  // A refresh that changes nothing (the same text, metadata and date, as
  // when saved messages are checked after a restart) keeps cursors and the
  // cached page; an edit or deletion invalidates them as before.
  bool unchanged = false;
  {
    bool keepMeta = body && !meta.empty() && meta.size() <= 4096 &&
                    meta.front() == '{';
    Statement old(db, "SELECT body,meta,sent FROM m WHERE id=?", &current);
    old.integer(1, message);
    if (sqlite3_step(old.s) == SQLITE_ROW) {
      auto column = [&](int i) -> std::optional<std::string_view> {
        if (sqlite3_column_type(old.s, i) == SQLITE_NULL)
          return std::nullopt;
        return std::string_view(
            reinterpret_cast<const char *>(sqlite3_column_text(old.s, i)),
            size_t(sqlite3_column_bytes(old.s, i)));
      };
      auto oldSent = sqlite3_column_type(old.s, 2) == SQLITE_NULL
                         ? Id(0)
                         : Id(sqlite3_column_int64(old.s, 2));
      unchanged = column(0) == body &&
                  column(1) == (keepMeta ? std::optional(meta) : std::nullopt) &&
                  oldSent == (body ? sent : 0);
    }
  }
  Statement q(db,
              "INSERT INTO m VALUES(?,?,?,?,?,?) ON CONFLICT(id) DO UPDATE SET "
              "seq=excluded.seq,body=excluded.body,expires=excluded."
              "expires,meta=excluded.meta,sent=excluded.sent WHERE "
              "excluded.seq>m.seq",
              &upsert);
  q.integer(1, message);
  q.integer(2, seq);
  if (body)
    q.text(3, *body);
  if (body && lifetime)
    q.integer(4, sent + lifetime);
  if (body && !meta.empty() && meta.size() <= 4096 && meta.front() == '{')
    q.text(5, meta);
  if (body && sent)
    q.integer(6, sent);
  if (sqlite3_step(q.s) != SQLITE_DONE)
    throw std::runtime_error("update history");
  if (!sqlite3_changes(db))
    return false;
  if (unchanged)
    return true;
  if (keepCursors) {
    hot.clear(); // the cached first page holds content
    hot_limit = 0;
  } else
    invalidate();
  if (body && lifetime)
    nextExpiry = std::min(nextExpiry, sent + lifetime);
  trimLocked();
  wakeWaiters();
  return true;
}
std::optional<std::string>
History::read(Scope scope, std::optional<std::string_view> query,
              unsigned limit, std::string_view cursor, Encoder encode) {
  std::lock_guard guard(mutex);
  if (!authorized(scope) || !limit || limit > 100)
    return {};
  purgeLocked();
  if (!query && cursor.empty() && hot_limit == limit && hot_encoder == encode)
    return hot;
  Id before = 0;
  auto now = std::chrono::steady_clock::now();
  while (!pages.empty() && pages.front().expires <= now)
    pages.pop_front();
  if (!cursor.empty()) {
    auto it = std::find_if(pages.begin(), pages.end(), [&](const auto &p) {
      return p.token == cursor && p.limit == limit &&
             p.filter == query.value_or("");
    });
    if (it == pages.end())
      return {};
    before = it->before;
  }
  std::string sql =
      "SELECT json_patch(json_object('id',cast(id as text),'text',body),"
      "coalesce(meta,'{}')),id "
      "FROM m WHERE body IS NOT NULL";
  std::string value;
  if (query) {
    if (query->empty() || query->size() > 256 ||
        query->find('\0') != query->npos)
      return {};
    auto n = std::count_if(query->begin(), query->end(),
                           [](unsigned char c) { return (c & 192) != 128; });
    if (n < 3) {
      sql += " AND instr(lower(body),lower(?2))>0";
      value = *query;
    } else {
      sql += " AND id IN (SELECT rowid FROM ft WHERE ft MATCH ?2)";
      value = "\"";
      for (auto c : *query) {
        if (c == '"')
          value += '"';
        value += c;
      }
      value += '"';
    }
  }
  if (before)
    sql += " AND id<?3";
  sql += " ORDER BY id DESC LIMIT ?1";
  Statement q(db, sql.c_str());
  q.integer(1, limit + 1);
  if (before)
    q.integer(3, before);
  Id last = 0;
  if (query)
    q.text(2, value);
  std::string result = R"({"messages":[)";
  int rc;
  unsigned count = 0;
  while ((rc = sqlite3_step(q.s)) == SQLITE_ROW) {
    auto row = sqlite3_column_text(q.s, 0);
    auto size = sqlite3_column_bytes(q.s, 0);
    if (!row)
      throw std::runtime_error("invalid row");
    if (count == limit || result.size() + size > 300000)
      break;
    last = sqlite3_column_int64(q.s, 1);
    if (count++)
      result += ',';
    result.append(reinterpret_cast<const char *>(row), size);
  }
  if (rc != SQLITE_DONE && rc != SQLITE_ROW)
    throw std::runtime_error("read history");
  if (rc == SQLITE_ROW) {
    unsigned char bytes[16];
    platform::randomBytes(bytes, sizeof bytes);
    std::string token;
    constexpr char hex[] = "0123456789abcdef";
    for (auto b : bytes) {
      token += hex[b >> 4];
      token += hex[b & 15];
    }
    if (pages.size() >= 128)
      pages.pop_front();
    pages.push_back({token, std::string(query.value_or("")), last, limit,
                     now + std::chrono::minutes(2)});
    result += R"(],"more":true,"cursor":")" + token + R"("})";
  } else {
    result += "]}";
  }
  if (encode)
    result = encode(result);
  if (rc == SQLITE_DONE && !query && !before && result.size() <= 65536) {
    hot = result;
    hot_limit = limit;
    hot_encoder = encode;
  }
  return result;
}
void History::markAgent(Id message) {
  std::lock_guard guard(mutex);
  if (!db || message > INT64_MAX)
    return;
  Statement q(db, "UPDATE m SET meta=json_set(coalesce(meta,'{}'),'$.sent_by',"
                  "'agent') WHERE id=? AND body IS NOT NULL");
  q.integer(1, message);
  if (sqlite3_step(q.s) != SQLITE_DONE)
    throw std::runtime_error("mark history");
  if (sqlite3_changes(db))
    invalidate();
}
Id History::oldest() {
  std::lock_guard guard(mutex);
  if (!db)
    return 0;
  Statement q(db, "SELECT min(sent) FROM m WHERE body IS NOT NULL");
  return sqlite3_step(q.s) == SQLITE_ROW &&
                 sqlite3_column_type(q.s, 0) != SQLITE_NULL
             ? Id(sqlite3_column_int64(q.s, 0))
             : 0;
}
namespace {
// SQLite's memory statistics take one global lock on every allocation, which
// serializes searches running on many chats at once. Nothing reads them.
// Must run before SQLite initializes; later it is refused harmlessly.
[[maybe_unused]] const int noMemoryStatistics =
    sqlite3_config(SQLITE_CONFIG_MEMSTATUS, 0);
// One search, as SQL pieces: the FTS match (ranked), the filters on the
// message row and their bound values (?5 onwards; ?1 match, ?2 after,
// ?3 before, ?4 limit).
struct SearchPlan {
  bool ranked = false, stream = false;
  std::string match, where;
  std::vector<std::string> binds;
};
std::optional<SearchPlan> planSearch(const SearchOptions &o) {
  SearchPlan p;
  // Trigram matching needs three characters; shorter terms use substring
  // checks on the same text so "MM" or "앱" still work.
  std::vector<std::string> longTerms, shortTerms;
  for (auto &t : o.terms) {
    if (t.empty() || t.size() > 256 || t.find('\0') != t.npos)
      return {};
    auto chars = std::count_if(
        t.begin(), t.end(), [](unsigned char c) { return (c & 192) != 128; });
    (chars >= 3 ? longTerms : shortTerms).push_back(t);
  }
  p.ranked = !longTerms.empty() && !(o.any && !shortTerms.empty());
  if (p.ranked)
    for (auto &t : longTerms) {
      if (!p.match.empty())
        p.match += o.any ? " OR " : " AND ";
      p.match += '"';
      for (char c : t)
        p.match += c == '"' ? std::string("\"\"") : std::string(1, c);
      p.match += '"';
    }
  std::string text = "(coalesce(m.body,'')||' "
                     "'||coalesce(json_extract(m.meta,'$.file_name'),'')||' "
                     "'||coalesce(json_extract(m.meta,'$.sender'),''))";
  auto &where = p.where;
  auto &binds = p.binds;
  where = " AND m.body IS NOT NULL";
  auto loose = p.ranked ? shortTerms : o.terms;
  if (!loose.empty()) {
    where += " AND (";
    for (size_t i = 0; i < loose.size(); ++i) {
      if (i)
        where += o.any ? " OR " : " AND ";
      binds.push_back(loose[i]);
      where += "instr(lower(" + text + "),lower(?" +
               std::to_string(binds.size() + 4) + "))>0";
    }
    where += ")";
  }
  if (o.media == "pdf")
    where += " AND (json_extract(m.meta,'$.mime_type')='application/pdf' OR "
             "lower(json_extract(m.meta,'$.file_name')) LIKE '%.pdf')";
  else if (o.media == "link")
    where += " AND (m.meta LIKE '%\"type\":\"url\"%' OR m.meta LIKE "
             "'%\"type\":\"link\"%')";
  else if (!o.media.empty()) {
    binds.push_back(o.media);
    where += " AND json_extract(m.meta,'$.media')=?" +
             std::to_string(binds.size() + 4);
  }
  if (!o.sender.empty()) {
    binds.push_back(o.sender);
    auto n = std::to_string(binds.size() + 4);
    where += " AND (json_extract(m.meta,'$.sender_id')=?" + n +
             " OR "
             "instr(lower(coalesce(json_extract(m.meta,'$.sender'),'')),lower(?" +
             n + "))>0)";
  }
  p.stream = o.afterId || o.uptoId;
  if (p.stream) {
    if (o.afterId > INT64_MAX || o.uptoId > INT64_MAX)
      return {};
    where += " AND m.id>" + std::to_string(o.afterId);
    if (o.uptoId)
      where += " AND m.id<=" + std::to_string(o.uptoId);
  }
  if (o.incomingOnly)
    where += " AND coalesce(json_extract(m.meta,'$.outgoing'),0)=0";
  if (o.after)
    where += " AND m.sent>=?2";
  if (o.before)
    where += " AND m.sent<?3";
  return p;
}
// The result JSON: id, text, snippet when ranked, then the stored metadata.
const char *hitJson(bool ranked) {
  return ranked ? "json_patch(json_object('id',cast(m.id as text),'text',"
                  "m.body,'snippet',snippet(ft,-1,'[',']','…',64)),"
                  "coalesce(m.meta,'{}'))"
                : "json_patch(json_object('id',cast(m.id as text),'text',"
                  "m.body),coalesce(m.meta,'{}'))";
}
} // namespace
std::optional<std::vector<RankedHit>>
History::rankLocked(Scope scope, const SearchOptions &o) {
  if (!authorized(scope) || !o.limit || o.limit > 200)
    return {};
  purgeLocked();
  auto p = planSearch(o);
  if (!p)
    return {};
  std::string sql;
  if (p->ranked) {
    // Rank from the index alone, then read the dates of the top rows only.
    // The index holds only messages with text (the triggers add a row when
    // body is set and drop it when body is cleared), so without other
    // filters no message row is needed to rank.
    bool plain = p->where == " AND m.body IS NOT NULL";
    std::string order = p->stream ? "ft.rowid ASC"
                        : !o.recent ? "2, ft.rowid"
                                    : "ft.rowid DESC";
    std::string outer = p->stream ? "top.id ASC"
                        : !o.recent ? "top.r, top.id"
                                    : "top.id DESC";
    sql = std::string("WITH top(id,r) AS (SELECT ft.rowid,bm25(ft,1.0,2.0) "
                      "FROM ft") +
          (plain ? "" : " JOIN m ON m.id=ft.rowid") + " WHERE ft MATCH ?1" +
          (plain ? "" : p->where) + " ORDER BY " + order +
          " LIMIT ?4) SELECT top.id,top.r,coalesce(m.sent,0) FROM top JOIN m "
          "ON m.id=top.id ORDER BY " +
          outer;
  } else {
    sql = "SELECT m.id,0.0,coalesce(m.sent,0) FROM m WHERE 1" + p->where +
          (p->stream ? " ORDER BY m.id ASC LIMIT ?4"
                     : " ORDER BY m.id DESC LIMIT ?4");
  }
  Statement q(db, sql.c_str());
  if (p->ranked)
    q.text(1, p->match);
  if (o.after)
    q.integer(2, o.after);
  if (o.before)
    q.integer(3, o.before);
  q.integer(4, o.limit);
  for (size_t i = 0; i < p->binds.size(); ++i)
    q.text(int(i + 5), p->binds[i]);
  std::vector<RankedHit> hits;
  int rc;
  while ((rc = sqlite3_step(q.s)) == SQLITE_ROW)
    hits.push_back({sqlite3_column_double(q.s, 1),
                    Id(sqlite3_column_int64(q.s, 2)),
                    Id(sqlite3_column_int64(q.s, 0))});
  if (rc != SQLITE_DONE)
    throw std::runtime_error("search history");
  return hits;
}
std::vector<std::string> History::renderLocked(Scope scope,
                                               const SearchOptions &o,
                                               const std::vector<Id> &ids) {
  std::vector<std::string> out(ids.size());
  auto p = planSearch(o);
  if (ids.empty() || !p || !authorized(scope))
    return out;
  std::string list;
  for (auto id : ids) {
    if (id > INT64_MAX)
      return out;
    list += (list.empty() ? "" : ",") + std::to_string(id);
  }
  // The snippet needs the same match as the ranking.
  std::string sql = std::string("SELECT m.id,") + hitJson(p->ranked) +
                    (p->ranked ? " FROM m JOIN ft ON ft.rowid=m.id WHERE ft "
                                 "MATCH ?1 AND m.id IN (" +
                                     list + ")"
                               : " FROM m WHERE m.id IN (" + list + ")");
  Statement q(db, sql.c_str());
  if (p->ranked)
    q.text(1, p->match);
  int rc;
  while ((rc = sqlite3_step(q.s)) == SQLITE_ROW) {
    auto id = Id(sqlite3_column_int64(q.s, 0));
    auto row = sqlite3_column_text(q.s, 1);
    if (!row)
      continue;
    for (size_t i = 0; i < ids.size(); ++i)
      if (ids[i] == id)
        out[i].assign(reinterpret_cast<const char *>(row),
                      sqlite3_column_bytes(q.s, 1));
  }
  if (rc != SQLITE_DONE)
    throw std::runtime_error("search history");
  return out;
}
std::optional<std::vector<RankedHit>> History::rankTop(Scope scope,
                                                       const SearchOptions &o) {
  std::lock_guard guard(mutex);
  return rankLocked(scope, o);
}
std::vector<std::string> History::render(Scope scope, const SearchOptions &o,
                                         const std::vector<Id> &ids) {
  std::lock_guard guard(mutex);
  return renderLocked(scope, o, ids);
}
std::optional<std::vector<SearchHit>> History::search(Scope scope,
                                                      const SearchOptions &o) {
  std::lock_guard guard(mutex);
  auto ranked = rankLocked(scope, o);
  if (!ranked)
    return {};
  std::vector<Id> ids;
  for (auto &h : *ranked)
    ids.push_back(h.id);
  auto json = renderLocked(scope, o, ids);
  std::vector<SearchHit> hits;
  for (size_t i = 0; i < ranked->size(); ++i)
    if (!json[i].empty())
      hits.push_back({(*ranked)[i].rank, (*ranked)[i].sent, std::move(json[i]),
                      (*ranked)[i].id});
  return hits;
}
} // namespace tg
