// Standalone executable using the REAL pinned Chromium HistoryBackend, SQL,
// VisitTracker, query/search, and deletion code, plus the production Surf
// adapter.
#include <sys/wait.h>
#include <unistd.h>
#include <cstdio>
#include "base/at_exit.h"
#include "base/check.h"
#include "base/command_line.h"
#include "base/files/scoped_temp_dir.h"
#include "base/functional/bind.h"
#include "base/i18n/icu_util.h"
#include "base/json/json_reader.h"
#include "base/json/json_writer.h"
#include "base/memory/raw_ptr.h"
#include "base/memory/ref_counted.h"
#include "base/run_loop.h"
#include "base/task/single_thread_task_executor.h"
#include "base/task/single_thread_task_runner.h"
#include "base/time/time.h"
#include "components/history/core/browser/history_backend.h"
#include "components/history/core/browser/history_backend_client.h"
#include "components/history/core/browser/history_database.h"
#include "components/history/core/browser/history_database_params.h"
#include "components/history/core/browser/history_types.h"
#include "components/history/core/browser/in_memory_database.h"
#include "components/history/core/browser/in_memory_history_backend.h"
#include "sql/database.h"
#include "sql/statement.h"
#include "surf/native/history/chromium_history.h"
#include "ui/base/page_transition_types.h"

