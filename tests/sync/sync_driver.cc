// TEST ONLY. One simulated desktop device per process invocation: the real #7
// history Store on an on-disk SQLite profile plus the portable sync client.
// Helper actions and backend POSTs are bridged to the Node harness as JSON
// lines, so every invocation is a process restart over persisted state.
//
// stdin line 1: {"db": path, "command": {...}}
// bridge out:   {"helper": request}            reply {"result"} | {"error"}
//               {"call": path, "body": text}   reply {"status","body"} | {"drop":true}
// final out:    {"result": ...} | {"error": code}
#include <sqlite3.h>

#include <cstdio>
#include <fstream>
#include <iostream>
#include <memory>

#include "native/history/store.h"
#include "native/sync/client.h"
#include "native/sync/store_history.h"

namespace {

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

Json Bridge(const Json& out) {
  std::cout << surf::sync::Canonical(out) << std::endl;
  std::string line;
  if (!std::getline(std::cin, line))
    throw Error("bridge_disconnected");
  return surf::sync::Parse(line);
}

class BridgeTransport final : public surf::sync::Transport {
 public:
  surf::sync::Response Post(const std::string& path,
                            const std::string& body) override {
    const Json r = Bridge(Json::Obj({{"call", path}, {"body", body}}));
    surf::sync::Response out;
    if (r.has("drop"))
      return out;  // status 0: network unavailable
    out.status = int(r.at("status").integer());
    out.body = r.at("body");
    if (r.has("retry_after_ms"))
      out.retry_after_ms = r.at("retry_after_ms").integer();
    return out;
  }
};

Json HelperCall(const Json& request) {
  const Json r = Bridge(Json::Obj({{"helper", request}}));
  if (r.has("error"))
    throw Error(r.at("error").str());
  return r.at("result");
}

std::string Uuid4() {
  unsigned char b[16];
  std::ifstream random("/dev/urandom", std::ios::binary);
  if (!random.read(reinterpret_cast<char*>(b), sizeof b))
    throw Error("random");
  b[6] = (b[6] & 0x0F) | 0x40;
  b[8] = (b[8] & 0x3F) | 0x80;
  static const char kHex[] = "0123456789abcdef";
  std::string out;
  for (int i = 0; i < 16; ++i) {
    if (i == 4 || i == 6 || i == 8 || i == 10)
      out.push_back('-');
    out.push_back(kHex[b[i] >> 4]);
    out.push_back(kHex[b[i] & 15]);
  }
  return out;
}

std::string Scalar(Sqlite& db, const std::string& sql, const Row& args = {}) {
  Rows rows;
  if (!db.Query(sql, args, &rows))
    throw Error("sql");
  return rows.empty() ? "" : rows[0][0];
}

// Atomic body on the history connection (stands in for ChromiumHistory::Run).
bool Transaction(Sqlite& db, const std::function<bool()>& body) {
  if (!db.Execute("SAVEPOINT surf_sync_run"))
    return false;
  const bool ok = body();
  if (!ok)
    db.Execute("ROLLBACK TO surf_sync_run");
  return db.Execute("RELEASE surf_sync_run") && ok;
}

Json Run(const Json& init) {
  Sqlite db(init.at("db").str());
  Visits visits(db);
  surf::history::Store store(db, visits);
  if (!store.Initialize())
    throw Error("history_init");
  const Json& command = init.at("command");
  const std::string action = command.at("action").str();

  if (action == "visit") {
    // Browser capture path: upstream visit row + Store::Capture, one txn.
    const std::string generation = Scalar(
        db, "SELECT value FROM surf_history_meta WHERE key='generation'");
    const std::string url = command.at("url").str();
    surf::history::Record r;
    r.entity = generation + ":" + Uuid4();
    r.navigation = Uuid4();
    r.url = url;
    r.title = command.at("title").str();
    r.time = command.at("visited_at").str();
    r.transition = "link";
    const Json chain = Json::Arr({url});
    r.redirects = surf::sync::Canonical(chain);
    r.payload = surf::sync::Canonical(Json::Obj({{"visit_id", r.entity},
                                                 {"navigation_id", r.navigation},
                                                 {"url", r.url},
                                                 {"title", r.title},
                                                 {"visited_at", r.time},
                                                 {"transition", r.transition},
                                                 {"redirect_chain", chain}}));
    const bool ok = Transaction(db, [&] {
      const int64_t id = visits.Insert(r);
      return id > 0 && store.Capture(id, "capture:" + Uuid4(), r);
    });
    if (!ok)
      throw Error("capture_failed");
    return Json::Obj({{"entity", r.entity}});
  }
  if (action == "delete") {
    // Explicit user delete of a visit row: the #7 trigger queues the intent.
    const std::string id = Scalar(
        db,
        "SELECT local_visit FROM surf_history_visits WHERE url=? AND "
        "local_visit IS NOT NULL",
        {command.at("url").str()});
    if (id.empty())
      throw Error("no_such_visit");
    if (!Transaction(db, [&] {
          return db.Execute("DELETE FROM visits WHERE id=?", {id});
        }))
      throw Error("delete_failed");
    return Json::Obj({{"deleted", true}});
  }
  if (action == "sync") {
    surf::sync::StoreHistory history(
        store, db, [&](const std::function<bool()>& body) {
          return Transaction(db, body);
        });
    surf::sync::HelperAccount account(HelperCall);
    BridgeTransport transport;
    surf::sync::Client client(history, account, transport);
    return client.Sync().ToJson();
  }
  if (action == "state") {
    Rows rows;
    if (!db.Query("SELECT url,title FROM visits ORDER BY url", {}, &rows))
      throw Error("sql");
    Json::Array shown;
    for (const auto& r : rows)
      shown.push_back(Json::Obj({{"url", r[0]}, {"title", r[1]}}));
    if (!db.Query("SELECT url FROM surf_history_visits WHERE eligibility="
                  "'deleted' ORDER BY url",
                  {}, &rows))
      throw Error("sql");
    int64_t cursor = 0;
    if (!store.Cursor(&cursor))
      throw Error("sql");
    return Json::Obj(
        {{"visits", shown},
         {"tombstones",
          int64_t(std::stoll(Scalar(
              db, "SELECT COUNT(*) FROM surf_history_deleted")))},
         {"outbox", int64_t(std::stoll(Scalar(
                        db, "SELECT COUNT(*) FROM surf_history_outbox")))},
         {"cursor", cursor}});
  }
  throw Error("unknown_action");
}

}  // namespace

int main() {
  try {
    std::string line;
    if (!std::getline(std::cin, line))
      throw Error("test_input");
    const Json result = Run(surf::sync::Parse(line));
    std::cout << surf::sync::Canonical(Json::Obj({{"result", result}}))
              << std::endl;
    return 0;
  } catch (const std::exception& e) {
    std::cout << surf::sync::Canonical(Json::Obj({{"error", e.what()}}))
              << std::endl;
    return 1;
  }
}
