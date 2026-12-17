#include "outbox.hpp"
#include "upload.hpp"
#include <CommonCrypto/CommonDigest.h>
#include <filesystem>
#include <sqlite3.h>
#include <stdexcept>
namespace tg {
namespace {
void ensure(bool ok) {
  if (!ok)
    throw std::runtime_error("outbox storage error");
}
struct Query {
  sqlite3_stmt *s = nullptr;
  Query(sqlite3 *db, const char *sql) {
    ensure(sqlite3_prepare_v2(db, sql, -1, &s, nullptr) == SQLITE_OK);
  }
  Query(const Query &) = delete;
  ~Query() { sqlite3_finalize(s); }
  void bind(int pos, Id n) {
    ensure(n <= INT64_MAX && sqlite3_bind_int64(s, pos, n) == SQLITE_OK);
  }
  void bind(int pos, const std::string &v) {
    ensure(sqlite3_bind_text(s, pos, v.data(), int(v.size()),
                             SQLITE_TRANSIENT) == SQLITE_OK);
  }
  bool row() {
    int rc = sqlite3_step(s);
    ensure(rc == SQLITE_ROW || rc == SQLITE_DONE);
    return rc == SQLITE_ROW;
  }
};
std::string peerKey(Scope s) {
  return std::to_string(s.account) + "/" + std::to_string(int(s.kind)) + "/" +
         std::to_string(s.peer);
}
std::string prefix(Scope s) {
  return std::to_string(s.account) + "/" + std::to_string(s.principal) + "/";
}
std::string domain(Scope s) {
  return prefix(s) + std::to_string(int(s.kind)) + "/" +
         std::to_string(s.peer) + "/" + std::to_string(s.topic) + "/" +
         std::to_string(s.revision);
}
} // namespace
std::string fingerprint(const Action &a) {
  auto &t = a.task;
  std::string s = "tgairlock-action-v1/" + domain(t.scope) + "/" +
                  std::to_string(t.id) + "/" + std::to_string(int(t.op)) + "/" +
                  std::to_string(t.target) + "/" + std::to_string(t.upload) +
                  "/";
  if (t.photo)
    s += "photo/";
  for (auto p : {&a.text, &a.file_name}) {
    if (p->size() > 64 * 1024 * 1024)
      throw std::length_error("action too large");
    s += std::to_string(p->size()) + ":";
    s += *p;
  }
  if (a.bytes.size() > 64 * 1024 * 1024)
    throw std::length_error("action too large");
  s += std::to_string(a.bytes.size()) + ":";
  // Preserve the v1 length-prefixed wire image without building a second
  // multi-megabyte string for the file and suffix.
  CC_SHA256_CTX hash;
  if (!a.bytes.empty()) {
    CC_SHA256_Init(&hash);
    CC_SHA256_Update(&hash, s.data(), CC_LONG(s.size()));
    CC_SHA256_Update(&hash, a.bytes.data(), CC_LONG(a.bytes.size()));
    s.clear();
  }
  if (a.replyContext) {
    if (a.replyContext->size() > 16384)
      throw std::length_error("reply context too large");
    s += "reply/" + std::to_string(a.replyContext->size()) + ":" +
         *a.replyContext;
  }
  if (!a.format.empty()) {
    if (a.format.size() > 1024)
      throw std::length_error("format too large");
    s += "format/" + a.format;
  }
  if (a.triggerSender)
    s += "sender/" + std::to_string(a.triggerSender);
  // Later additions, absent from older actions so their fingerprints keep.
  if (t.media != Media::document)
    s += "media/" + std::to_string(int(t.media));
  if (t.source != Scope{})
    s += "from/" + domain(t.source);
  if (!a.sticker.empty() || !a.stickerEmoji.empty()) {
    if (a.sticker.size() > 256 || a.stickerEmoji.size() > 64)
      throw std::length_error("sticker too large");
    s += "sticker/" + std::to_string(a.sticker.size()) + ":" + a.sticker +
         std::to_string(a.stickerEmoji.size()) + ":" + a.stickerEmoji;
  }
  if (a.scheduleAt)
    s += "schedule/" + std::to_string(a.scheduleAt);
  if (a.bytes.empty())
    return sha256(s);
  if (!s.empty())
    CC_SHA256_Update(&hash, s.data(), CC_LONG(s.size()));
  unsigned char digest[CC_SHA256_DIGEST_LENGTH];
  CC_SHA256_Final(digest, &hash);
  return hexString(digest, sizeof digest);
}
Outbox::Outbox(const char *path, Rules r, Transport t, BeginCheck check,
               bool primary, Store store, std::string_view pilotOwner)
    : rules(r), dispatch(std::move(t)), beginCheck(std::move(check)),
      coordinator(primary),
      ownerBinding(pilotOwner.empty() ? "" : "/owner/" + sha256(pilotOwner)) {
  ensure((store == Store::standard) == pilotOwner.empty());
  try {
    ensure(sqlite3_open_v2(
               path, &db,
               SQLITE_OPEN_READWRITE |
                   (store == Store::existingPilot ? 0 : SQLITE_OPEN_CREATE) |
                   SQLITE_OPEN_NOFOLLOW,
               nullptr) == SQLITE_OK);
    // A single exclusive owner recovers abandoned work. Never reuse an owner
    // grant across process lifetimes or retry an ambiguous network submission.
    ensure(sqlite3_exec(db, R"(
 PRAGMA locking_mode=EXCLUSIVE;
 PRAGMA synchronous=FULL;
 PRAGMA fullfsync=ON;
 BEGIN EXCLUSIVE;
 )",
                        nullptr, nullptr, nullptr) == SQLITE_OK);
    bool fresh = false;
    // Refuse unrelated files and unknown schema versions before any migration.
    {
      Query meta(
          db, "SELECT application_id,user_version,(SELECT count(*) FROM "
              "sqlite_schema) FROM pragma_application_id,pragma_user_version");
      ensure(meta.row());
      int app = sqlite3_column_int(meta.s, 0),
          version = sqlite3_column_int(meta.s, 1);
      fresh = version == 0;
      if (store != Store::standard)
        ensure(fresh == (store == Store::newPilot) && version != 1);
      // Version 3 is a temporary, incompatible state. Older workers reject
      // the file rather than serving partially revoked scopes on rollback.
      revoking = coordinator && version == 3;
      ensure((app == 0 && version == 0 && !sqlite3_column_int(meta.s, 2)) ||
             (app == 1413958978 && (version == 1 || version == 2 || revoking)));
    }
    if (store == Store::existingPilot) {
      // Never let CREATE IF NOT EXISTS erase evidence of a lost stop or
      // action ledger by silently substituting an empty table.
      Query tables(db, "SELECT count(*) FROM sqlite_schema WHERE type='table' "
                       "AND name IN ('actions','policy','triggers','stopped',"
                       "'quota_link')");
      ensure(tables.row() && sqlite3_column_int(tables.s, 0) == 5);
    }
    if (fresh)
      ensure(sqlite3_exec(db, "PRAGMA user_version=1", nullptr, nullptr,
                          nullptr) == SQLITE_OK);
    ensure(sqlite3_exec(db, R"(
 PRAGMA application_id=1413958978;
 CREATE TABLE IF NOT EXISTS actions(k TEXT PRIMARY KEY,scope TEXT NOT NULL,digest TEXT NOT NULL,state INTEGER NOT NULL,receipt INTEGER NOT NULL);
 CREATE TABLE IF NOT EXISTS policy(singleton INTEGER PRIMARY KEY CHECK(singleton=1),identity TEXT NOT NULL,revision INTEGER NOT NULL,permissions TEXT NOT NULL);
 CREATE TABLE IF NOT EXISTS triggers(message INTEGER PRIMARY KEY,at INTEGER NOT NULL);
 CREATE INDEX IF NOT EXISTS trigger_times ON triggers(at);
 CREATE TABLE IF NOT EXISTS stopped(singleton INTEGER PRIMARY KEY CHECK(singleton=1));
 )",
                        nullptr, nullptr, nullptr) == SQLITE_OK);
    // One pilot database per destination. Keep history atomic with the action,
    // including recovery transitions and bulk cancellations.
    if (store != Store::standard)
      ensure(sqlite3_exec(db, R"(
 CREATE TABLE IF NOT EXISTS action_history(seq INTEGER PRIMARY KEY, at INTEGER NOT NULL, k TEXT NOT NULL, state INTEGER NOT NULL, receipt INTEGER NOT NULL);
 CREATE TRIGGER IF NOT EXISTS history_insert AFTER INSERT ON actions BEGIN
   INSERT INTO action_history VALUES(NULL,strftime('%s','now'),NEW.k,NEW.state,CASE WHEN NEW.state=8 THEN NEW.receipt ELSE 0 END);
 END;
 CREATE TRIGGER IF NOT EXISTS history_update AFTER UPDATE OF state ON actions WHEN NEW.state<>OLD.state BEGIN
   INSERT INTO action_history VALUES(NULL,strftime('%s','now'),NEW.k,NEW.state,CASE WHEN NEW.state=8 THEN NEW.receipt ELSE 0 END);
 END;
 CREATE TRIGGER IF NOT EXISTS history_limit AFTER INSERT ON action_history BEGIN
   DELETE FROM action_history WHERE seq<=NEW.seq-32;
 END;
 )",
                          nullptr, nullptr, nullptr) == SQLITE_OK);
    ensure(sqlite3_exec(db, R"(
 UPDATE actions SET state=5 WHERE state IN(2,3,11);
 UPDATE actions SET state=7 WHERE state IN(6,10);
 )",
                        nullptr, nullptr, nullptr) == SQLITE_OK);
    // Persist even untouched defaults. A quota link alone is shared by
    // siblings and cannot detect a copied database from another topic.
    if (store == Store::newPilot) {
      std::string modes;
      for (auto m : {r.visibility, r.send, r.reply, r.react, r.upload})
        modes += char('0' + int(m));
      Query insert(db, "INSERT INTO policy VALUES(1,?,?,?)");
      insert.bind(1, domain(r.scope) + ownerBinding);
      insert.bind(2, r.scope.revision);
      insert.bind(3, modes);
      ensure(!insert.row());
    }
    Query saved(
        db,
        "SELECT identity,revision,permissions FROM policy WHERE singleton=1");
    bool hasPolicy = saved.row();
    ensure(hasPolicy || store == Store::standard);
    if (hasPolicy) {
      auto identity = domain(r.scope) + ownerBinding;
      ensure(sqlite3_column_bytes(saved.s, 0) == int(identity.size()) &&
             identity == reinterpret_cast<const char *>(
                             sqlite3_column_text(saved.s, 0)));
      auto revision = sqlite3_column_int64(saved.s, 1);
      ensure(revision > 0);
      rules.scope.revision = revision;
      ensure(sqlite3_column_bytes(saved.s, 2) == 5);
      auto modes = sqlite3_column_text(saved.s, 2);
      for (int i = 0; i < 5; i++)
        ensure(modes[i] >= '0' && modes[i] <= '4');
      rules.visibility = Mode(modes[0] - '0');
      rules.send = Mode(modes[1] - '0');
      rules.reply = Mode(modes[2] - '0');
      rules.react = Mode(modes[3] - '0');
      rules.upload = Mode(modes[4] - '0');
    }
    ensure(sqlite3_exec(db, "COMMIT", nullptr, nullptr, nullptr) == SQLITE_OK);
    Query q(db, "SELECT 1 FROM stopped");
    stopped = q.row();
    ensure(!revoking || stopped);
    openQuota(path);
  } catch (...) {
    sqlite3_close(quota);
    sqlite3_close(db);
    throw;
  }
}
Outbox::~Outbox() {
  sqlite3_close(quota);
  sqlite3_close(db);
}

