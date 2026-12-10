// Copyright 2026 Surf. SPDX-License-Identifier: BSD-3-Clause
#ifndef SURF_NATIVE_HISTORY_CHROMIUM_HISTORY_H_
#define SURF_NATIVE_HISTORY_CHROMIUM_HISTORY_H_
#include <optional>
#include "surf/native/history/chromium_database.h"
#include "surf/native/history/store.h"
namespace history {
class HistoryBackend;
class HistoryDatabase;
struct HistoryAddPageArgs;
}  // namespace history
namespace sql {
class Database;
}
namespace surf::history {
// After auth has verified the signed header/envelope, validate all known
// payload fields and preserve unknown optional fields. No untrusted payload
// bypass.
std::optional<Record> DecodeVerifiedRecord(const std::string& entity,
                                           const std::string& device,
                                           int64_t revision,
                                           const std::string& plaintext);

// Short-lived, DB-sequence-only facade; no SQL connection or key ownership.
class ChromiumHistory final : public Projection {
 public:
  ChromiumHistory(::history::HistoryBackend& backend,
                  ::history::HistoryDatabase& db);
  Store& store() { return store_; }
  // Required for external/auth/sync mutations: commit before publishing cache
  // notifications or returning a durable acknowledgement. A false callback
  // rolls back ALL its store operations and discards queued notifications.
  bool Run(const std::function<bool(Store&)>& change);
  bool Capture(int64_t visit, const ::history::HistoryAddPageArgs& args);
  bool AlreadyCaptured(const ::history::HistoryAddPageArgs& args);
  bool UpdateTitle(int64_t visit, const std::u16string& title);
  int64_t Insert(const Record& record) override;
  bool Remove(const std::vector<int64_t>& visits) override;
  bool SetTitle(int64_t visit, const std::string& title) override;

 private:
  std::reference_wrapper<::history::HistoryBackend> backend_;
  std::reference_wrapper<::history::HistoryDatabase> history_db_;
  ChromiumDatabase database_;
  Store store_;
};
// Called inside HistoryDatabase's migration transaction and after visits is
// recreated by explicit clear. An unknown Surf version fails initialization.
bool InitializeDatabase(sql::Database& db);
bool BeforeLocalClear(sql::Database& db);
}  // namespace surf::history
#endif
