// Copyright 2026 Surf. SPDX-License-Identifier: BSD-3-Clause
#ifndef SURF_NATIVE_HISTORY_STORE_H_
#define SURF_NATIVE_HISTORY_STORE_H_

#include <cstdint>
#include <functional>
#include <string>
#include <vector>

namespace surf::history {
using Row = std::vector<std::string>;
using Rows = std::vector<Row>;
// Both implementations execute on the SAME connection as Chromium history.
// Parameters are text except wire bytes (SQL CAST to BLOB); embedded NULs
// survive.
class Database {
 public:
  virtual ~Database() = default;
  virtual bool Execute(const std::string& sql, const Row& args = {}) = 0;
  virtual bool Query(const std::string& sql, const Row& args, Rows* rows) = 0;
};
struct Record {
  std::string entity, navigation, url, title, time, transition, redirects;
  std::string payload;  // Validated history.visit@1 JSON, not wire data.
  std::string device;
  int64_t revision = 0;
};
// The production adapter calls HistoryBackend::AddSyncedVisit/RemoveVisits;
// queries remain upstream HistoryService queries, not a second history index.
class Projection {
 public:
  virtual ~Projection() = default;
  virtual int64_t Insert(const Record& record) = 0;
  virtual bool Remove(const std::vector<int64_t>& visits) = 0;
  virtual bool SetTitle(int64_t visit, const std::string& title) = 0;
};
struct Authority {
  std::string account, stream, device, fence;
  int64_t generation = 1;
  bool enabled = false;  // Explicit consent AND authenticated keys ready.
};
struct Intent {
  std::string op, kind, entity, generation, payload, base_seq;
  std::string account, stream, device, fence, wire;
};
class Store {
 public:
  Store(Database& db, Projection& projection);
  // Idempotent migration. Existing upstream rows remain local-only; no
  // backfill.
  bool Initialize();
  bool SetAuthority(const Authority& authority);
  // Called in the same outer transaction as the committed upstream visit.
  bool Capture(int64_t visit,
               const std::string& durable_navigation,
               Record record);
  bool UpdateTitle(int64_t visit,
                   const std::string& title,
                   const std::string& payload);
  // Pending intents are sealed asynchronously. An immutable sealed operation is
  // never rewritten. A late completion must match BOTH binding/fence and
  // intent.
  bool Pending(std::vector<Intent>* intents);
  bool Seal(const Intent& intent, const std::string& exact_wire);
  bool Uploadable(std::vector<Intent>* intents);
  bool Acknowledge(const std::string& op,
                   const std::string& status,
                   int64_t revision);
  // Only verified/decrypted input may call these, on the history DB sequence.
  // The fence rejects delayed pages after sign-out, binding or authority
  // change.
  bool ApplyRemote(const Authority& authority, const Record& record);
  bool LearnDelete(const Authority& authority, const std::string& entity);
  bool LearnClear(const Authority& authority, int64_t new_generation);
  bool QueueClear(const Authority& authority);
  // Use inside ChromiumHistory::Run with the associated applied batch. Cursor
  // CAS prevents a delayed/replayed page from advancing over uncommitted work.
  bool AdvanceCursor(const Authority& authority,
                     int64_t expected,
                     int64_t next);
  bool Cursor(int64_t* cursor);
  bool RecoverLocalOnly(const std::string& entity);
  // Before Chromium drops/recreates visits for explicit local 'all history'.
  bool BeforeLocalClear();
  bool Reconcile();
  bool GetRecord(int64_t visit, Record* record);
  bool HasNavigation(const std::string& navigation, bool* found);
  bool Healthy() const { return healthy_; }

 private:
  bool Atomic(const std::function<bool()>& body);
  bool Exec(const std::string& sql, const Row& args = {});
  bool Query(const std::string& sql, const Row& args, Rows* rows);
  bool Meta(const std::string& key, std::string* value);
  bool Put(const std::string& key, const std::string& value);
  bool Allowed(const Authority& authority);
  bool Queue(const std::string& kind,
             const std::string& entity,
             const std::string& payload,
             const std::string& base_seq);
  bool Barrier(const std::string& entity);
  bool ReadIntents(const std::string& predicate, std::vector<Intent>* intents);
  std::reference_wrapper<Database> db_;
  std::reference_wrapper<Projection> projection_;
  bool healthy_ = true;
};
}  // namespace surf::history
#endif
