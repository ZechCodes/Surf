// StoreHistory over the real #7 Store on SQLite (review #39 regressions):
// ambiguous seals keep their fence, confirmations outlive the ack, suspension
// keeps the binding and bytes, and held rows cannot starve later uploads.
#include <cstdio>
#include <iostream>
#include <stdexcept>

#include "native/history/store.h"
#include "native/sync/store_history.h"
#include "tests/sync/sqlite_fixture.h"

using namespace surf::sync;
using surf::sync::testing::Scalar;
using surf::sync::testing::Sqlite;
using surf::sync::testing::Transaction;
using surf::sync::testing::Visits;

#define REQUIRE(x)                                                    \
  do {                                                                \
    if (!(x))                                                         \
      throw std::runtime_error(std::string(__func__) + ":" +          \
                               std::to_string(__LINE__) + ": " #x);   \
  } while (0)

namespace {

struct Device {
  Sqlite db{":memory:"};
  Visits visits{db};
  surf::history::Store store{db, visits};
  StoreHistory history{store, db, [this](const std::function<bool()>& body) {
                         return Transaction(db, body);
                       }};
  int captured = 0;
  Device() { REQUIRE(store.Initialize()); }

  Authority At(const std::string& fence, bool enabled = true) {
    return {"acct", "strm", "dev-a", fence, 1, enabled};
  }
  int64_t Capture() {
    char uuid[37];
    std::snprintf(uuid, sizeof uuid, "00000000-0000-4000-8000-%012d",
                  ++captured);
    surf::history::Record r;
    r.entity = std::string("1:") + uuid;
    r.navigation = uuid;
    r.url = "https://example.com/" + std::to_string(captured);
    r.title = "t";
    r.time = "2026-12-01T12:00:00.000Z";
    r.transition = "link";
    r.redirects = Canonical(Json::Arr({r.url}));
    r.payload = Canonical(Json::Obj({{"visit_id", r.entity}, {"url", r.url}}));
    int64_t id = 0;
    REQUIRE(Transaction(db, [&] {
      id = visits.Insert(r);
      return id > 0 && store.Capture(id, std::string("capture:") + uuid, r);
    }));
    return id;
  }
  std::string Count(const std::string& where) {
    return Scalar(db, "SELECT COUNT(*) FROM surf_history_outbox WHERE " + where);
  }
  // Seal every pending intent at the current fence with fixed bytes.
  void SealAll() {
    std::vector<Intent> pending;
    REQUIRE(history.Pending(&pending));
    for (const auto& i : pending) {
      REQUIRE(history.BeginSeal(i));
      REQUIRE(history.Seal(i, "wire:" + i.op));
    }
  }
};

void TestAmbiguousSealKeepsFence() {
  Device d;
  REQUIRE(d.history.SetAuthority(d.At("5")));
  d.Capture();
  d.Capture();
  std::vector<Intent> pending;
  REQUIRE(d.history.Pending(&pending) && pending.size() == 2);
  // Helper asked to seal the first; the reply is lost (no bytes recorded).
  REQUIRE(d.history.BeginSeal(pending[0]));
  // Re-login bumps the helper fence 5 -> 6.
  REQUIRE(d.history.SetAuthority(d.At("6")));
  REQUIRE(d.history.Refence(d.At("6")));
  std::vector<Intent> after;
  REQUIRE(d.history.Pending(&after) && after.size() == 1);
  REQUIRE(after[0].op == pending[1].op && after[0].fence == "6");
  REQUIRE(Scalar(d.db, "SELECT fence FROM surf_history_outbox WHERE op=?",
                 {pending[0].op}) == "5");
  Backlog b;
  REQUIRE(d.history.Outstanding(&b) && b.suspended == 1 && b.queued == 0);
}

void TestConfirmationOutlivesAck() {
  Device d;
  REQUIRE(d.history.SetAuthority(d.At("5")));
  d.Capture();
  d.SealAll();
  std::vector<Sealed> sealed;
  REQUIRE(d.history.Unconfirmed(&sealed) && sealed.size() == 1);
  const Sealed s = sealed[0];
  REQUIRE(d.history.Acknowledge({{s.op, "accepted", 1}}));
  REQUIRE(d.Count("1") == "0");  // outbox row and its bytes are gone ...
  REQUIRE(d.history.Unconfirmed(&sealed) && sealed.size() == 1 &&
          sealed[0].op == s.op && sealed[0].wire == "wire:" + s.op);  // ... kept
  REQUIRE(d.history.Confirmed(s.op));
  REQUIRE(d.history.Unconfirmed(&sealed) && sealed.empty());
}

void TestSuspendKeepsBindingAndBytes() {
  Device d;
  REQUIRE(d.history.SetAuthority(d.At("5")));
  d.Capture();
  d.SealAll();
  d.Capture();  // still unsealed
  REQUIRE(d.history.Suspend());
  REQUIRE(Scalar(d.db, "SELECT value FROM surf_history_meta WHERE "
                       "key='enabled'") == "0");
  for (const auto& [key, value] : std::vector<std::pair<std::string,
                                                        std::string>>{
           {"account", "acct"}, {"stream", "strm"}, {"device", "dev-a"},
           {"fence", "5"}})
    REQUIRE(Scalar(d.db, "SELECT value FROM surf_history_meta WHERE key=?",
                   {key}) == value);
  d.Capture();  // while suspended: local only, never queued
  REQUIRE(d.Count("1") == "2");
  REQUIRE(d.Count("state='ready' AND wire IS NOT NULL") == "1");
  std::vector<Intent> rows;
  REQUIRE(d.history.Uploadable(0, &rows) && rows.empty());
  REQUIRE(d.history.Pending(&rows) && rows.empty());
  // A fresh ready status for the same binding resumes with everything kept.
  REQUIRE(d.history.SetAuthority(d.At("5")));
  REQUIRE(d.history.Uploadable(0, &rows) && rows.size() == 1);
  REQUIRE(d.history.Pending(&rows) && rows.size() == 1);
}

void TestHeldRowsDoNotStarve() {
  Device d;
  REQUIRE(d.history.SetAuthority(d.At("5")));
  for (int k = 0; k < 101; ++k)
    d.Capture();
  for (int k = 0; k < 2; ++k)  // Pending pages 100 at a time.
    d.SealAll();
  std::vector<Intent> page;
  REQUIRE(d.history.Uploadable(0, &page) && page.size() == 100);
  const std::string last = page.back().op;
  std::vector<Intent> next;
  REQUIRE(d.history.Uploadable(page.back().order, &next) && next.size() == 1);
  REQUIRE(next[0].op != last && next[0].order > page.back().order);
  REQUIRE(next[0].wire == "wire:" + next[0].op);
  Backlog b;
  REQUIRE(d.history.Outstanding(&b) && b.queued == 101 && b.suspended == 0);
}

// Review #39 r2: a title changed before the create receipt is queued as a
// replace by the acknowledgment; the backlog must count it (not `synced`),
// and unconfirmed helper work is counted too.
void TestAckQueuedReplaceIsOutstanding() {
  Device d;
  REQUIRE(d.history.SetAuthority(d.At("5")));
  const int64_t visit = d.Capture();
  d.SealAll();
  std::vector<Intent> ready;
  REQUIRE(d.history.Uploadable(0, &ready) && ready.size() == 1);
  const std::string create = ready[0].op;
  REQUIRE(Transaction(d.db, [&] {
    return d.store.UpdateTitle(
        visit, "renamed",
        Canonical(Json::Obj({{"visit_id", ready[0].entity},
                             {"title", "renamed"}})));
  }));
  REQUIRE(d.Count("state='pending'") == "0");  // coalesced behind the create
  REQUIRE(d.history.Acknowledge({{create, "accepted", 1}}));
  std::vector<Intent> pending;
  REQUIRE(d.history.Pending(&pending) && pending.size() == 1);
  REQUIRE(pending[0].kind == "replace" && pending[0].base_seq == "1");
  Backlog b;
  REQUIRE(d.history.Outstanding(&b));
  REQUIRE(b.pending == 1 && b.queued == 0 && b.suspended == 0 &&
          b.unconfirmed == 1);  // the create's confirmation is still owed
  REQUIRE(d.history.Confirmed(create));
  d.SealAll();
  REQUIRE(d.history.Outstanding(&b));
  REQUIRE(b.pending == 0 && b.queued == 1 && b.unconfirmed == 1);
  // The outbox order is a rowid: the replace may reuse the acknowledged
  // create's slot, so a push cursor cannot carry across acknowledgments.
  std::vector<Intent> replace;
  REQUIRE(d.history.Uploadable(0, &replace) && replace.size() == 1);
  REQUIRE(replace[0].kind == "replace" && replace[0].order <= ready[0].order);
}

}  // namespace

int main() {
  int passed = 0;
  for (auto [name, test] :
       std::vector<std::pair<const char*, void (*)()>>{
           {"ambiguous_seal_keeps_fence", TestAmbiguousSealKeepsFence},
           {"confirmation_outlives_ack", TestConfirmationOutlivesAck},
           {"suspend_keeps_binding_and_bytes", TestSuspendKeepsBindingAndBytes},
           {"held_rows_do_not_starve", TestHeldRowsDoNotStarve},
           {"ack_queued_replace_is_outstanding",
            TestAckQueuedReplaceIsOutstanding}}) {
    try {
      test();
      ++passed;
    } catch (const std::exception& e) {
      std::cerr << "FAIL " << name << ": " << e.what() << "\n";
      return 1;
    }
  }
  std::cout << "store-history-tests: " << passed << " passed\n";
  return 0;
}
