// Regression fixtures derived from independent review b9d4606, F1-F6.
// The original failing witnesses remain immutable in the review workspace.
#define main author_native_main
#include "chromium_adapter_test.cc"
#undef main
#include <signal.h>
#include "base/uuid.h"
void AcknowledgedClearWitness() {
  Fixture f;
  f.Enable();
  f.Navigate(6101);
  auto entity = f.Scalar("SELECT entity FROM surf_history_visits");
  CHECK(f.Change([&](auto& s) {
    std::vector<surf::history::Intent> intents;
    CHECK(s.Pending(&intents));
    CHECK_EQ(intents.size(), 1u);
    return s.Seal(intents[0], "wire") &&
           s.Acknowledge(intents[0].op, "accepted", 7);
  }));
  CHECK(f.Change([&](auto& s) { return s.LearnClear(f.authority, 2); }));
  f.Restart();
  CHECK(!f.Change([&](auto& s) { return s.RecoverLocalOnly(entity); }));
  CHECK(f.backend->QueryHistory(u"", history::QueryOptions()).empty());
  CHECK_EQ(f.Scalar("SELECT payload||url||title FROM surf_history_visits"), "");
  puts("PASS F2 acknowledged visit cannot recover after remote clear/restart");
}
void DelayedReceiptAfterClear() {
  Fixture f;
  f.Enable();
  f.Navigate(6110);
  const auto entity = f.Scalar("SELECT entity FROM surf_history_visits");
  surf::history::Intent operation;
  CHECK(f.Change([&](auto& s) {
    std::vector<surf::history::Intent> pending;
    CHECK(s.Pending(&pending));
    CHECK_EQ(pending.size(), 1u);
    operation = pending[0];
    return s.Seal(operation, "original-wire") && s.LearnClear(f.authority, 2);
  }));
  f.Restart();
  CHECK_EQ(f.Scalar("SELECT eligibility FROM surf_history_visits"),
           "quarantine");
  CHECK(f.Change(
      [&](auto& s) { return s.Acknowledge(operation.op, "duplicate", 7); }));
  f.Restart();
  CHECK(!f.Change([&](auto& s) { return s.RecoverLocalOnly(entity); }));
  CHECK(f.backend->QueryHistory(u"", history::QueryOptions()).empty());
  CHECK_EQ(f.Scalar("SELECT payload||url||title FROM surf_history_visits"), "");
  puts("PASS F2 delayed receipt after clear resolves quarantine as deleted");
}
void QuarantineLocalClearWitness() {
  Fixture f;
  f.Enable();
  f.Navigate(6102);
  auto entity = f.Scalar("SELECT entity FROM surf_history_visits");
  CHECK(f.Change([&](auto& s) { return s.LearnClear(f.authority, 2); }));
  f.backend->ExpireHistoryBetween({}, std::nullopt, base::Time(),
                                  base::Time::Max(), true);
  f.Restart();
  CHECK_EQ(f.Scalar("SELECT eligibility FROM surf_history_visits"), "deleted");
  CHECK_EQ(f.Scalar("SELECT payload||url||title FROM surf_history_visits"), "");
  CHECK(!f.Change([&](auto& s) { return s.RecoverLocalOnly(entity); }));
  CHECK(f.backend->QueryHistory(u"", history::QueryOptions()).empty());
  puts(
      "PASS F3 upstream local all-history clear discards hidden quarantine "
      "across restart");
}
void ForeignCleanupWitness() {
  Fixture f;
  f.Enable();
  auto r = Remote();
  CHECK(f.Change([&](auto& s) { return s.ApplyRemote(f.authority, r); }));
  f.backend->DeleteAllForeignVisitsAndResetIsKnownToSync();
  base::RunLoop().RunUntilIdle();
  CHECK_EQ(f.Scalar("SELECT count(*) FROM visits"), "1");
  CHECK_EQ(f.Scalar("SELECT count(*) FROM surf_history_outbox"), "0");
  CHECK(f.backend->CommitSurfChanges());
  f.Restart();
  CHECK(f.Change([&](auto& s) { return s.ApplyRemote(f.authority, r); }));
  CHECK_EQ(f.backend->QueryHistory(u"", history::QueryOptions()).size(), 1u);
  puts(
      "PASS F4 Google foreign cleanup retains Surf import without delete "
      "intent");
}
int review_sql_failures = 0;
void FailedDeleteWitness() {
  Fixture f;
  f.Enable();
  auto r = Remote();
  CHECK(f.Change([&](auto& s) { return s.ApplyRemote(f.authority, r); }));
  review_sql_failures = 0;
  f.Run([&](auto&, sql::Database& db) {
    db.reset_error_callback();
    db.set_error_callback(base::BindRepeating(
        [](int, sql::Statement*) { ++review_sql_failures; }));
    CHECK(
        db.Execute("CREATE TABLE review_delete_fault(id INTEGER PRIMARY KEY)"));
    CHECK(db.Execute("INSERT INTO review_delete_fault VALUES(1)"));
    CHECK(
        db.Execute("CREATE TRIGGER review_fail_delete BEFORE DELETE ON visits "
                   "BEGIN INSERT INTO review_delete_fault VALUES(1); END"));
  });
  CHECK(!f.Change([&](auto& s) {
    return s.LearnDelete(f.authority, r.entity) &&
           s.AdvanceCursor(f.authority, 0, 1);
  }));
  CHECK_GT(review_sql_failures, 0);
  CHECK_EQ(f.Scalar("SELECT count(*) FROM visits"), "1");
  CHECK_EQ(f.Scalar("SELECT value FROM surf_history_meta WHERE key='cursor'"),
           "0");
  CHECK_EQ(f.Scalar("SELECT eligibility FROM surf_history_visits"), "remote");
  CHECK(f.Cached(r.url));
  CHECK_EQ(f.backend->QueryHistory(u"Offline", history::QueryOptions()).size(),
           1u);
  f.Run([&](auto&, sql::Database& db) {
    CHECK(db.Execute("DROP TRIGGER review_fail_delete"));
    db.reset_error_callback();
  });
  f.Restart();
  CHECK_EQ(f.backend->QueryHistory(u"Offline", history::QueryOptions()).size(),
           1u);
  CHECK(f.Change([&](auto& s) {
    return s.LearnDelete(f.authority, r.entity) &&
           s.AdvanceCursor(f.authority, 0, 1);
  }));
  CHECK(f.backend->QueryHistory(u"Offline", history::QueryOptions()).empty());
  puts(
      "PASS F5 failed delete rolls back cursor/cache/mapping and remains "
      "retryable after restart");
}
void AdditionalDeleteEntrypoints() {
  {
    Fixture f;
    f.Enable();
    auto a = f.Navigate(6201);
    f.Navigate(6202, "https://example.test/keep");
    f.backend->ExpireHistoryForTimes({a.time}, a.time,
                                     a.time + base::Microseconds(1));
    CHECK_EQ(f.Scalar("SELECT count(*) FROM surf_history_deleted"), "1");
    CHECK_EQ(
        f.Scalar(
            "SELECT count(*) FROM surf_history_outbox WHERE kind='delete'"),
        "1");
    f.Restart();
    CHECK_EQ(f.backend->QueryHistory(u"", history::QueryOptions()).size(), 1u);
  }
  {
    Fixture f;
    f.Enable();
    auto a = f.Navigate(6203);
    f.backend->DeleteURLsUntil({{a.url, a.time + base::Microseconds(1)}});
    CHECK_EQ(f.Scalar("SELECT count(*) FROM surf_history_deleted"), "1");
    f.Restart();
    CHECK(f.backend->QueryHistory(u"", history::QueryOptions()).empty());
  }
  puts(
      "PASS additional native ExpireHistoryForTimes and DeleteURLsUntil "
      "barriers/restart");
}
void SelfPullTitleWitness() {
  Fixture f;
  f.Enable();
  auto a = f.Navigate(6301);
  surf::history::Record original;
  std::string op;
  CHECK(f.Change([&](auto& s) {
    CHECK(s.GetRecord(
        std::stoll(f.Scalar("SELECT local_visit FROM surf_history_visits")),
        &original));
    std::vector<surf::history::Intent> intents;
    CHECK(s.Pending(&intents));
    CHECK_EQ(intents.size(), 1u);
    op = intents[0].op;
    return s.Seal(intents[0], "immutable-original-wire");
  }));
  f.backend->SetPageTitleForVisit(7, 6301, a.url, u"newer local title");
  CHECK_EQ(f.Scalar("SELECT title FROM surf_history_visits"),
           "newer local title");
  original.revision = 7;
  CHECK(
      f.Change([&](auto& s) { return s.ApplyRemote(f.authority, original); }));
  CHECK(f.Change([&](auto& s) { return s.Acknowledge(op, "duplicate", 7); }));
  f.Restart();
  CHECK_EQ(f.Scalar("SELECT title FROM surf_history_visits"),
           "newer local title");
  CHECK_EQ(f.Scalar("SELECT kind FROM surf_history_outbox"), "replace");
  puts(
      "PASS F6 self-pull preserves newer local title and queues CAS after "
      "receipt/restart");
}
void AuthorityNativeWitness() {
  Fixture f;
  f.authority.fence = "10";
  f.Enable();
  f.Navigate(6401);
  surf::history::Intent original;
  CHECK(f.Change([&](auto& s) {
    std::vector<surf::history::Intent> p;
    CHECK(s.Pending(&p));
    CHECK_EQ(p.size(), 1u);
    original = p[0];
    return true;
  }));
  auto stale = f.authority;
  f.authority.enabled = false;
  f.authority.fence = "11";
  f.Enable();
  f.Restart();
  CHECK(!f.Change([&](auto& s) { return s.SetAuthority(stale); }));
  CHECK(!f.Change([&](auto& s) { return s.Seal(original, "stale-wire"); }));
  CHECK(f.Change([&](auto& s) {
    std::vector<surf::history::Intent> p;
    CHECK(s.Uploadable(&p));
    CHECK(p.empty());
    return true;
  }));
  puts(
      "PASS F1 stale fence cannot reenable/seal after persisted disable and "
      "restart");
}
void RejectedRootCommit() {
  Fixture f;
  f.Enable();
  auto r = Remote();
  bool outcome = true;
  f.Run([&](auto& h, sql::Database& db) {
    outcome = h.Run([&](auto& s) {
      CHECK(s.ApplyRemote(f.authority, r));
      CHECK(s.AdvanceCursor(f.authority, 0, 1));
      // A nested transaction abort marks Chromium's enclosing transaction
      // failed.
      CHECK(db.BeginTransactionDeprecated());
      db.RollbackTransactionDeprecated();
      return true;
    });
  });
  CHECK(!outcome);
  CHECK(!f.Cached(r.url));
  CHECK(f.backend->QueryHistory(u"", history::QueryOptions()).empty());
  CHECK_EQ(f.Scalar("SELECT value FROM surf_history_meta WHERE key='cursor'"),
           "0");
  f.Restart();
  CHECK(!f.Cached(r.url));
  puts(
      "PASS native rejected root transaction returns false, rolls back "
      "cursor/projection and discards import cache notifications");
}
surf::history::Record RemoteVariant(const std::string& url,
                                    int generation = 1) {
  auto original = Remote();
  auto payload =
      base::JSONReader::ReadDict(original.payload, base::JSON_PARSE_RFC);
  CHECK(payload);
  const auto entity = std::to_string(generation) + ":" +
                      base::Uuid::GenerateRandomV4().AsLowercaseString();
  payload->Set("visit_id", entity);
  payload->Set("url", url);
  base::ListValue chain;
  chain.Append(url);
  payload->Set("redirect_chain", std::move(chain));
  std::string encoded;
  CHECK(base::JSONWriter::Write(*payload, &encoded));
  auto record =
      surf::history::DecodeVerifiedRecord(entity, original.device, 1, encoded);
  CHECK(record);
  return *record;
}
void MixedForeignOwnership() {
  Fixture f;
  f.Enable();
  f.Navigate(7100);
  auto recovered = f.Scalar("SELECT entity FROM surf_history_visits");
  CHECK(f.Change([&](auto& s) {
    return s.LearnClear(f.authority, 2) && s.RecoverLocalOnly(recovered);
  }));
  f.authority.generation = 2;
  f.authority.fence = "2";
  f.Enable();
  auto remote = RemoteVariant("https://surf.test/keep", 2);
  CHECK(f.Change([&](auto& s) { return s.ApplyRemote(f.authority, remote); }));
  history::VisitRow google;
  google.visit_time = base::Time::Now();
  google.transition = ui::PageTransitionFromInt(
      ui::PAGE_TRANSITION_TYPED | ui::PAGE_TRANSITION_CHAIN_START |
      ui::PAGE_TRANSITION_CHAIN_END);
  google.originator_cache_guid = "google-device";
  google.is_known_to_sync = true;
  CHECK_GT(f.backend->AddSyncedVisit(GURL("https://google.test/remove"),
                                     u"Google visit", false, google,
                                     std::nullopt, std::nullopt),
           0);
  CHECK(f.backend->CommitSurfChanges());
  f.backend->DeleteAllForeignVisitsAndResetIsKnownToSync();
  base::RunLoop().RunUntilIdle();
  CHECK(f.backend->CommitSurfChanges());
  f.Restart();
  CHECK_EQ(f.Scalar("SELECT count(*) FROM visits WHERE "
                    "originator_cache_guid='google-device'"),
           "0");
  CHECK_EQ(f.Scalar("SELECT count(*) FROM visits WHERE originator_cache_guid "
                    "GLOB 'surf:*' AND is_known_to_sync=1"),
           "2");
  CHECK_EQ(
      f.Scalar("SELECT count(*) FROM surf_history_outbox WHERE kind='delete'"),
      "0");
  CHECK_EQ(f.Scalar("SELECT count(*) FROM surf_history_visits WHERE "
                    "eligibility='never' AND local_visit IS NOT NULL"),
           "1");
  CHECK_EQ(f.backend->QueryHistory(u"", history::QueryOptions()).size(), 2u);
  CHECK(f.Cached(remote.url));
  CHECK(f.Change([&](auto& s) { return s.ApplyRemote(f.authority, remote); }));
  CHECK_EQ(f.Scalar("SELECT count(*) FROM visits"), "2");
  puts(
      "PASS F4 mixed Google/Surf/never cleanup isolates ownership across "
      "restart");
}
void MultiDeleteFailure() {
  for (bool clear : {false, true}) {
    for (int failing : {0, 1}) {
      Fixture f;
      f.Enable();
      auto first = RemoteVariant("https://batch.test/first");
      auto second = RemoteVariant("https://batch.test/second");
      CHECK(f.Change([&](auto& s) {
        return s.ApplyRemote(f.authority, first) &&
               s.ApplyRemote(f.authority, second);
      }));
      const auto fail_id =
          f.Scalar(failing == 0 ? "SELECT MIN(id) FROM visits"
                                : "SELECT MAX(id) FROM visits");
      review_sql_failures = 0;
      f.Run([&](auto&, sql::Database& db) {
        db.reset_error_callback();
        db.set_error_callback(base::BindRepeating(
            [](int, sql::Statement*) { ++review_sql_failures; }));
        CHECK(db.Execute("CREATE TABLE repair_fault(id INTEGER PRIMARY KEY)"));
        CHECK(db.Execute("INSERT INTO repair_fault VALUES(1)"));
        std::string trigger =
            "CREATE TRIGGER repair_fail BEFORE DELETE ON visits WHEN OLD.id=" +
            fail_id + " BEGIN INSERT INTO repair_fault VALUES(1); END";
        CHECK(db.Execute(trigger));
      });
      CHECK(!f.Change([&](auto& s) {
        if (clear) {
          auto next = f.authority;
          next.generation = 2;
          return s.LearnClear(f.authority, 2) && s.AdvanceCursor(next, 0, 1);
        }
        return s.LearnDelete(f.authority, first.entity) &&
               s.LearnDelete(f.authority, second.entity) &&
               s.AdvanceCursor(f.authority, 0, 1);
      }));
      CHECK_GT(review_sql_failures, 0);
      CHECK_EQ(f.Scalar("SELECT count(*) FROM visits"), "2");
      CHECK_EQ(f.Scalar("SELECT count(*) FROM surf_history_visits WHERE "
                        "local_visit IS NOT NULL AND eligibility='remote'"),
               "2");
      CHECK_EQ(
          f.Scalar("SELECT value FROM surf_history_meta WHERE key='cursor'"),
          "0");
      CHECK_EQ(
          f.Scalar(
              "SELECT value FROM surf_history_meta WHERE key='generation'"),
          "1");
      CHECK_EQ(f.Scalar("SELECT count(*) FROM surf_history_deleted"), "0");
      CHECK(f.Cached(first.url));
      CHECK(f.Cached(second.url));
      CHECK_EQ(f.backend->QueryHistory(u"", history::QueryOptions()).size(),
               2u);
      f.Run([&](auto&, sql::Database& db) {
        CHECK(db.Execute("DROP TRIGGER repair_fail"));
        db.reset_error_callback();
      });
      f.Restart();
      CHECK(f.Cached(first.url));
      CHECK(f.Cached(second.url));
      CHECK_EQ(f.backend->QueryHistory(u"", history::QueryOptions()).size(),
               2u);
      CHECK(f.Change([&](auto& s) {
        if (clear)
          return s.LearnClear(f.authority, 2);
        return s.LearnDelete(f.authority, first.entity) &&
               s.LearnDelete(f.authority, second.entity) &&
               s.AdvanceCursor(f.authority, 0, 1);
      }));
      f.Restart();
      CHECK(f.backend->QueryHistory(u"", history::QueryOptions()).empty());
      CHECK(!f.Cached(first.url));
      CHECK(!f.Cached(second.url));
    }
  }
  puts(
      "PASS F5 first/later multi-delete and clear faults roll back "
      "disk/cache/cursor and retry");
}
void FailedTitlePostcondition() {
  Fixture f;
  f.Enable();
  auto remote = Remote();
  CHECK(f.Change([&](auto& s) { return s.ApplyRemote(f.authority, remote); }));
  review_sql_failures = 0;
  f.Run([&](auto&, sql::Database& db) {
    db.reset_error_callback();
    db.set_error_callback(base::BindRepeating(
        [](int, sql::Statement*) { ++review_sql_failures; }));
    CHECK(db.Execute("CREATE TABLE repair_fault(id INTEGER PRIMARY KEY)"));
    CHECK(db.Execute("INSERT INTO repair_fault VALUES(1)"));
    CHECK(
        db.Execute("CREATE TRIGGER repair_title_fail BEFORE UPDATE OF title ON "
                   "urls BEGIN INSERT INTO repair_fault VALUES(1); END"));
  });
  remote.title = "Replacement";
  remote.revision = 2;
  auto payload =
      base::JSONReader::ReadDict(remote.payload, base::JSON_PARSE_RFC);
  payload->Set("title", remote.title);
  CHECK(base::JSONWriter::Write(*payload, &remote.payload));
  CHECK(!f.Change([&](auto& s) {
    return s.ApplyRemote(f.authority, remote) &&
           s.AdvanceCursor(f.authority, 0, 1);
  }));
  CHECK_GT(review_sql_failures, 0);
  CHECK_EQ(f.Scalar("SELECT title FROM surf_history_visits"),
           "Offline archive");
  CHECK_EQ(f.Scalar("SELECT title FROM urls"), "Offline archive");
  CHECK_EQ(f.Scalar("SELECT value FROM surf_history_meta WHERE key='cursor'"),
           "0");
  history::URLRow cached;
  CHECK(f.delegate->memory->db()->GetRowForURL(GURL(remote.url), &cached));
  CHECK_EQ(cached.title(), u"Offline archive");
  f.Run([&](auto&, sql::Database& db) {
    CHECK(db.Execute("DROP TRIGGER repair_title_fail"));
    db.reset_error_callback();
  });
  f.Restart();
  CHECK(f.Change([&](auto& s) {
    return s.ApplyRemote(f.authority, remote) &&
           s.AdvanceCursor(f.authority, 0, 1);
  }));
  CHECK_EQ(f.Scalar("SELECT title FROM urls"), "Replacement");
  puts(
      "PASS analogous SetTitle failure preserves metadata/cursor/cache and "
      "retries");
}
void MissingRootTransaction() {
  Fixture f;
  f.Enable();
  auto r = Remote();
  bool called = false;
  f.Run([&](auto& adapter, sql::Database& db) {
    db.RollbackTransactionDeprecated();
    CHECK(!db.HasActiveTransactions());
    CHECK(!adapter.Run([&](auto& s) {
      called = true;
      return s.ApplyRemote(f.authority, r);
    }));
    CHECK(!called);
    CHECK(db.BeginTransactionDeprecated());
  });
  CHECK(f.backend->QueryHistory(u"", history::QueryOptions()).empty());
  f.Restart();
  CHECK(f.backend->QueryHistory(u"", history::QueryOptions()).empty());
  puts(
      "PASS absent root transaction rejects external mutation before any "
      "write");
}
void TitleOrderingMatrix() {
  for (bool pull_first : {false, true}) {
    Fixture f;
    f.Enable();
    auto args = f.Navigate(pull_first ? 7201 : 7202);
    int64_t local =
        std::stoll(f.Scalar("SELECT local_visit FROM surf_history_visits"));
    surf::history::Record original;
    surf::history::Intent operation;
    CHECK(f.Change([&](auto& s) {
      CHECK(s.GetRecord(local, &original));
      std::vector<surf::history::Intent> intents;
      CHECK(s.Pending(&intents));
      CHECK_EQ(intents.size(), 1u);
      operation = intents[0];
      return s.Seal(operation, "original-wire");
    }));
    for (int round = 0; round != 2; ++round) {
      if (round == 0) {
        f.backend->SetPageTitleForVisit(7, args.nav_entry_id, args.url, u"B1");
        f.backend->SetPageTitleForVisit(7, args.nav_entry_id, args.url, u"B2");
      } else {
        f.Run([&](auto& adapter, auto&) {
          CHECK(adapter.Run([&](auto&) {
            return adapter.UpdateTitle(local, u"C1") &&
                   adapter.UpdateTitle(local, u"C2");
          }));
        });
      }
      const std::string expected = round == 0 ? "B2" : "C2";
      original.revision = 7 + round;
      if (pull_first)
        CHECK(f.Change(
            [&](auto& s) { return s.ApplyRemote(f.authority, original); }));
      CHECK_EQ(f.Scalar("SELECT wire FROM surf_history_outbox"),
               round == 0 ? "original-wire" : "replacement-wire");
      CHECK(f.Change([&](auto& s) {
        return s.Acknowledge(operation.op, "accepted", original.revision);
      }));
      if (!pull_first)
        CHECK(f.Change(
            [&](auto& s) { return s.ApplyRemote(f.authority, original); }));
      CHECK(f.Change([&](auto& s) {
        return s.ApplyRemote(f.authority, original) &&
               s.Acknowledge(operation.op, "duplicate", original.revision);
      }));
      f.Restart();
      CHECK_EQ(f.Scalar("SELECT title FROM surf_history_visits"), expected);
      CHECK_EQ(f.Scalar("SELECT count(*) FROM surf_history_outbox"), "1");
      CHECK(f.Change([&](auto& s) {
        CHECK(s.GetRecord(local, &original));
        std::vector<surf::history::Intent> intents;
        CHECK(s.Pending(&intents));
        CHECK_EQ(intents.size(), 1u);
        operation = intents[0];
        CHECK_EQ(operation.kind, "replace");
        CHECK_EQ(operation.base_seq, std::to_string(7 + round));
        return s.Seal(operation, "replacement-wire");
      }));
    }
    CHECK(f.Change(
        [&](auto& s) { return s.Acknowledge(operation.op, "accepted", 9); }));
    CHECK_EQ(f.Scalar("SELECT count(*) FROM surf_history_outbox"), "0");
    CHECK_EQ(f.Scalar("SELECT count(*) FROM surf_history_desired"), "0");
  }
  puts(
      "PASS F6 create/replace pull and receipt ordering, multiple titles, "
      "duplicate receipts and restart");
}