// File-backed scopes for the same account live in one worker directory.
// Keep a separate connection so exclusive outbox recovery never holds the
// shared quota lock across requests.
void Outbox::openQuota(const char *path) {
  auto file = std::string_view(path) == ":memory:"
                  ? std::filesystem::path(path)
                  : std::filesystem::path(path).parent_path() /
                        "automatic-quota.sqlite";
  Query version(db, "PRAGMA user_version");
  ensure(version.row());
  bool upgraded = sqlite3_column_int(version.s, 0) == 2 || revoking;
  ensure(!version.row());
  if (!upgraded)
    ensure(
        sqlite3_exec(db,
                     "CREATE TABLE IF NOT EXISTS quota_link (singleton INTEGER "
                     "PRIMARY KEY CHECK(singleton=1), token TEXT NOT NULL)",
                     nullptr, nullptr, nullptr) == SQLITE_OK);
  Query link(db, "SELECT token FROM quota_link");
  bool linked = link.row();
  ensure(linked == upgraded);
  ensure(sqlite3_open_v2(file.c_str(), &quota,
                         SQLITE_OPEN_READWRITE | SQLITE_OPEN_NOFOLLOW |
                             (linked ? 0 : SQLITE_OPEN_CREATE),
                         nullptr) == SQLITE_OK);
  ensure(sqlite3_busy_timeout(quota, 250) == SQLITE_OK);
  auto exec = [&](const char *sql) {
    ensure(sqlite3_exec(quota, sql, nullptr, nullptr, nullptr) == SQLITE_OK);
  };
  exec("PRAGMA synchronous=FULL; PRAGMA fullfsync=ON; BEGIN IMMEDIATE");
  {
    Query meta(quota,
               "SELECT application_id,user_version,(SELECT count(*) FROM "
               "sqlite_schema) FROM pragma_application_id,pragma_user_version");
    ensure(meta.row());
    int app = sqlite3_column_int(meta.s, 0),
        version = sqlite3_column_int(meta.s, 1);
    ensure((!linked && !app && !version && !sqlite3_column_int(meta.s, 2)) ||
           (app == 1413958979 && version == 1));
  }
  if (!linked)
    exec(R"(
    PRAGMA application_id=1413958979;
    PRAGMA user_version=1;
    CREATE TABLE IF NOT EXISTS identity(singleton INTEGER PRIMARY KEY CHECK(singleton=1), token TEXT NOT NULL);
    INSERT OR IGNORE INTO identity VALUES(1,hex(randomblob(16)));
    CREATE TABLE IF NOT EXISTS reservations(peer TEXT NOT NULL,message INTEGER NOT NULL,at INTEGER NOT NULL,PRIMARY KEY(peer,message));
    CREATE INDEX IF NOT EXISTS peer_times ON reservations(peer,at);
    )");
  std::string token;
  {
    Query identity(quota, "SELECT token FROM identity WHERE singleton=1");
    ensure(identity.row() && sqlite3_column_bytes(identity.s, 0) == 32);
    token = reinterpret_cast<const char *>(sqlite3_column_text(identity.s, 0));
  }
  if (linked) {
    ensure(token ==
           reinterpret_cast<const char *>(sqlite3_column_text(link.s, 0)));
  } else {
    // Import pre-upgrade history. A crash before linking repeats this safely.
    Query old(db, "SELECT message,at FROM triggers");
    while (old.row()) {
      Query add(quota,
                "INSERT INTO reservations VALUES(?,?,?) ON "
                "CONFLICT(peer,message) DO UPDATE SET at=max(at,excluded.at)");
      add.bind(1, peerKey(rules.scope));
      add.bind(2, sqlite3_column_int64(old.s, 0));
      add.bind(3, sqlite3_column_int64(old.s, 1));
      ensure(!add.row());
    }
  }
  exec("COMMIT");
  if (!linked) {
    ensure(sqlite3_exec(db, "BEGIN EXCLUSIVE; PRAGMA user_version=2", nullptr,
                        nullptr, nullptr) == SQLITE_OK);
    Query save(db, "INSERT INTO quota_link VALUES(1,?)");
    save.bind(1, token);
    ensure(!save.row());
    ensure(sqlite3_exec(db, "COMMIT", nullptr, nullptr, nullptr) == SQLITE_OK);
  }
}