namespace {
class Delegate final : public history::HistoryBackend::Delegate {
 public:
  bool CanAddURL(const GURL& url) const override { return url.is_valid(); }
  void NotifyProfileError(sql::InitStatus, const std::string&) override {
    CHECK(false);
  }
  void SetInMemoryBackend(
      std::unique_ptr<history::InMemoryHistoryBackend> backend) override {
    memory = std::move(backend);
  }
  void NotifyFaviconsChanged(const std::set<GURL>&, const GURL&) override {}
  void NotifyURLVisited(history::VisitedURLInfo visit) override {
    if (memory)
      static_cast<history::HistoryServiceObserver*>(memory.get())
          ->OnURLVisited(nullptr, visit);
  }
  void NotifyURLsModified(const history::URLRows& rows) override {
    if (memory)
      static_cast<history::HistoryServiceObserver*>(memory.get())
          ->OnURLsModified(nullptr, rows);
  }
  void NotifyDeletions(history::DeletionInfo deletion) override {
    if (memory)
      static_cast<history::HistoryServiceObserver*>(memory.get())
          ->OnHistoryDeletions(nullptr, deletion);
  }
  void NotifyVisitedLinksAdded(const history::HistoryAddPageArgs&) override {}
  void NotifyVisitedLinksDeleted(
      const std::vector<history::DeletedVisitedLink>&) override {}
  void NotifyKeywordSearchTermUpdated(const history::URLRow&,
                                      history::KeywordID,
                                      const std::u16string&) override {}
  void NotifyKeywordSearchTermDeleted(history::URLID) override {}
  void DBLoaded() override {}
  std::unique_ptr<history::InMemoryHistoryBackend> memory;
};
class Fixture {
 public:
  Fixture() {
    CHECK(dir.CreateUniqueTempDir());
    Open();
  }
  ~Fixture() { Close(); }
  void Open() {
    auto owner = std::make_unique<Delegate>();
    delegate = owner.get();
    backend = base::MakeRefCounted<history::HistoryBackend>(
        std::move(owner), nullptr,
        base::SingleThreadTaskRunner::GetCurrentDefault());
    backend->Init(
        false, history::HistoryDatabaseParams(dir.GetPath(), 0, 1,
                                              version_info::Channel::UNKNOWN));
  }
  void Close() {
    if (backend) {
      backend->Closing();
      delegate = nullptr;
      backend.reset();
      base::RunLoop().RunUntilIdle();
    }
  }
  void Restart() {
    Close();
    Open();
  }
  void Run(const std::function<void(surf::history::ChromiumHistory&,
                                    sql::Database&)>& callback) {
    backend->RunDBTask(base::BindOnce(
        [](const std::function<void(surf::history::ChromiumHistory&,
                                    sql::Database&)>& fn,
           history::HistoryBackend* b, history::URLDatabase* db) {
          CHECK(db);
          auto* h = static_cast<history::HistoryDatabase*>(db);
          surf::history::ChromiumHistory adapter(*b, *h);
          fn(adapter, h->GetSurfDatabase());
        },
        callback));
  }
  std::string Scalar(const std::string& query) {
    std::string result;
    Run([&](auto&, sql::Database& db) {
      sql::Statement s(db.GetUniqueStatement(query));
      CHECK(s.Step());
      result = s.ColumnString(0);
    });
    return result;
  }
  history::HistoryAddPageArgs Navigate(
      int navigation,
      const std::string& url = "https://example.test/final",
      history::RedirectList redirects = {}) {
    history::HistoryAddPageArgs args;
    args.url = GURL(url);
    args.time = base::Time::Now();
    args.context_id = 7;
    args.nav_entry_id = navigation;
    args.local_navigation_id = navigation;
    args.transition = ui::PAGE_TRANSITION_LINK;
    args.redirects = std::move(redirects);
    args.title = u"initial";
    backend->AddPage(args);
    return args;
  }
  bool Change(const std::function<bool(surf::history::Store&)>& action) {
    bool ok = false;
    Run([&](auto& h, auto&) { ok = h.Run(action); });
    return ok;
  }
  void Enable() {
    CHECK(Change([&](auto& s) { return s.SetAuthority(authority); }));
  }
  bool Cached(const std::string& url) {
    history::URLRow row;
    return delegate->memory->db()->GetRowForURL(GURL(url), &row) != 0;
  }
  raw_ptr<Delegate> delegate = nullptr;
  surf::history::Authority authority{"account", "stream", "device",
                                     "1",       1,        true};
  base::ScopedTempDir dir;
  scoped_refptr<history::HistoryBackend> backend;
};
void CaptureRedirectAndTitle() {
  Fixture f;
  f.Enable();
  auto first = f.Navigate(
      101, "https://example.test/final",
      {GURL("https://example.test/start"), GURL("https://example.test/middle"),
       GURL("https://example.test/final")});
  CHECK_EQ(f.Scalar("SELECT count(*) FROM visits"), "3");
  CHECK_EQ(f.Scalar("SELECT count(*) FROM surf_history_visits"), "1");
  CHECK_EQ(f.Scalar("SELECT redirects FROM surf_history_visits"),
           "[\"https://example.test/start\",\"https://example.test/"
           "middle\",\"https://example.test/final\"]");
  f.backend->AddPage(first);
  CHECK_EQ(f.Scalar("SELECT count(*) FROM visits"), "3");
  f.Navigate(102, "https://example.test/next");
  f.backend->SetPageTitleForVisit(7, 101, first.url, u"late first title");
  CHECK_EQ(f.Scalar("SELECT title FROM surf_history_visits WHERE "
                    "url='https://example.test/final'"),
           "late first title");
  CHECK_EQ(f.Scalar("SELECT title FROM surf_history_visits WHERE "
                    "url='https://example.test/next'"),
           "initial");
  f.backend->SetPageTitleForVisit(7, 999, first.url, u"unassociated");
  CHECK_EQ(f.Scalar("SELECT title FROM surf_history_visits WHERE "
                    "url='https://example.test/final'"),
           "late first title");
  CHECK(f.backend->CommitSurfChanges());
  f.Restart();
  CHECK_EQ(f.Scalar("SELECT count(*) FROM surf_history_visits"), "2");
  CHECK_EQ(f.Scalar("SELECT count(*) FROM surf_history_outbox"), "2");
  std::puts(
      "PASS real backend redirect grouping, duplicate callback, delayed title "
      "association, restart");
}
void Exclusions() {
  Fixture f;
  f.Enable();
  f.Navigate(201, "chrome://settings/");
  f.Navigate(202, "file:///tmp/example");
  f.Navigate(203, "https://user:pass@example.test/");
  f.Navigate(204, "https://example.test/?access_token=secret");
  f.Navigate(208, "https://example.test/?%61ccess_token=secret");
  f.Navigate(205, "https://example.test/final",
             {GURL("https://example.test/?code=secret"),
              GURL("https://example.test/final")});
  auto args = f.Navigate(206, "https://example.test/ok");
  args.local_navigation_id = 207;
  args.nav_entry_id = 207;
  args.hidden = true;
  args.transition = ui::PAGE_TRANSITION_MANUAL_SUBFRAME;
  f.backend->AddPage(args);
  CHECK_EQ(f.Scalar("SELECT count(*) FROM surf_history_visits"), "1");
  std::puts(
      "PASS real backend internal/file/credentials/sensitive redirect/subframe "
      "exclusion");
}
surf::history::Record Remote() {
  auto record = surf::history::DecodeVerifiedRecord(
      "1:00000000-0000-4000-8000-000000000001", "remote-device", 1,
      R"({"visit_id":"1:00000000-0000-4000-8000-000000000001","navigation_id":"00000000-0000-4000-8000-000000000002","url":"https://offline.test/archive","title":"Offline archive","visited_at":"2001-01-01T00:00:00.000Z","transition":"typed","redirect_chain":["https://offline.test/archive"],"future_optional":"preserve me"})");
  CHECK(record);
  return *record;
}
void RemoteOfflineSearchAndDelete() {
  Fixture f;
  f.Enable();
  auto record = Remote();
  CHECK(f.Change([&](auto& s) { return s.ApplyRemote(f.authority, record); }));
  CHECK_EQ(f.Scalar("SELECT count(*) FROM surf_history_outbox"), "0");
  CHECK(f.backend->CommitSurfChanges());
  f.Restart();
  CHECK(f.Cached(record.url));
  auto results = f.backend->QueryHistory(u"Offline", history::QueryOptions());
  CHECK_EQ(results.size(), 1u);
  CHECK_EQ(results[0].url(), GURL(record.url));
  CHECK_LT(results[0].visit_time(), base::Time::Now() - base::Days(3650));
  f.backend->DeleteURLs({GURL(record.url)});
  // Barrier must exist before a restart/reconciliation could repair a gap.
  CHECK_EQ(f.Scalar("SELECT count(*) FROM surf_history_deleted"), "1");
  CHECK_EQ(f.Scalar("SELECT kind FROM surf_history_outbox"), "delete");
  CHECK(f.backend->CommitSurfChanges());
  f.Restart();
  CHECK(f.Change([&](auto& s) { return s.ApplyRemote(f.authority, record); }));
  CHECK(f.backend->QueryHistory(u"Offline", history::QueryOptions()).empty());
  CHECK(!f.Cached(record.url));
  CHECK_EQ(f.Scalar("SELECT kind FROM surf_history_outbox"), "delete");
  std::puts(
      "PASS real backend remote import, offline restart/search, explicit "
      "delete, delayed import, no echo");
}
void ClearAndNeverUpload() {
  Fixture f;
  f.Enable();
  f.Navigate(301);
  const auto entity = f.Scalar("SELECT entity FROM surf_history_visits");
  CHECK(f.Change([&](auto& s) { return s.LearnClear(f.authority, 2); }));
  CHECK(f.backend->QueryHistory(u"", history::QueryOptions()).empty());
  CHECK(f.backend->CommitSurfChanges());
  f.Restart();
  CHECK(f.Change([&](auto& s) { return s.RecoverLocalOnly(entity); }));
  CHECK_EQ(f.Scalar("SELECT eligibility FROM surf_history_visits"), "never");
  CHECK_EQ(f.backend->QueryHistory(u"", history::QueryOptions()).size(), 1u);
  CHECK(f.backend->CommitSurfChanges());
  f.Restart();
  CHECK_EQ(f.Scalar("SELECT eligibility FROM surf_history_visits"), "never");
  std::puts(
      "PASS real backend clear barrier, quarantine, local-only recovery across "
      "restart");
}
void AbortedNativeImportAndDelete() {
  Fixture f;
  f.Enable();
  const auto r = Remote();
  CHECK(!f.Change([&](auto& s) {
    CHECK(s.ApplyRemote(f.authority, r));
    CHECK(s.AdvanceCursor(f.authority, 0, 1));
    return false;
  }));
  CHECK(f.backend->QueryHistory(u"", history::QueryOptions()).empty());
  CHECK(!f.Cached(r.url));
  CHECK_EQ(f.Scalar("SELECT value FROM surf_history_meta WHERE key='cursor'"),
           "0");
  // A later invalid replacement aborts the entire imported batch.
  CHECK(!f.Change([&](auto& s) {
    CHECK(s.ApplyRemote(f.authority, r));
    auto invalid = r;
    invalid.url = "https://immutable-change.test";
    invalid.revision = 2;
    return s.ApplyRemote(f.authority, invalid);
  }));
  CHECK(f.backend->QueryHistory(u"", history::QueryOptions()).empty());
  CHECK(!f.Cached(r.url));
  CHECK(f.Change([&](auto& s) { return s.ApplyRemote(f.authority, r); }));
  CHECK(f.Cached(r.url));
  CHECK(!f.Change([&](auto& s) {
    CHECK(s.LearnDelete(f.authority, r.entity));
    return false;
  }));
  CHECK_EQ(f.backend->QueryHistory(u"", history::QueryOptions()).size(), 1u);
  CHECK(f.Cached(r.url));
  CHECK(
      f.Change([&](auto& s) { return s.LearnDelete(f.authority, r.entity); }));
  CHECK(f.backend->QueryHistory(u"", history::QueryOptions()).empty());
  CHECK(!f.Cached(r.url));
  std::puts(
      "PASS real backend aborted import/invalid batch/delete leave disk and "
      "in-memory cache consistent");
}

void LocalDefaultAndExplicitSelections() {
  Fixture f;
  auto before = f.Navigate(401, "https://local.test/before");
  CHECK_EQ(f.Scalar("SELECT count(*) FROM surf_history_outbox"), "0");
  CHECK(f.backend->CommitSurfChanges());
  f.Restart();
  CHECK_EQ(f.backend->QueryHistory(u"", history::QueryOptions()).size(), 1u);
  f.Enable();
  auto first = f.Navigate(402, "https://local.test/one");
  auto second = f.Navigate(403, "https://local.test/two");
  f.backend->ExpireHistoryBetween({first.url}, std::nullopt, first.time,
                                  first.time + base::Microseconds(1), true);
  CHECK_EQ(
      f.Scalar("SELECT count(*) FROM surf_history_outbox WHERE kind='delete'"),
      "1");
  CHECK_EQ(f.backend->QueryHistory(u"", history::QueryOptions()).size(), 2u);
  f.backend->ExpireHistoryBetween({}, std::nullopt, base::Time(),
                                  base::Time::Max(), true);
  CHECK(f.backend->QueryHistory(u"", history::QueryOptions()).empty());
  CHECK_EQ(
      f.Scalar("SELECT count(*) FROM surf_history_outbox WHERE kind='delete'"),
      "2");
  CHECK_EQ(
      f.Scalar("SELECT count(*) FROM surf_history_outbox WHERE kind='clear'"),
      "0");
  f.Navigate(404, "https://local.test/after");
  f.backend->DeleteURLs({GURL("https://local.test/after")});
  CHECK_EQ(
      f.Scalar("SELECT count(*) FROM surf_history_outbox WHERE kind='delete'"),
      "3");
  std::puts(
      "PASS real backend account-free default, URL/time selection, clear all, "
      "trigger recreation");
}
void PayloadValidation() {
  const auto r = Remote();
  CHECK(!surf::history::DecodeVerifiedRecord(r.entity, r.device, 1, "{}"));
  CHECK(
      !surf::history::DecodeVerifiedRecord("1:other", r.device, 1, r.payload));
  auto payload = base::JSONReader::ReadDict(r.payload, base::JSON_PARSE_RFC);
  CHECK(payload);
  payload->Set("url", "file:///tmp/secret");
  std::string encoded;
  CHECK(base::JSONWriter::Write(*payload, &encoded));
  CHECK(!surf::history::DecodeVerifiedRecord(r.entity, r.device, 1, encoded));
  payload->Set("url", r.url);
  payload->Set("title", std::string(4097, 'x'));
  CHECK(base::JSONWriter::Write(*payload, &encoded));
  CHECK(!surf::history::DecodeVerifiedRecord(r.entity, r.device, 1, encoded));
  CHECK(r.payload.find("preserve me") != std::string::npos);
  std::puts(
      "PASS native decrypted-payload validation and optional-field retention");
}

void AbruptProcessExitBeforeCommit() {
  Fixture f;
  f.Enable();
  f.Close();
  const pid_t child = fork();
  CHECK_GE(child, 0);
  if (child == 0) {
    f.Open();
    f.Navigate(501);
    _exit(0);
  }
  int status = 0;
  CHECK_EQ(waitpid(child, &status, 0), child);
  CHECK(WIFEXITED(status));
  CHECK_EQ(WEXITSTATUS(status), 0);
  f.Open();
  CHECK_EQ(f.Scalar("SELECT count(*) FROM visits"), "0");
  CHECK_EQ(f.Scalar("SELECT count(*) FROM surf_history_outbox"), "0");
  std::puts(
      "PASS real backend abrupt process exit rolls back visit and outbox "
      "together");
}

}  // namespace
int main(int argc, char** argv) {
  base::AtExitManager exit_manager;
  base::CommandLine::Init(argc, argv);
  CHECK(base::i18n::InitializeICU());
  base::SingleThreadTaskExecutor executor;
  CaptureRedirectAndTitle();
  Exclusions();
  RemoteOfflineSearchAndDelete();
  ClearAndNeverUpload();
  AbortedNativeImportAndDelete();
  LocalDefaultAndExplicitSelections();
  PayloadValidation();
  AbruptProcessExitBeforeCommit();
  std::puts("All Chromium HistoryBackend adapter tests passed.");
  return 0;
}