void CaptureWithoutRootStopsBeforeWrite() {
  Fixture f;
  f.Close();
  const pid_t child = fork();
  CHECK_GE(child, 0);
  if (child == 0) {
    close(STDERR_FILENO);  // Expected CHECK, no core dump under the runner.
    f.Open();
    f.Run(
        [&](auto&, sql::Database& db) { db.RollbackTransactionDeprecated(); });
    f.Navigate(7300);
    _exit(4);
  }
  int status;
  CHECK_EQ(waitpid(child, &status, 0), child);
  CHECK(WIFSIGNALED(status));
  CHECK_EQ(WTERMSIG(status), SIGABRT);
  f.Open();
  CHECK_EQ(f.Scalar("SELECT count(*) FROM visits"), "0");
  CHECK_EQ(f.Scalar("SELECT count(*) FROM surf_history_visits"), "0");
  CHECK_EQ(f.Scalar("SELECT count(*) FROM surf_history_outbox"), "0");
  puts(
      "PASS absent root transaction stops native capture before a one-sided "
      "write");
}
void LocalClearFailureIsAtomic() {
  for (int failing : {0, 1}) {
    Fixture f;
    f.Enable();
    auto first = RemoteVariant("https://localclear.test/first");
    auto second = RemoteVariant("https://localclear.test/second");
    CHECK(f.Change([&](auto& s) {
      return s.ApplyRemote(f.authority, first) &&
             s.ApplyRemote(f.authority, second);
    }));
    const auto fail_id = f.Scalar(failing == 0 ? "SELECT MIN(id) FROM visits"
                                               : "SELECT MAX(id) FROM visits");
    review_sql_failures = 0;
    f.Run([&](auto&, sql::Database& db) {
      db.reset_error_callback();
      db.set_error_callback(base::BindRepeating(
          [](int, sql::Statement*) { ++review_sql_failures; }));
      CHECK(db.Execute("CREATE TABLE repair_fault(id INTEGER PRIMARY KEY)"));
      CHECK(db.Execute("INSERT INTO repair_fault VALUES(1)"));
      CHECK(db.Execute(
          "CREATE TRIGGER repair_local_clear BEFORE DELETE ON visits WHEN "
          "OLD.id=" +
          fail_id + " BEGIN INSERT INTO repair_fault VALUES(1); END"));
    });
    f.backend->ExpireHistoryBetween({}, std::nullopt, base::Time(),
                                    base::Time::Max(), true);
    CHECK_GT(review_sql_failures, 0);
    CHECK_EQ(f.Scalar("SELECT count(*) FROM visits"), "2");
    CHECK_EQ(f.Scalar("SELECT count(*) FROM surf_history_visits WHERE "
                      "local_visit IS NOT NULL"),
             "2");
    CHECK_EQ(f.Scalar("SELECT count(*) FROM surf_history_deleted"), "0");
    CHECK(f.Cached(first.url));
    CHECK(f.Cached(second.url));
    f.Run([&](auto&, sql::Database& db) {
      CHECK(db.Execute("DROP TRIGGER repair_local_clear"));
      db.reset_error_callback();
    });
    f.Restart();
    CHECK_EQ(f.backend->QueryHistory(u"", history::QueryOptions()).size(), 2u);
    f.backend->ExpireHistoryBetween({}, std::nullopt, base::Time(),
                                    base::Time::Max(), true);
    f.Restart();
    CHECK(f.backend->QueryHistory(u"", history::QueryOptions()).empty());
    CHECK(!f.Cached(first.url));
    CHECK(!f.Cached(second.url));
  }
  puts(
      "PASS local all-history first/later SQL faults preserve "
      "disk/cache/barriers and retry");
}

