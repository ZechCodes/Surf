// Copyright 2026 Surf. SPDX-License-Identifier: BSD-3-Clause
#include "native/sync/store_history.h"

#include <charconv>

namespace surf::sync {
namespace {

history::Authority ToStore(const Authority& a) {
  return {a.account, a.stream, a.device, a.fence, a.generation, a.enabled};
}
history::Intent ToStore(const Intent& i) {
  return {i.op,      i.kind,   i.entity, i.generation, i.payload, i.base_seq,
          i.account, i.stream, i.device, i.fence,      i.wire};
}
Intent FromStore(const history::Intent& i) {
  return {i.op,      i.kind,   i.entity, i.generation, i.payload, i.base_seq,
          i.account, i.stream, i.device, i.fence,      i.wire};
}
history::Record ToStore(const Record& r) {
  return {r.entity,     r.navigation, r.url,     r.title,  r.time,
          r.transition, r.redirects,  r.payload, r.device, r.revision};
}
int64_t Number(const std::string& s) {
  int64_t v = -1;
  auto [end, err] = std::from_chars(s.data(), s.data() + s.size(), v);
  return err == std::errc() && end == s.data() + s.size() ? v : -1;
}

// Rows of the current binding and history generation (Store meta).
constexpr char kBinding[] =
    "account=(SELECT value FROM surf_history_meta WHERE key='account') AND "
    "stream=(SELECT value FROM surf_history_meta WHERE key='stream') AND "
    "device=(SELECT value FROM surf_history_meta WHERE key='device') AND "
    "generation=CAST((SELECT value FROM surf_history_meta WHERE "
    "key='generation') AS INTEGER)";

bool Intents(bool ok,
             const std::vector<history::Intent>& in,
             std::vector<Intent>* out) {
  out->clear();
  for (const auto& i : in)
    out->push_back(FromStore(i));
  return ok;
}

}  // namespace

bool StoreHistory::Journal() {
  // Sync-owned seal journal beside the #7 tables, same database:
  //   wire NULL     - the helper was (or may have been) asked to seal `op` at
  //                   `fence`; the outbox row keeps that identity.
  //   wire NOT NULL - committed exact bytes awaiting `seal_committed`.
  if (!journal_)
    journal_ = db_.Execute(
        "CREATE TABLE IF NOT EXISTS surf_sync_seal(op TEXT PRIMARY KEY,fence "
        "TEXT NOT NULL,wire BLOB)");
  return journal_;
}
bool StoreHistory::Generation(int64_t* generation) {
  history::Rows rows;
  if (!db_.Query("SELECT value FROM surf_history_meta WHERE key='generation'",
                 {}, &rows) ||
      rows.size() != 1)
    return false;
  const std::string& s = rows[0][0];
  int64_t v = 0;
  auto [end, err] = std::from_chars(s.data(), s.data() + s.size(), v);
  if (err != std::errc() || end != s.data() + s.size() || v < 1)
    return false;
  *generation = v;
  return true;
}
bool StoreHistory::Cursor(int64_t* cursor) {
  return store_.Cursor(cursor);
}
bool StoreHistory::SetAuthority(const Authority& authority) {
  return store_.SetAuthority(ToStore(authority));
}
bool StoreHistory::Suspend() {
  // Capture falls back to local-only (#7 eligibility) until a fresh ready
  // status re-enables the same binding through SetAuthority.
  return run_([&] {
    return db_.Execute(
        "UPDATE surf_history_meta SET value='0' WHERE key='enabled'");
  });
}
bool StoreHistory::Refence(const Authority& a) {
  // The helper fences every credential/consent change. An intent the helper
  // was never asked to seal carries no signature or helper journal entry, so
  // it can move to the current fence when the binding and history generation
  // are unchanged. An attempted seal (surf_sync_seal row) may already be
  // journaled under its original fence even though no bytes were recorded
  // here: it keeps that fence and stays suspended for #9 recovery. Sealed
  // bytes and other bindings are never relabelled.
  if (!a.enabled)
    return true;
  if (!Journal())
    return false;
  return run_([&] {
    return db_.Execute(
        "UPDATE surf_history_outbox SET fence=? WHERE state='pending' AND "
        "wire IS NULL AND op NOT IN (SELECT op FROM surf_sync_seal) AND "
        "fence!=? AND account=? AND stream=? AND device=? AND "
        "generation=CAST(? AS INTEGER) AND generation=CAST((SELECT value FROM "
        "surf_history_meta WHERE key='generation') AS INTEGER) AND "
        "(SELECT value FROM surf_history_meta WHERE key='fence')=?",
        {a.fence, a.fence, a.account, a.stream, a.device,
         std::to_string(a.generation), a.fence});
  });
}
bool StoreHistory::Pending(std::vector<Intent>* intents) {
  std::vector<history::Intent> in;
  return Intents(store_.Pending(&in), in, intents);
}
bool StoreHistory::BeginSeal(const Intent& intent) {
  if (!Journal())
    return false;
  return run_([&] {
    return db_.Execute(
        "INSERT OR IGNORE INTO surf_sync_seal(op,fence) VALUES(?,?)",
        {intent.op, intent.fence});
  });
}
bool StoreHistory::Seal(const Intent& intent, const std::string& wire) {
  if (!Journal())
    return false;
  return run_([&] {
    return store_.Seal(ToStore(intent), wire) &&
           db_.Execute(
               "INSERT OR REPLACE INTO surf_sync_seal(op,fence,wire) "
               "VALUES(?,?,CAST(? AS BLOB))",
               {intent.op, intent.fence, wire});
  });
}
bool StoreHistory::Unconfirmed(std::vector<Sealed>* sealed) {
  sealed->clear();
  history::Rows rows;
  if (!Journal() ||
      !db_.Query("SELECT op,wire FROM surf_sync_seal WHERE wire IS NOT NULL "
                 "ORDER BY rowid LIMIT 100",
                 {}, &rows))
    return false;
  for (const auto& r : rows)
    sealed->push_back({r[0], r[1]});
  return true;
}
bool StoreHistory::Confirmed(const std::string& op) {
  if (!Journal())
    return false;
  return run_([&] {
    return db_.Execute(
        "DELETE FROM surf_sync_seal WHERE op=? AND wire IS NOT NULL", {op});
  });
}
bool StoreHistory::Uploadable(int64_t after, std::vector<Intent>* intents) {
  // Same predicate as #7 Store::Uploadable, paged by outbox rowid so held
  // rows earlier in the outbox cannot hide later ones.
  intents->clear();
  history::Rows rows;
  if (!db_.Query(
          "SELECT op,kind,entity,CAST(generation AS TEXT),payload,"
          "CAST(base_seq AS TEXT),account,stream,device,fence,"
          "COALESCE(wire,''),CAST(rowid AS TEXT) FROM surf_history_outbox "
          "WHERE state='ready' AND " +
              std::string(kBinding) +
              " AND (SELECT value FROM surf_history_meta WHERE "
              "key='enabled')='1' AND ((SELECT value FROM surf_history_meta "
              "WHERE key='clear_pending')='0' OR kind='clear') AND "
              "rowid>CAST(? AS INTEGER) ORDER BY rowid LIMIT 100",
          {std::to_string(after)}, &rows))
    return false;
  for (const auto& r : rows) {
    const int64_t order = Number(r[11]);
    if (order <= after)
      return false;
    intents->push_back({r[0], r[1], r[2], r[3], r[4], r[5], r[6], r[7], r[8],
                        r[9], r[10], order});
  }
  return true;
}
bool StoreHistory::Outstanding(Backlog* backlog) {
  history::Rows rows;
  if (!Journal() ||
      !db_.Query(
          "SELECT (SELECT COUNT(*) FROM surf_history_outbox WHERE "
          "state='ready' AND " +
              std::string(kBinding) +
              "),(SELECT COUNT(*) FROM surf_history_outbox o JOIN "
              "surf_sync_seal s USING(op) WHERE o.state='pending' AND "
              "o.wire IS NULL AND s.wire IS NULL AND o.fence!=(SELECT value "
              "FROM surf_history_meta WHERE key='fence') AND " +
              kBinding +
              // Same predicate as #7 Store::Pending: what the next seal pass
              // would pick up (e.g. a replace queued by an acknowledgment).
              "),(SELECT COUNT(*) FROM surf_history_outbox WHERE "
              "state='pending' AND (SELECT value FROM surf_history_meta "
              "WHERE key='enabled')='1' AND fence=(SELECT value FROM "
              "surf_history_meta WHERE key='fence')),(SELECT COUNT(*) FROM "
              "surf_sync_seal WHERE wire IS NOT NULL)",
          {}, &rows) ||
      rows.size() != 1 || rows[0].size() != 4)
    return false;
  backlog->queued = static_cast<int>(Number(rows[0][0]));
  backlog->suspended = static_cast<int>(Number(rows[0][1]));
  backlog->pending = static_cast<int>(Number(rows[0][2]));
  backlog->unconfirmed = static_cast<int>(Number(rows[0][3]));
  return backlog->queued >= 0 && backlog->suspended >= 0 &&
         backlog->pending >= 0 && backlog->unconfirmed >= 0;
}
bool StoreHistory::Acknowledge(const std::vector<Receipt>& receipts) {
  return run_([&] {
    for (const auto& r : receipts)
      if (!store_.Acknowledge(r.op, r.status, r.seq))
        return false;
    return true;
  });
}
bool StoreHistory::ApplyPage(const Authority& authority,
                             const std::vector<Change>& changes,
                             int64_t expected,
                             int64_t next) {
  return run_([&] {
    history::Authority a = ToStore(authority);
    for (const auto& c : changes) {
      switch (c.kind) {
        case Change::Kind::kVisit:
          if (!store_.ApplyRemote(a, ToStore(c.record)))
            return false;
          break;
        case Change::Kind::kDelete:
          if (!store_.LearnDelete(a, c.entity))
            return false;
          break;
        case Change::Kind::kClear:
          if (!store_.LearnClear(a, c.generation))
            return false;
          a.generation = c.generation;
          break;
      }
    }
    return store_.AdvanceCursor(a, expected, next);
  });
}

}  // namespace surf::sync
