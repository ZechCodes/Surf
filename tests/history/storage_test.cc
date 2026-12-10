// Compile the production Store against a real on-disk SQLite connection.
#include <sqlite3.h>
#include <sys/wait.h>
#include <unistd.h>
#include <cstdio>
#include <cstdlib>
#include <iostream>
#include <memory>
#include <stdexcept>
#include "native/history/store.h"
using namespace surf::history;
#define REQUIRE(x)                                                  \
  do {                                                              \
    if (!(x))                                                       \
      throw std::runtime_error(std::string(__func__) + ":" +        \
                               std::to_string(__LINE__) + ": " #x); \
  } while (0)
class Sqlite final : public Database {
 public:
  sqlite3* db = nullptr;
  std::string fail;
  explicit Sqlite(const std::string& path) {
    REQUIRE(sqlite3_open(path.c_str(), &db) == SQLITE_OK);
  }
  ~Sqlite() override { sqlite3_close(db); }
  bool Execute(const std::string& sql, const Row& args = {}) override {
    Rows rows;
    return Query(sql, args, &rows);
  }
  bool Query(const std::string& sql, const Row& args, Rows* rows) override {
    rows->clear();
    if (!fail.empty() && sql.find(fail) != std::string::npos) {
      fail.clear();
      return false;
    }
    sqlite3_stmt* s = nullptr;
    if (sqlite3_prepare_v2(db, sql.c_str(), -1, &s, nullptr) != SQLITE_OK) {
      std::cerr << "SQL prepare: " << sqlite3_errmsg(db) << "\n";
      return false;
    }
    for (size_t i = 0; i < args.size(); ++i)
      sqlite3_bind_text(s, static_cast<int>(i + 1), args[i].data(),
                        static_cast<int>(args[i].size()), SQLITE_TRANSIENT);
    int rc;
    while ((rc = sqlite3_step(s)) == SQLITE_ROW) {
      Row row;
      for (int i = 0; i < sqlite3_column_count(s); ++i) {
        const auto* p = static_cast<const char*>(sqlite3_column_blob(s, i));
        row.emplace_back(p ? p : "", sqlite3_column_bytes(s, i));
      }
      rows->push_back(std::move(row));
    }
    sqlite3_finalize(s);
    return rc == SQLITE_DONE;
  }
  std::string Scalar(const std::string& sql) {
    Rows rows;
    REQUIRE(Query(sql, {}, &rows));
    return rows.empty() ? "" : rows[0][0];
  }
};
// Real projection rows, on the same connection. Production substitutes Chromium
// AddSyncedVisit/RemoveVisits; adapter tests below exercise those exact
// methods.
class Project final : public Projection {
 public:
  Sqlite& db;
  explicit Project(Sqlite& d) : db(d) {
    REQUIRE(
        db.Execute("CREATE TABLE IF NOT EXISTS visits(id INTEGER PRIMARY KEY "
                   "AUTOINCREMENT,url TEXT,title TEXT,time TEXT)"));
  }
  int64_t Insert(const Record& r) override {
    if (!db.Execute("INSERT INTO visits(url,title,time) VALUES(?,?,?)",
                    {r.url, r.title, r.time}))
      return 0;
    return sqlite3_last_insert_rowid(db.db);
  }
  bool Remove(const std::vector<int64_t>& ids) override {
    for (auto id : ids)
      if (!db.Execute("DELETE FROM visits WHERE id=?", {std::to_string(id)}))
        return false;
    return true;
  }
  bool SetTitle(int64_t id, const std::string& title) override {
    return db.Execute("UPDATE visits SET title=? WHERE id=?",
                      {title, std::to_string(id)});
  }
};
struct Fixture {
  std::string path;
  std::unique_ptr<Sqlite> db;
  std::unique_ptr<Project> projection;
  std::unique_ptr<Store> store;
  Authority authority{"account", "stream", "device", "1", 1, true};
  explicit Fixture() {
    char name[] = ".local/history-tests/surf-history-XXXXXX";
    int fd = mkstemp(name);
    REQUIRE(fd >= 0);
    close(fd);
    path = name;
    Open();
  }
  ~Fixture() {
    Close();
    std::remove(path.c_str());
  }
  void Close() {
    store.reset();
    projection.reset();
    db.reset();
  }
  void Open() {
    db = std::make_unique<Sqlite>(path);
    projection = std::make_unique<Project>(*db);
    store = std::make_unique<Store>(*db, *projection);
    REQUIRE(store->Initialize());
  }
  void Restart() {
    Close();
    Open();
  }
  void Enable() { REQUIRE(store->SetAuthority(authority)); }
  Record RecordFor(int n = 1) {
    return {
        "1:00000000-0000-4000-8000-" + std::string(11, '0') + std::to_string(n),
        "nav-" + std::to_string(n),
        "https://example.test/a",
        "Example",
        "2001-01-01T00:00:00.000Z",
        "link",
        "[\"https://example.test/a\"]",
        "payload-" + std::to_string(n),
        "remote-device",
        1};
  }
  int64_t Capture(int n = 1) {
    auto r = RecordFor(n);
    REQUIRE(db->Execute("BEGIN IMMEDIATE"));
    auto id = projection->Insert(r);
    REQUIRE(id > 0);
    REQUIRE(store->Capture(id, "capture-" + std::to_string(n), r));
    REQUIRE(db->Execute("COMMIT"));
    return id;
  }
  Intent Seal(int n = 0) {
    std::vector<Intent> intents;
    REQUIRE(store->Pending(&intents));
    REQUIRE(intents.size() > static_cast<size_t>(n));
    auto i = intents[n];
    REQUIRE(store->Seal(i, std::string("wire\0bytes", 10)));
    return i;
  }
};
void DefaultLocalAndMigration() {
  Fixture f;
  f.Capture();
  REQUIRE(f.db->Scalar("SELECT count(*) FROM surf_history_outbox") == "0");
  f.Enable();
  f.Restart();
  REQUIRE(f.db->Scalar("SELECT count(*) FROM surf_history_outbox") == "0");
  REQUIRE(f.db->Scalar("SELECT eligibility FROM surf_history_visits") ==
          "local");
  REQUIRE(f.store->Initialize());
  REQUIRE(f.db->Scalar("SELECT count(*) FROM visits") == "1");
}
void ExactBytesRestartRetry() {
  Fixture f;
  f.Enable();
  f.Capture();
  auto intent = f.Seal();
  f.Restart();
  std::vector<Intent> rows;
  REQUIRE(f.store->Uploadable(&rows));
  REQUIRE(rows.size() == 1);
  REQUIRE(rows[0].wire == std::string("wire\0bytes", 10));
  REQUIRE(!f.store->Acknowledge(intent.op, "quota_exceeded", 0));
  REQUIRE(f.store->Uploadable(&rows));
  REQUIRE(rows[0].wire == std::string("wire\0bytes", 10));
  REQUIRE(!f.store->Seal(intent, "different"));
}
void DistinctVisitsAndDuplicateCallback() {
  Fixture f;
  f.Enable();
  auto id = f.Capture();
  f.Capture(2);
  REQUIRE(f.store->Capture(id, "capture-1", f.RecordFor()));
  REQUIRE(f.db->Scalar("SELECT count(*) FROM surf_history_visits") == "2");
  REQUIRE(f.db->Scalar("SELECT count(*) FROM surf_history_outbox") == "2");
}
void TransactionAbort() {
  Fixture f;
  f.Enable();
  REQUIRE(f.db->Execute("BEGIN"));
  auto id = f.projection->Insert(f.RecordFor());
  REQUIRE(f.store->Capture(id, "nav", f.RecordFor()));
  REQUIRE(f.db->Execute("ROLLBACK"));
  f.Restart();
  REQUIRE(f.db->Scalar("SELECT count(*) FROM visits") == "0");
  REQUIRE(f.db->Scalar("SELECT count(*) FROM surf_history_outbox") == "0");
}
void CrashBeforeCommit() {
  Fixture f;
  f.Enable();
  f.Close();
  pid_t child = fork();
  REQUIRE(child >= 0);
  if (child == 0) {
    f.Open();
    f.db->Execute("BEGIN IMMEDIATE");
    auto id = f.projection->Insert(f.RecordFor());
    if (!f.store->Capture(id, "nav", f.RecordFor()))
      _exit(3);
    _exit(0);
  }
  int status;
  waitpid(child, &status, 0);
  REQUIRE(WIFEXITED(status) && WEXITSTATUS(status) == 0);
  f.Open();
  REQUIRE(f.db->Scalar("SELECT count(*) FROM visits") == "0");
  REQUIRE(f.db->Scalar("SELECT count(*) FROM surf_history_outbox") == "0");
}
void DeleteBarrierAndDelayedRemote() {
  Fixture f;
  f.Enable();
  auto r = f.RecordFor();
  REQUIRE(f.store->ApplyRemote(f.authority, r));
  REQUIRE(f.db->Scalar("SELECT count(*) FROM surf_history_outbox") == "0");
  auto id = std::stoll(f.db->Scalar("SELECT id FROM visits"));
  REQUIRE(f.projection->Remove({id}));
  f.Restart();
  REQUIRE(f.store->ApplyRemote(f.authority, r));
  REQUIRE(f.db->Scalar("SELECT count(*) FROM visits") == "0");
  REQUIRE(f.db->Scalar("SELECT kind FROM surf_history_outbox") == "delete");
  auto i = f.Seal();
  REQUIRE(f.store->Acknowledge(i.op, "already_deleted", 0));
  f.Restart();
  REQUIRE(f.store->ApplyRemote(f.authority, r));
  REQUIRE(f.db->Scalar("SELECT count(*) FROM visits") == "0");
}
void LearnedDeleteNoEcho() {
  Fixture f;
  f.Enable();
  auto r = f.RecordFor();
  REQUIRE(f.store->ApplyRemote(f.authority, r));
  REQUIRE(f.store->LearnDelete(f.authority, r.entity));
  REQUIRE(f.db->Scalar("SELECT count(*) FROM surf_history_outbox") == "0");
  f.Restart();
  REQUIRE(f.store->ApplyRemote(f.authority, r));
  REQUIRE(f.db->Scalar("SELECT count(*) FROM visits") == "0");
}
void AbortDeleteThenRetry() {
  Fixture f;
  f.Enable();
  auto id = f.Capture();
  f.Seal();
  REQUIRE(f.db->Execute("BEGIN"));
  REQUIRE(f.projection->Remove({id}));
  REQUIRE(f.db->Execute("ROLLBACK"));
  REQUIRE(f.db->Scalar("SELECT count(*) FROM visits") == "1");
  REQUIRE(f.db->Scalar("SELECT count(*) FROM surf_history_deleted") == "0");
  REQUIRE(f.projection->Remove({id}));
  REQUIRE(f.db->Scalar("SELECT count(*) FROM surf_history_deleted") == "1");
  REQUIRE(f.db->Scalar("SELECT payload||url||title||time||redirects FROM "
                       "surf_history_visits")
              .empty());
  REQUIRE(f.db->Scalar(
                  "SELECT payload FROM surf_history_outbox WHERE kind='create'")
              .empty());
  REQUIRE(f.db->Scalar(
              "SELECT wire FROM surf_history_outbox WHERE kind='create'") ==
          std::string("wire\0bytes", 10));
}
void OldOfflineRemoteSearch() {
  Fixture f;
  f.Enable();
  REQUIRE(f.store->ApplyRemote(f.authority, f.RecordFor()));
  f.Restart();
  REQUIRE(f.db->Scalar("SELECT title FROM visits WHERE title LIKE '%Example%' "
                       "AND time<'2002'") == "Example");
  REQUIRE(f.db->Scalar("SELECT count(*) FROM surf_history_outbox") == "0");
}
void ClearQuarantineAndNeverUpload() {
  Fixture f;
  f.Enable();
  f.Capture();
  auto i = f.Seal();
  REQUIRE(f.store->LearnClear(f.authority, 2));
  f.Restart();
  REQUIRE(f.db->Scalar("SELECT count(*) FROM visits") == "0");
  REQUIRE(f.db->Scalar("SELECT wire FROM surf_history_outbox") ==
          std::string("wire\0bytes", 10));
  REQUIRE(!f.store->ApplyRemote(f.authority, f.RecordFor()));
  REQUIRE(f.store->RecoverLocalOnly(f.RecordFor().entity));
  f.Restart();
  REQUIRE(f.db->Scalar("SELECT eligibility FROM surf_history_visits") ==
          "never");
  std::vector<Intent> rows;
  REQUIRE(f.store->Uploadable(&rows));
  REQUIRE(rows.empty());
  f.authority.generation = 2;
  f.authority.fence = "2";
  f.Enable();
  REQUIRE(f.store->Pending(&rows));
  REQUIRE(rows.empty());
}
void QueuedClearBlocksImports() {
  Fixture f;
  f.Enable();
  f.Capture();
  REQUIRE(f.store->QueueClear(f.authority));
  f.Restart();
  REQUIRE(f.db->Scalar("SELECT count(*) FROM visits") == "0");
  REQUIRE(!f.store->ApplyRemote(f.authority, f.RecordFor(2)));
  REQUIRE(f.store->QueueClear(f.authority));
  REQUIRE(f.db->Scalar(
              "SELECT count(*) FROM surf_history_outbox WHERE kind='clear'") ==
          "1");
}
void StaleAuthorityAndSeal() {
  Fixture f;
  f.Enable();
  f.Capture();
  std::vector<Intent> rows;
  REQUIRE(f.store->Pending(&rows));
  auto old = f.authority;
  f.authority.enabled = false;
  f.authority.fence = "2";
  REQUIRE(f.store->SetAuthority(f.authority));
  REQUIRE(!f.store->Seal(rows[0], "late"));
  REQUIRE(!f.store->ApplyRemote(old, f.RecordFor(2)));
  REQUIRE(f.store->Uploadable(&rows));
  REQUIRE(rows.empty());
}
void CrossAccountRefused() {
  Fixture f;
  f.Enable();
  auto a = f.authority;
  a.account = "different";
  REQUIRE(!f.store->SetAuthority(a));
  REQUIRE(!f.store->ApplyRemote(a, f.RecordFor()));
}
void LocalClearKeepsDeleteIntentAndRecreatesTrigger() {
  Fixture f;
  f.Enable();
  f.Capture();
  f.Seal();
  REQUIRE(f.store->BeforeLocalClear());
  REQUIRE(f.db->Scalar(
              "SELECT count(*) FROM surf_history_outbox WHERE kind='delete'") ==
          "1");
  REQUIRE(f.db->Execute("DROP TABLE visits"));
  f.projection.reset();
  f.projection = std::make_unique<Project>(*f.db);
  f.store = std::make_unique<Store>(*f.db, *f.projection);
  REQUIRE(f.store->Initialize());
  auto id = f.Capture(2);
  REQUIRE(f.projection->Remove({id}));
  REQUIRE(f.db->Scalar(
              "SELECT count(*) FROM surf_history_outbox WHERE kind='delete'") ==
          "2");
}
void ImmutableReplacement() {
  Fixture f;
  f.Enable();
  auto r = f.RecordFor();
  REQUIRE(f.store->ApplyRemote(f.authority, r));
  r.url = "https://different.test";
  r.revision = 2;
  REQUIRE(!f.store->ApplyRemote(f.authority, r));
  REQUIRE(f.db->Scalar("SELECT url FROM visits") == "https://example.test/a");
}
void TitleDoesNotRewriteWire() {
  Fixture f;
  f.Enable();
  auto id = f.Capture();
  auto i = f.Seal();
  REQUIRE(f.store->UpdateTitle(id, "New title", "updated payload"));
  REQUIRE(f.db->Scalar("SELECT wire FROM surf_history_outbox") ==
          std::string("wire\0bytes", 10));
  REQUIRE(f.store->Acknowledge(i.op, "accepted", 4));
  REQUIRE(f.db->Scalar("SELECT kind FROM surf_history_outbox") == "replace");
  REQUIRE(f.db->Scalar("SELECT base_seq FROM surf_history_outbox") == "4");
}
void SqlFailureRollsBackProjection() {
  Fixture f;
  f.Enable();
  f.db->fail = "INSERT INTO surf_history_visits";
  REQUIRE(!f.store->ApplyRemote(f.authority, f.RecordFor()));
  REQUIRE(f.db->Scalar("SELECT count(*) FROM visits") == "0");
  REQUIRE(f.store->ApplyRemote(f.authority, f.RecordFor()));
}
void FutureSchemaRejected() {
  Fixture f;
  REQUIRE(f.db->Execute(
      "UPDATE surf_history_meta SET value='99' WHERE key='schema'"));
  REQUIRE(!f.store->Initialize());
}
int main() {
  int count = 0;
  for (auto test :
       {DefaultLocalAndMigration, ExactBytesRestartRetry,
        DistinctVisitsAndDuplicateCallback, TransactionAbort, CrashBeforeCommit,
        DeleteBarrierAndDelayedRemote, LearnedDeleteNoEcho,
        AbortDeleteThenRetry, OldOfflineRemoteSearch,
        ClearQuarantineAndNeverUpload, QueuedClearBlocksImports,
        StaleAuthorityAndSeal, CrossAccountRefused,
        LocalClearKeepsDeleteIntentAndRecreatesTrigger, ImmutableReplacement,
        TitleDoesNotRewriteWire, SqlFailureRollsBackProjection,
        FutureSchemaRejected}) {
    try {
      test();
      ++count;
    } catch (const std::exception& e) {
      std::cerr << e.what() << "\n";
      return 1;
    }
  }
  std::cout << count
            << " native storage tests passed (real SQLite; production Store; "
               "subprocess crash).\n";
  return 0;
}