void LaterRemoteTitleAfterOwnReceipt() {
  for (bool pull_first : {false, true}) {
    Fixture f;
    f.Enable();
    auto args = f.Navigate(pull_first ? 7401 : 7402);
    surf::history::Record record;
    surf::history::Intent operation;
    const auto local =
        std::stoll(f.Scalar("SELECT local_visit FROM surf_history_visits"));
    CHECK(f.Change([&](auto& s) {
      std::vector<surf::history::Intent> pending;
      CHECK(s.Pending(&pending));
      CHECK_EQ(pending.size(), 1u);
      operation = pending[0];
      return s.Seal(operation, "create-wire") &&
             s.Acknowledge(operation.op, "accepted", 7);
    }));
    f.backend->SetPageTitleForVisit(7, args.nav_entry_id, args.url, u"local B");
    CHECK(f.Change([&](auto& s) {
      CHECK(s.GetRecord(local, &record));
      std::vector<surf::history::Intent> pending;
      CHECK(s.Pending(&pending));
      CHECK_EQ(pending.size(), 1u);
      operation = pending[0];
      return s.Seal(operation, "replace-wire");
    }));
    record.title = "remote C";
    record.revision = 9;
    auto payload =
        base::JSONReader::ReadDict(record.payload, base::JSON_PARSE_RFC);
    CHECK(payload);
    payload->Set("title", record.title);
    CHECK(base::JSONWriter::Write(*payload, &record.payload));
    if (pull_first)
      CHECK(f.Change(
          [&](auto& s) { return s.ApplyRemote(f.authority, record); }));
    CHECK(f.Change(
        [&](auto& s) { return s.Acknowledge(operation.op, "accepted", 8); }));
    if (!pull_first)
      CHECK(f.Change(
          [&](auto& s) { return s.ApplyRemote(f.authority, record); }));
    f.Restart();
    CHECK_EQ(f.Scalar("SELECT title FROM surf_history_visits"), "remote C");
    CHECK_EQ(f.Scalar("SELECT title FROM urls"), "remote C");
    CHECK_EQ(f.Scalar("SELECT count(*) FROM surf_history_outbox"), "0");
    CHECK_EQ(f.Scalar("SELECT count(*) FROM surf_history_desired"), "0");
    CHECK_EQ(f.Scalar("SELECT count(*) FROM surf_history_confirmed"), "0");
  }
  puts(
      "PASS F6 later confirmed remote title wins after own earlier receipt "
      "without echo");
}
int main(int argc, char** argv) {
  base::AtExitManager exit_manager;
  base::CommandLine::Init(argc, argv);
  CHECK(base::i18n::InitializeICU());
  base::SingleThreadTaskExecutor executor;
  AcknowledgedClearWitness();
  DelayedReceiptAfterClear();
  QuarantineLocalClearWitness();
  ForeignCleanupWitness();
  FailedDeleteWitness();
  AdditionalDeleteEntrypoints();
  SelfPullTitleWitness();
  AuthorityNativeWitness();
  RejectedRootCommit();
  MixedForeignOwnership();
  MultiDeleteFailure();
  FailedTitlePostcondition();
  MissingRootTransaction();
  TitleOrderingMatrix();
  CaptureWithoutRootStopsBeforeWrite();
  LocalClearFailureIsAtomic();
  LaterRemoteTitleAfterOwnReceipt();
  return 0;
}
