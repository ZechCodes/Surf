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
bool Intents(bool ok,
             const std::vector<history::Intent>& in,
             std::vector<Intent>* out) {
  out->clear();
  for (const auto& i : in)
    out->push_back(FromStore(i));
  return ok;
}

}  // namespace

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
bool StoreHistory::Refence(const Authority& a) {
  // The helper fences every credential/consent change. An intent that was
  // never sealed carries no signature or op journal entry yet, so it can move
  // to the current fence when the binding and history generation are
  // unchanged. Sealed bytes and other bindings are never relabelled.
  if (!a.enabled)
    return true;
  return run_([&] {
    return db_.Execute(
        "UPDATE surf_history_outbox SET fence=? WHERE state='pending' AND "
        "wire IS NULL AND fence!=? AND account=? AND stream=? AND device=? AND "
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
bool StoreHistory::Seal(const Intent& intent, const std::string& wire) {
  return run_([&] { return store_.Seal(ToStore(intent), wire); });
}
bool StoreHistory::Uploadable(std::vector<Intent>* intents) {
  std::vector<history::Intent> in;
  return Intents(store_.Uploadable(&in), in, intents);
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
