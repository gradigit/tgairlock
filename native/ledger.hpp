#pragma once
#include "quote.hpp"
#include <cstdint>
#include <mutex>
#include <sqlite3.h>
#include <stdexcept>
#include <string>
namespace tg {
// What agents sent through this account. Telegram shows every message as the
// account owner's; this record tells agent messages apart from the human's.
// One row per delivered agent message, written when Telegram confirms it.
class Ledger {
  sqlite3 *db = nullptr;
  std::mutex m;
  void exec(const char *sql) {
    if (sqlite3_exec(db, sql, nullptr, nullptr, nullptr) != SQLITE_OK)
      throw std::runtime_error("ledger");
  }

public:
  // `path` is a file in the worker's private state folder, or ":memory:".
  explicit Ledger(const std::string &path) {
    if (sqlite3_open_v2(path.c_str(), &db,
                        SQLITE_OPEN_READWRITE | SQLITE_OPEN_CREATE |
                            SQLITE_OPEN_NOFOLLOW | SQLITE_OPEN_FULLMUTEX,
                        nullptr) != SQLITE_OK) {
      sqlite3_close(db);
      throw std::runtime_error("ledger open");
    }
    exec(
        "PRAGMA journal_mode=WAL;"
        "CREATE TABLE IF NOT EXISTS sent(chat INTEGER NOT NULL,message INTEGER "
        "NOT NULL,alias TEXT NOT NULL,action TEXT NOT NULL,at INTEGER NOT "
        "NULL,how TEXT NOT NULL,text TEXT NOT NULL,PRIMARY "
        "KEY(chat,message));");
  }
  ~Ledger() { sqlite3_close(db); }
  Ledger(const Ledger &) = delete;
  Ledger &operator=(const Ledger &) = delete;

  void record(std::int64_t chat, std::int64_t message, const std::string &alias,
              const std::string &action, std::int64_t at,
              const std::string &how, const std::string &text) {
    std::lock_guard g(m);
    sqlite3_stmt *s = nullptr;
    if (sqlite3_prepare_v2(db,
                           "INSERT OR IGNORE INTO sent VALUES(?,?,?,?,?,?,?)",
                           -1, &s, nullptr) != SQLITE_OK)
      throw std::runtime_error("ledger");
    sqlite3_bind_int64(s, 1, chat);
    sqlite3_bind_int64(s, 2, message);
    sqlite3_bind_text(s, 3, alias.c_str(), -1, SQLITE_TRANSIENT);
    sqlite3_bind_text(s, 4, action.c_str(), -1, SQLITE_TRANSIENT);
    sqlite3_bind_int64(s, 5, at);
    sqlite3_bind_text(s, 6, how.c_str(), -1, SQLITE_TRANSIENT);
    sqlite3_bind_text(s, 7, text.c_str(), int(text.size()), SQLITE_TRANSIENT);
    int rc = sqlite3_step(s);
    sqlite3_finalize(s);
    if (rc != SQLITE_DONE)
      throw std::runtime_error("ledger write");
  }
  bool contains(std::int64_t chat, std::int64_t message) {
    std::lock_guard g(m);
    sqlite3_stmt *s = nullptr;
    if (sqlite3_prepare_v2(db, "SELECT 1 FROM sent WHERE chat=? AND message=?",
                           -1, &s, nullptr) != SQLITE_OK)
      return false;
    sqlite3_bind_int64(s, 1, chat);
    sqlite3_bind_int64(s, 2, message);
    bool found = sqlite3_step(s) == SQLITE_ROW;
    sqlite3_finalize(s);
    return found;
  }
  // Newest first, as JSON rows. `alias` empty means every chat.
  std::string list(const std::string &alias, int limit) {
    std::lock_guard g(m);
    sqlite3_stmt *s = nullptr;
    std::string sql = "SELECT alias,message,action,at,how,text FROM sent";
    if (!alias.empty())
      sql += " WHERE alias=?1";
    sql += " ORDER BY at DESC, message DESC LIMIT ?2";
    if (sqlite3_prepare_v2(db, sql.c_str(), -1, &s, nullptr) != SQLITE_OK)
      throw std::runtime_error("ledger");
    if (!alias.empty())
      sqlite3_bind_text(s, 1, alias.c_str(), -1, SQLITE_TRANSIENT);
    sqlite3_bind_int(s, 2, limit);
    std::string out;
    while (sqlite3_step(s) == SQLITE_ROW) {
      auto text = [&](int i) {
        auto p = sqlite3_column_text(s, i);
        return std::string(p ? reinterpret_cast<const char *>(p) : "",
                           sqlite3_column_bytes(s, i));
      };
      if (!out.empty())
        out += ',';
      out += "{\"chat\":" + quoteText(text(0)) + ",\"message_id\":" +
             quoteText(std::to_string(sqlite3_column_int64(s, 1))) +
             ",\"action_id\":" + quoteText(text(2)) +
             ",\"time\":" + std::to_string(sqlite3_column_int64(s, 3)) +
             ",\"approved_by\":" + quoteText(text(4)) +
             ",\"text\":" + quoteText(text(5)) + "}";
    }
    sqlite3_finalize(s);
    return "[" + out + "]";
  }
};
} // namespace tg