bool Outbox::reserveQuota(Id message, Id now) {
  // One conditional write serializes contenders across connections. A crash
  // after this commit may spend a slot without sending. Never refund ambiguity.
  Query take(quota, R"(
    INSERT INTO reservations(peer,message,at)
    SELECT ?1,?2,?3
    WHERE NOT EXISTS(SELECT 1 FROM reservations WHERE peer=?1 AND at>?4)
    AND NOT EXISTS(SELECT 1 FROM reservations WHERE peer=?1 AND at>?5 LIMIT 1 OFFSET 9)
    ON CONFLICT(peer,message) DO NOTHING
  )");
  take.bind(1, peerKey(rules.scope));
  take.bind(2, message);
  take.bind(3, now);
  take.bind(4, now > 60 ? now - 60 : 0);
  take.bind(5, now > 86400 ? now - 86400 : 0);
  ensure(!take.row());
  return sqlite3_changes(quota) == 1;
}
std::optional<std::string> Outbox::actionForReceipt(Id message) {
  std::lock_guard guard(mutex);
  Query q(db, "SELECT k FROM actions WHERE state=8 AND receipt=?");
  q.bind(1, message);
  if (!q.row())
    return std::nullopt;
  std::string key(reinterpret_cast<const char *>(sqlite3_column_text(q.s, 0)));
  auto start = prefix(rules.scope);
  if (!key.starts_with(start))
    return std::nullopt;
  return key.substr(start.size());
}
std::vector<Outbox::HistoryEntry> Outbox::pilotHistory() {
  std::lock_guard guard(mutex);
  Query q(db, "SELECT seq,at,k,state,receipt FROM action_history ORDER BY seq "
              "DESC LIMIT 32");
  std::vector<HistoryEntry> result;
  auto start = prefix(rules.scope);
  while (q.row()) {
    std::string key(
        reinterpret_cast<const char *>(sqlite3_column_text(q.s, 2)));
    ensure(key.starts_with(start));
    auto action = key.substr(start.size());
    ensure(!action.empty() && action.size() <= 20 &&
           action.find_first_not_of("0123456789") == std::string::npos);
    result.push_back({Id(sqlite3_column_int64(q.s, 0)),
                      Id(sqlite3_column_int64(q.s, 1)),
                      action,
                      {State(sqlite3_column_int(q.s, 3)),
                       Id(sqlite3_column_int64(q.s, 4))}});
  }
  return result;
}
Status Outbox::lookup(Id id, std::string_view hash) {
  Query q(db, "SELECT digest,state,receipt FROM actions WHERE k=? AND scope=?");
  q.bind(1, prefix(rules.scope) + std::to_string(id));
  q.bind(2, domain(rules.scope));
  if (!q.row())
    return {};
  if (!hash.empty() &&
      hash != reinterpret_cast<const char *>(sqlite3_column_text(q.s, 0)))
    return {State::conflict};
  return {State(sqlite3_column_int(q.s, 1)), Id(sqlite3_column_int64(q.s, 2))};
}
void Outbox::transition(Id id, State from, Status to) {
  Query q(
      db,
      "UPDATE actions SET state=?,receipt=? WHERE k=? AND scope=? AND state=?");
  q.bind(1, Id(to.state));
  q.bind(2, to.receipt);
  q.bind(3, prefix(rules.scope) + std::to_string(id));
  q.bind(4, domain(rules.scope));
  q.bind(5, Id(from));
  ensure(!q.row() && sqlite3_changes(db) == 1);
}
void Outbox::expire(Id now) {
  for (auto i = waiting.begin(); i != waiting.end();) {
    if (now < i->second.expires) {
      ++i;
      continue;
    }
    transition(i->first, lookup(i->first).state, {State::expired});
    i = waiting.erase(i);
  }
}
Status Outbox::propose(Action a, Id now) {
  std::lock_guard guard(mutex);
  auto id = a.task.id;
  if (!id || id > INT64_MAX || stopped || !now || now > INT64_MAX - 300 ||
      a.text.size() > 16384 || a.bytes.size() > 10485760 ||
      a.file_name.size() > 255 ||
      decide(rules, a, {}, now) != Decision::need_instruction)
    return {};
  expire(now);
  auto digest = fingerprint(a);
  auto existing = lookup(id, digest);
  if (existing.state != State::unavailable)
    return existing;
  if (waiting.size() >= 32)
    return {};
  // Charge the frozen bytes through the last review/check reference, even
  // after the queue entry itself disappears. Keep idempotent lookup above.
  struct Retained {
    QueuedBytes charge;
    Action action;
  };
  std::shared_ptr<const Action> frozen;
  if (a.task.upload) {
    QueuedBytes charge;
    if (!charge.acquire(a.bytes.size()))
      return {};
    auto retained = std::make_shared<Retained>(std::move(charge), std::move(a));
    frozen = std::shared_ptr<const Action>(retained, &retained->action);
  } else {
    frozen = std::make_shared<const Action>(std::move(a));
  }
  auto fileHash = frozen->task.upload ? sha256(frozen->bytes) : std::string{};
  Query q(db,
          "INSERT INTO actions VALUES(?,?,?,2,0) ON CONFLICT(k) DO NOTHING");
  q.bind(1, prefix(rules.scope) + std::to_string(id));
  q.bind(2, domain(rules.scope));
  q.bind(3, digest);
  ensure(!q.row());
  if (!sqlite3_changes(db))
    return {};
  waiting.emplace(id, Proposal{std::move(frozen),
                               std::move(digest),
                               std::move(fileHash),
                               {},
                               now + 300});
  return {State::instruction};
}
Status Outbox::inspect(Scope s, Id id, Id now, bool cancel) {
  std::lock_guard guard(mutex);
  if (!now || s != rules.scope || !id)
    return {};
  expire(now);
  auto status = lookup(id);
  if (cancel && checking && checking->task.id == id) {
    transition(id, State::checking, {State::cancelled});
    checking.reset();
    return {State::cancelled};
  }
  if (cancel && waiting.contains(id)) {
    transition(id, status.state, {State::cancelled});
    waiting.erase(id);
    return {State::cancelled};
  }
  return status;
}
Status Outbox::authorize(const Action &owner, Id now, bool confirm) {
  std::lock_guard guard(mutex);
  if (stopped || !now)
    return {};
  expire(now);
  auto id = owner.task.id;
  auto it = waiting.find(id);
  if (it == waiting.end() || *it->second.action != owner)
    return {};
  auto &p = it->second;
  auto state = lookup(id).state;
  if (state != (confirm ? State::confirmation : State::instruction))
    return {};
  if (confirm)
    p.evidence.approval = Approval{owner, p.expires};
  else
    p.evidence.instruction = Instruction{owner.task, p.expires};
  auto verdict = decide(rules, *p.action, p.evidence, now);
  if (verdict == Decision::need_confirmation && !confirm) {
    transition(id, state, {State::confirmation});
    return {State::confirmation};
  }
  if (verdict != Decision::ready)
    return {};
  transition(id, state, {State::dispatching});
  auto expiry = p.expires;
  auto action = std::move(p.action);
  waiting.erase(it);
  return prepare(std::move(action), expiry);
}
Status Outbox::automate(const Incoming &m, Id allowedSender, Id now) {
  std::lock_guard guard(mutex);
  if (stopped || !now || now > INT64_MAX - 30 || m.scope != rules.scope ||
      !m.created || m.created > now || now - m.created >= 30 || !m.message ||
      m.message > INT64_MAX || m.sender > INT64_MAX || m.outgoing)
    return {};
  Op op;
  if (m.body == "/like")
    op = Op::react;
  else if (m.body == "/ack")
    op = Op::reply;
  else if (m.body == "/status")
    op = Op::send;
  else
    return {};
  // Keep automatic identifiers outside the agent-controlled signed 63-bit
  // range.
  Id id = m.message | (Id{1} << 63);
  Action action{{m.scope, id, op, op == Op::send ? 0 : m.message, false},
                op == Op::react   ? "👍"
                : op == Op::reply ? "Received."
                                  : "Available.",
                {},
                {}};
  action.triggerSender = m.sender;
  Evidence evidence{};
  evidence.event = Event{m.scope, m.message, m.created + 30, true,
                         op,      m.sender,  allowedSender};
  if (decide(rules, action, evidence, now) != Decision::ready)
    return {};
  try {
    if (!reserveQuota(m.message, now))
      return {};
    ensure(sqlite3_exec(db, "BEGIN EXCLUSIVE", nullptr, nullptr, nullptr) ==
           SQLITE_OK);
    Query trigger(db, "INSERT INTO triggers VALUES(?,?)");
    trigger.bind(1, m.message);
    trigger.bind(2, now);
    ensure(!trigger.row());
    Query reserve(db, "INSERT INTO actions VALUES(?,?,?,6,0)");
    reserve.bind(1, prefix(m.scope) + std::to_string(id));
    reserve.bind(2, domain(m.scope));
    reserve.bind(3, fingerprint(action));
    ensure(!reserve.row());
    ensure(sqlite3_exec(db, "COMMIT", nullptr, nullptr, nullptr) == SQLITE_OK);
  } catch (...) {
    sqlite3_exec(db, "ROLLBACK", nullptr, nullptr, nullptr);
    stopped = true;
    throw;
  }
  if (!beginCheck)
    return submit(action);
  return prepare(std::make_shared<const Action>(std::move(action)),
                 m.created + 30);
}
Status Outbox::prepare(std::shared_ptr<const Action> a, Id expiry) {
  if (!beginCheck)
    return submit(*a);
  bool started = false;
  try {
    started = !checking && beginCheck(a->task, expiry);
  } catch (...) {
  }
  auto state = started ? State::checking : State::failed;
  transition(a->task.id, State::dispatching, {state});
  if (started) {
    checking = std::move(a);
    checkExpiry = expiry;
  }
  return {state};
}
// Called under the account delivery barrier before any further handoff.
// Automatic sends have no reply target. Their source is encoded in the ID.
void Outbox::invalidateSource(Scope scope, Id message) {
  std::lock_guard guard(mutex);
  if (scope != rules.scope || !message || message > INT64_MAX)
    return;
  auto matches = [&](const Task &task) {
    return task.target == message || task.id == (message | (Id{1} << 63));
  };
  if (checking && matches(checking->task)) {
    transition(checking->task.id, State::checking, {State::cancelled});
    checking.reset();
  }
  for (auto i = waiting.begin(); i != waiting.end();) {
    if (!matches(i->second.action->task)) {
      ++i;
      continue;
    }
    transition(i->first, lookup(i->first).state, {State::cancelled});
    i = waiting.erase(i);
  }
}
bool Outbox::isChecking(const Task &task) {
  std::lock_guard guard(mutex);
  return !stopped && checking && checking->task == task &&
         task.scope == rules.scope;
}
Status Outbox::resume(const Task &task, Id now, bool verified) {
  std::lock_guard guard(mutex);
  if (!checking || checking->task != task || stopped ||
      task.scope != rules.scope)
    return {};
  auto action = std::move(checking);
  State next = (!now || now >= checkExpiry) ? State::expired
               : verified                   ? State::dispatching
                                            : State::failed;
  transition(task.id, State::checking, {next});
  if (next != State::dispatching)
    return {next};
  return submit(*action);
}
Status Outbox::submit(const Action &action) {
  auto id = action.task.id;
  Status result{State::unknown};
  try {
    result = dispatch(action);
  } catch (...) {
  }
  if ((result.state != State::sent && result.state != State::failed &&
       result.state != State::pending && result.state != State::unknown) ||
      ((result.state == State::sent || result.state == State::pending) &&
       !result.receipt) ||
      result.receipt > INT64_MAX)
    result = {State::unknown};
  transition(id, State::dispatching, result);
  return result;
}
// A policy revision invalidates grants and agent visibility. Already handed-off
// requests still need terminal bookkeeping under their original exact scope.
bool Outbox::uncertain(Scope s, Id id, Id token) {
  std::lock_guard guard(mutex);
  if (!id || !token || token > INT64_MAX)
    return false;
  Query q(db, "UPDATE actions SET state=7 WHERE k=? AND scope=? AND state=10 "
              "AND receipt=?");
  q.bind(1, prefix(s) + std::to_string(id));
  q.bind(2, domain(s));
  q.bind(3, token);
  ensure(!q.row());
  return sqlite3_changes(db) == 1;
}
bool Outbox::reconcile(Scope s, Id id, Id expectedTemporary, Status final) {
  std::lock_guard guard(mutex);
  if (!id || !expectedTemporary || expectedTemporary > INT64_MAX ||
      final.receipt > INT64_MAX ||
      !((final.state == State::sent && final.receipt) ||
        (final.state == State::failed && !final.receipt)))
    return false;
  Query q(db, "UPDATE actions SET state=?,receipt=? WHERE k=? AND scope=? AND "
              "state IN (7,10) AND receipt=?");
  q.bind(1, Id(final.state));
  q.bind(2, final.receipt);
  q.bind(3, prefix(s) + std::to_string(id));
  q.bind(4, domain(s));
  q.bind(5, expectedTemporary);
  ensure(!q.row());
  return sqlite3_changes(db) == 1;
}
std::vector<Outbox::Review> Outbox::reviews(Id now) {
  std::lock_guard guard(mutex);
  std::vector<Review> result;
  if (stopped || !now)
    return result;
  expire(now);
  for (const auto &[id, p] : waiting)
    result.push_back({p.action, p.fingerprint, p.fileHash, lookup(id).state,
                      p.expires - now});
  return result;
}
void Outbox::sweep(Id now) {
  std::lock_guard guard(mutex);
  expire(now);
}
bool Outbox::paused() {
  std::lock_guard guard(mutex);
  return stopped;
}
Rules Outbox::current() {
  std::lock_guard guard(mutex);
  return rules;
}
bool Outbox::replace(const Rules &next) {
  std::lock_guard guard(mutex);
  auto identity = rules.scope;
  if (identity.revision >= INT64_MAX || rules.version != 1 || next.version != 1)
    return false;
  ++identity.revision;
  if (next.scope != identity)
    return false;
  std::string modes;
  for (auto m :
       {next.visibility, next.send, next.reply, next.react, next.upload}) {
    if (m < Mode::hidden || m > Mode::automatic)
      return false;
    modes += char('0' + int(m));
  }
  identity.revision = 1;
  ensure(sqlite3_exec(db, "BEGIN EXCLUSIVE", nullptr, nullptr, nullptr) ==
         SQLITE_OK);
  try {
    Query save(db, "INSERT OR REPLACE INTO policy VALUES(1,?,?,?)");
    save.bind(1, domain(identity) + ownerBinding);
    save.bind(2, next.scope.revision);
    save.bind(3, modes);
    ensure(!save.row());
    ensure(sqlite3_exec(
               db, "UPDATE actions SET state=4 WHERE state IN(2,3,11); COMMIT",
               nullptr, nullptr, nullptr) == SQLITE_OK);
  } catch (...) {
    sqlite3_exec(db, "ROLLBACK", nullptr, nullptr, nullptr);
    stopped = true;
    throw;
  }
  checking.reset();
  waiting.clear();
  rules = next;
  return true;
}
void Outbox::stopLocked(bool revoke) {
  stopped = true;
  try {
    ensure(sqlite3_exec(
               db,
               "BEGIN EXCLUSIVE;INSERT OR IGNORE INTO stopped VALUES(1);UPDATE "
               "actions SET state=4 WHERE state IN(2,3,11);",
               nullptr, nullptr, nullptr) == SQLITE_OK);
    if (revoke)
      ensure(sqlite3_exec(db, "PRAGMA user_version=3", nullptr, nullptr,
                          nullptr) == SQLITE_OK);
    ensure(sqlite3_exec(db, "COMMIT", nullptr, nullptr, nullptr) == SQLITE_OK);
  } catch (...) {
    sqlite3_exec(db, "ROLLBACK", nullptr, nullptr, nullptr);
    throw;
  }
  revoking |= revoke;
  checking.reset();
  waiting.clear();
}
void Outbox::stop() {
  std::lock_guard guard(mutex);
  stopLocked(false);
}
bool Outbox::resumeSending() {
  std::lock_guard guard(mutex);
  if (revoking)
    return false;
  ensure(sqlite3_exec(db, "DELETE FROM stopped", nullptr, nullptr, nullptr) ==
         SQLITE_OK);
  stopped = false;
  return true;
}
void Outbox::beginRevocation() {
  std::lock_guard guard(mutex);
  ensure(coordinator);
  stopLocked(true);
}
bool Outbox::revocationPending() {
  std::lock_guard guard(mutex);
  return revoking;
}
void Outbox::finishRevocation() {
  std::lock_guard guard(mutex);
  ensure(coordinator && revoking && stopped);
  ensure(sqlite3_exec(db, "PRAGMA user_version=2", nullptr, nullptr, nullptr) ==
         SQLITE_OK);
  revoking = false;
}
} // namespace tg
