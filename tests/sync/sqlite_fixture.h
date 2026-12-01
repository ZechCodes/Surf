// TEST ONLY. On-disk/in-memory SQLite realization of the #7 Database port, a
// stand-in visits projection, and a top-level SAVEPOINT standing in for
// ChromiumHistory::Run. Shared by the two-client driver and store tests.
#ifndef SURF_TESTS_SYNC_SQLITE_FIXTURE_H_
#define SURF_TESTS_SYNC_SQLITE_FIXTURE_H_

#include <sqlite3.h>

#include <functional>
#include <iostream>
#include <string>

#include "native/history/store.h"
#include "native/sync/json.h"

namespace surf::sync::testing {

using surf::history::Database;
using surf::history::Projection;
using surf::history::Row;
using surf::history::Rows;
using surf::sync::Error;
using surf::sync::Json;

class Sqlite final : public Database {
 public:
  explicit Sqlite(const std::string& path) {
    if (sqlite3_open(path.c_str(), &db_) != SQLITE_OK)
      throw Error("sqlite_open");
    sqlite3_busy_timeout(db_, 5000);
  }
  ~Sqlite() override { sqlite3_close(db_); }
  sqlite3* handle() { return db_; }
  bool Execute(const std::string& sql, const Row& args = {}) override {
    Rows rows;
    return Query(sql, args, &rows);
  }
  bool Query(const std::string& sql, const Row& args, Rows* rows) override {
    rows->clear();
    sqlite3_stmt* s = nullptr;
    if (sqlite3_prepare_v2(db_, sql.c_str(), -1, &s, nullptr) != SQLITE_OK) {
      std::cerr << "sql: " << sqlite3_errmsg(db_) << "\n";
      return false;
    }
    for (size_t i = 0; i < args.size(); ++i)
      sqlite3_bind_text(s, int(i + 1), args[i].data(), int(args[i].size()),
                        SQLITE_TRANSIENT);
    int rc;
    while ((rc = sqlite3_step(s)) == SQLITE_ROW) {
      Row row;
      for (int i = 0; i < sqlite3_column_count(s); ++i) {
        const auto* p = static_cast<const char*>(sqlite3_column_blob(s, i));
        row.emplace_back(p ? p : "", sqlite3_column_bytes(s, i));
      }
      rows->push_back(std::move(row));
    }
    if (rc != SQLITE_DONE)
      std::cerr << "sql: " << sqlite3_errmsg(db_) << "\n";
    sqlite3_finalize(s);
    return rc == SQLITE_DONE;
  }

 private:
  sqlite3* db_ = nullptr;
};

// Stand-in for Chromium's visits table on the same connection.
class Visits final : public Projection {
 public:
  explicit Visits(Sqlite& db) : db_(db) {
    if (!db_.Execute("CREATE TABLE IF NOT EXISTS visits(id INTEGER PRIMARY KEY "
                     "AUTOINCREMENT,url TEXT,title TEXT,time TEXT)"))
      throw Error("projection_init");
  }
  int64_t Insert(const surf::history::Record& r) override {
    if (!db_.Execute("INSERT INTO visits(url,title,time) VALUES(?,?,?)",
                     {r.url, r.title, r.time}))
      return 0;
    return sqlite3_last_insert_rowid(db_.handle());
  }
  bool Remove(const std::vector<int64_t>& ids) override {
    for (auto id : ids)
      if (!db_.Execute("DELETE FROM visits WHERE id=?", {std::to_string(id)}))
        return false;
    return true;
  }
  bool SetTitle(int64_t id, const std::string& title) override {
    return db_.Execute("UPDATE visits SET title=? WHERE id=?",
                       {title, std::to_string(id)});
  }

 private:
  Sqlite& db_;
};

inline std::string Scalar(Sqlite& db, const std::string& sql, const Row& args = {}) {
  Rows rows;
  if (!db.Query(sql, args, &rows))
    throw Error("sql");
  return rows.empty() ? "" : rows[0][0];
}

// Atomic body on the history connection (stands in for ChromiumHistory::Run).
inline bool Transaction(Sqlite& db, const std::function<bool()>& body) {
  if (!db.Execute("SAVEPOINT surf_sync_run"))
    return false;
  const bool ok = body();
  if (!ok)
    db.Execute("ROLLBACK TO surf_sync_run");
  return db.Execute("RELEASE surf_sync_run") && ok;
}

}  // namespace surf::sync::testing

#endif  // SURF_TESTS_SYNC_SQLITE_FIXTURE_H_
