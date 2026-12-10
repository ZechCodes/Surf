// Unit tests for the portable sync client with in-memory fakes for all ports.
#include <deque>
#include <iostream>
#include <map>
#include <set>
#include <stdexcept>

#include "native/sync/client.h"
#include "native/sync/helper_ports.h"

using namespace surf::sync;

#define REQUIRE(x)                                                    \
  do {                                                                \
    if (!(x))                                                         \
      throw std::runtime_error(std::string(__func__) + ":" +          \
                               std::to_string(__LINE__) + ": " #x);   \
  } while (0)

namespace {

const std::string kEntity = "1:11111111-1111-4111-8111-111111111111";
const std::string kNav = "22222222-2222-4222-9222-222222222222";

std::string Payload(const std::string& entity, const std::string& title) {
  return Canonical(Json::Obj({{"visit_id", entity},
                              {"navigation_id", kNav},
                              {"url", "https://example.com/a"},
                              {"title", title},
                              {"visited_at", "2026-11-30T12:00:00.000Z"},
                              {"transition", "link"},
                              {"redirect_chain",
                               Json::Arr({"https://example.com/a"})}}));
}

struct FakeHistory : History {
  int64_t generation = 1, cursor = 0;
  Authority authority;
  std::vector<Intent> pending, ready;
  std::vector<Receipt> acked;
  std::vector<Change> applied;
  std::set<std::string> begun;                // BeginSeal records
  std::map<std::string, std::string> unconfirmed;  // op -> exact bytes
  bool fail_apply = false, fail_refence = false, suspended = false;
  // #7 Acknowledge of a create whose title changed queues a replace.
  std::map<std::string, Intent> on_ack;
  bool Generation(int64_t* g) override { return *g = generation, true; }
  bool Cursor(int64_t* c) override { return *c = cursor, true; }
  bool SetAuthority(const Authority& a) override {
    authority = a;
    return true;
  }
  bool Suspend() override {
    suspended = true;
    authority.enabled = false;
    return true;
  }
  bool Refence(const Authority& a) override {
    if (fail_refence)
      return false;
    for (auto& i : pending)
      if (!begun.count(i.op))
        i.fence = a.fence;
    return true;
  }
  bool BeginSeal(const Intent& i) override {
    begun.insert(i.op);
    return true;
  }
  bool Unconfirmed(std::vector<Sealed>* out) override {
    out->clear();
    for (const auto& [op, wire] : unconfirmed)
      out->push_back({op, wire});
    return true;
  }
  bool Confirmed(const std::string& op) override {
    unconfirmed.erase(op);
    return true;
  }
  bool Outstanding(Backlog* b) override {
    b->queued = int(ready.size());
    b->suspended = b->pending = 0;
    for (const auto& i : pending) {
      b->suspended += begun.count(i.op) && i.fence != authority.fence;
      b->pending += i.fence == authority.fence;
    }
    b->unconfirmed = int(unconfirmed.size());
    return true;
  }
  bool Pending(std::vector<Intent>* out) override {
    out->clear();
    for (const auto& i : pending)
      if (i.fence == authority.fence)
        out->push_back(i);
    return true;
  }
  bool Seal(const Intent& i, const std::string& wire) override {
    for (auto it = pending.begin(); it != pending.end(); ++it)
      if (it->op == i.op) {
        if (!begun.count(i.op) || it->fence != i.fence)
          return false;
        Intent sealed = *it;
        sealed.wire = wire;
        // Like a SQLite rowid: max + 1, so an acknowledged (deleted) row's
        // order can be reused by a later replace.
        sealed.order = 1;
        for (const auto& r : ready)
          sealed.order = std::max(sealed.order, r.order + 1);
        ready.push_back(sealed);
        unconfirmed[i.op] = wire;
        pending.erase(it);
        return true;
      }
    return false;
  }
  bool Uploadable(int64_t after, std::vector<Intent>* out) override {
    out->clear();  // Like the Store: first 100 in order.
    for (const auto& i : ready)
      if (i.order > after && out->size() < 100)
        out->push_back(i);
    return true;
  }
  bool Acknowledge(const std::vector<Receipt>& rs) override {
    for (const auto& r : rs) {
      acked.push_back(r);
      std::erase_if(ready, [&](const Intent& i) { return i.op == r.op; });
      if (auto it = on_ack.find(r.op); it != on_ack.end())
        pending.push_back(it->second);
    }
    return true;
  }
  bool ApplyPage(const Authority&,
                 const std::vector<Change>& changes,
                 int64_t expected,
                 int64_t next) override {
    if (fail_apply || expected != cursor)
      return false;
    for (const auto& c : changes) {
      applied.push_back(c);
      if (c.kind == Change::Kind::kClear)
        generation = c.generation;
    }
    cursor = next;
    return true;
  }
  std::optional<Record> Decode(const std::string& e,
                               const std::string& d,
                               int64_t r,
                               const std::string& p) override {
    return DecodeVisit(e, d, r, p);
  }
};

struct FakeAccount : Account {
  bool ready = true;
  int64_t fence = 3;
  std::map<std::string, Json> sealed;  // wire -> payload
  std::string fail_seal, fail_status;
  bool enrolled = true, fail_commit = false;
  const FakeHistory* history = nullptr;  // To observe durable order.
  int committed = 0;
  std::vector<std::pair<std::string, std::string>> confirmations;
  AccountStatus Status() override {
    if (!fail_status.empty())
      throw Error(fail_status);
    if (!enrolled)
      return {};
    return {true, ready, ready ? "ready" : "connecting", "acct", "strm",
            "dev-a", fence};
  }
  std::string Seal(int64_t f, const Json& header, const Json& payload) override {
    // The attempt must already be durable when the helper sees it.
    if (history)
      REQUIRE(history->begun.count(header.at("op_id").str()));
    if (!fail_seal.empty())
      throw Error(fail_seal);
    REQUIRE(f == fence);
    Json op = header;
    op["envelope"] = "sealed";
    op["signature"] = "sig";
    const std::string wire = Canonical(op);
    sealed[wire] = payload;
    return wire;
  }
  std::set<std::string> journal_gone;  // Helper already erased the entry.
  void SealCommitted(const std::string& op, const std::string& bytes) override {
    if (fail_commit)
      throw Error("helper_unavailable");
    if (journal_gone.count(op))
      throw Error("seal_commit_mismatch");
    ++committed;
    confirmations.emplace_back(op, bytes);
  }
  Json Open(const std::string& bytes) override {
    auto it = sealed.find(bytes);
    if (it == sealed.end())
      throw Error("integrity_error");
    return it->second;
  }
};

struct FakeTransport : Transport {
  std::deque<Response> replies;
  std::vector<std::pair<std::string, std::string>> requests;
  Response Post(const std::string& path, const std::string& body) override {
    requests.emplace_back(path, body);
    REQUIRE(!replies.empty());
    Response r = replies.front();
    replies.pop_front();
    return r;
  }
};

Json Handshake(int64_t min_cursor = 0) {
  return Json::Obj(
      {{"account_id", "acct"},
       {"stream_id", "strm"},
       {"retention_mode", "until_delete"},
       {"offline_read", true},
       {"expires_at", nullptr},
       {"min_cursor", std::to_string(min_cursor)},
       {"capabilities",
        Json::Arr({"history.visit@1", "delete@1", "clear@1", "checkpoint@1",
                   "envelope.aes256gcm@1", "history.until-delete@1",
                   "history.offline-read@1"})}});
}
Response Ok(Json body) {
  return {200, std::move(body), -1};
}
Json Page(Json::Array events, int64_t seq, bool more = false) {
  Json p = Json::Obj({{"events", events},
                      {"cursor", Json::Obj({{"stream_id", "strm"},
                                            {"seq", std::to_string(seq)}})},
                      {"has_more", more}});
  if (more)
    p["page_token"] = "next";
  return p;
}
Intent CreateIntent(const std::string& op, const std::string& fence) {
  return {op,    "create", kEntity, "1",   Payload(kEntity, "A"), "0",
          "acct", "strm",  "dev-a", fence, ""};
}

void TestJson() {
  const Json v = Parse(R"({"b":[1,true,null],"a":"\u00e9\n"})");
  REQUIRE(Canonical(v) == "{\"a\":\"\xc3\xa9\\n\",\"b\":[1,true,null]}");
  bool threw = false;
  try {
    Parse(R"({"a":1,"a":2})");
  } catch (const Error&) {
    threw = true;
  }
  REQUIRE(threw);
  threw = false;
  try {
    Parse("\"\\ud800\"");
  } catch (const Error&) {
    threw = true;
  }
  REQUIRE(threw);
  threw = false;
  try {
    Canonical(Parse("1.5"));
  } catch (const Error&) {
    threw = true;
  }
  REQUIRE(threw);
}

void TestBackoff() {
  REQUIRE(BackoffMs(0, 0.5, -1) == 500);
  REQUIRE(BackoffMs(3, 0.999, -1) < 8000);
  REQUIRE(BackoffMs(30, 0.999, -1) <= 300000);
  REQUIRE(BackoffMs(30, 0.999, -1) > 290000);
  REQUIRE(BackoffMs(0, 0.0, 2000) == 2000);
}

void TestDecode() {
  REQUIRE(DecodeVisit(kEntity, "d", 1, Payload(kEntity, "t")));
  REQUIRE(!DecodeVisit(kEntity, "d", 0, Payload(kEntity, "t")));
  REQUIRE(!DecodeVisit("1:" + kNav.substr(0, 35) + "x", "d", 1,
                       Payload(kEntity, "t")));
  Json bad = Parse(Payload(kEntity, "t"));
  bad["url"] = "ftp://example.com/a";
  REQUIRE(!DecodeVisit(kEntity, "d", 1, Canonical(bad)));
  bad = Parse(Payload(kEntity, "t"));
  bad["redirect_chain"] = Json::Arr({"https://other.example/"});
  REQUIRE(!DecodeVisit(kEntity, "d", 1, Canonical(bad)));
}

Intent ReplaceIntent(const std::string& op, const std::string& base) {
  return {op,    "replace", kEntity, "1",   Payload(kEntity, "Renamed"), base,
          "acct", "strm",   "dev-a", "3",   ""};
}

void TestFullRound() {
  FakeHistory h;
  FakeAccount a;
  FakeTransport t;
  h.pending.push_back(CreateIntent("op-1", "2"));  // stale fence: refenced
  // A remote visit sealed by "another device" (same fake key domain).
  const std::string remote = "1:33333333-3333-4333-a333-333333333333";
  Json op = Json::Obj({{"protocol", 1},   {"account_id", "acct"},
                       {"stream_id", "strm"}, {"device_id", "dev-b"},
                       {"op_id", "op-r"}, {"collection", "history.visit"},
                       {"generation", "1"}, {"kind", "create"},
                       {"entity_id", remote}, {"schema", 1},
                       {"base_seq", "0"}, {"envelope", "x"},
                       {"signature", "y"}});
  a.sealed[Canonical(op)] = Parse(Payload(remote, "B"));
  Json del = op;
  del["kind"] = "delete";
  del["schema"] = nullptr;
  del["base_seq"] = nullptr;
  del["op_id"] = "op-d";
  a.sealed[Canonical(del)] = nullptr;
  t.replies = {
      Ok(Handshake()),
      Ok(Json::Obj({{"results", Json::Arr({Json::Obj({{"op_id", "op-1"},
                                                      {"status", "accepted"},
                                                      {"seq", "1"}})})}})),
      Ok(Page({Json::Obj({{"seq", "1"}, {"kind", "redacted"}}),
               Json::Obj({{"seq", "2"},
                          {"operation", op},
                          {"expires_at", nullptr}})},
              2, true)),
      Ok(Page({Json::Obj({{"seq", "3"}, {"operation", del}})}, 3)),
      Ok(Json::Obj({})),
  };
  const Report r = Client(h, a, t).Sync();
  REQUIRE(r.state == "synced");
  REQUIRE(r.sealed == 1 && r.acknowledged == 1 && a.committed == 1);
  REQUIRE(h.acked.size() == 1 && h.acked[0].seq == 1);
  REQUIRE(h.applied.size() == 2);
  REQUIRE(h.applied[0].kind == Change::Kind::kVisit &&
          h.applied[0].record.entity == remote &&
          h.applied[0].record.revision == 2);
  REQUIRE(h.applied[1].kind == Change::Kind::kDelete);
  REQUIRE(h.cursor == 3);
  REQUIRE(t.requests[1].first == "/v1/push");
  // Exact stored bytes travel; nothing re-serialized.
  std::string wire;
  for (const auto& [bytes, payload] : a.sealed)
    if (bytes.find("\"op-1\"") != std::string::npos)
      wire = bytes;
  REQUIRE(!wire.empty());
  REQUIRE(t.requests[1].second ==
          "{\"operations\":[" + wire + "],\"protocol\":1}");
  REQUIRE(t.requests[3].second == "{\"limit\":100,\"page_token\":\"next\"}");
  REQUIRE(t.requests[4].first == "/v1/ack" &&
          t.requests[4].second.find("\"seq\":\"3\"") != std::string::npos);
}

void TestOfflineSealsButStops() {
  FakeHistory h;
  FakeAccount a;
  FakeTransport t;
  h.pending.push_back(CreateIntent("op-1", "3"));
  t.replies = {Response{}};  // dropped handshake
  const Report r = Client(h, a, t).Sync();
  REQUIRE(r.state == "offline" && r.code == "network_unavailable");
  REQUIRE(r.sealed == 1 && h.ready.size() == 1 && h.cursor == 0);
}

void TestRejectedStaysQueued() {
  FakeHistory h;
  FakeAccount a;
  FakeTransport t;
  h.pending.push_back(CreateIntent("op-1", "3"));
  t.replies = {
      Ok(Handshake()),
      Ok(Json::Obj({{"results", Json::Arr({Json::Obj(
                                    {{"op_id", "op-1"},
                                     {"status", "rejected"},
                                     {"code", "capacity_exceeded"}})})}})),
      Ok(Page({}, 0)),
      Ok(Json::Obj({})),
  };
  const Report r = Client(h, a, t).Sync();
  REQUIRE(r.state == "held" && r.queued == 1);
  REQUIRE(r.held.size() == 1 && r.held[0] == "capacity_exceeded");
  REQUIRE(h.ready.size() == 1 && h.acked.empty());
}

void TestStatusMapping() {
  const std::vector<std::pair<int, std::string>> cases = {
      {401, "stopped"}, {410, "stopped"}, {429, "retry"}, {503, "retry"}};
  for (const auto& [status, state] : cases) {
    FakeHistory h;
    FakeAccount a;
    FakeTransport t;
    t.replies = {Response{status, Json::Obj({{"code", "x"}}), 2000}};
    const Report r = Client(h, a, t).Sync();
    REQUIRE(r.state == state);
    if (state == "retry")
      REQUIRE(r.retry_after_ms == 2000);
  }
}

void TestBelowFloorNeedsResync() {
  FakeHistory h;
  FakeAccount a;
  FakeTransport t;
  t.replies = {Ok(Handshake(5))};
  const Report r = Client(h, a, t).Sync();
  REQUIRE(r.state == "stopped" && r.code == "resync_required");
}

void TestForeignOperationRefused() {
  FakeHistory h;
  FakeAccount a;
  FakeTransport t;
  Json op = Json::Obj({{"account_id", "other"},
                       {"stream_id", "strm"},
                       {"collection", "history.visit"},
                       {"kind", "delete"},
                       {"entity_id", kEntity}});
  t.replies = {Ok(Handshake()),
               Ok(Page({Json::Obj({{"seq", "1"}, {"operation", op}})}, 1))};
  const Report r = Client(h, a, t).Sync();
  REQUIRE(r.state == "stopped" && r.code == "integrity_error");
  REQUIRE(h.cursor == 0 && h.applied.empty());
}

void TestDisabledDoesNotUpload() {
  FakeHistory h;
  FakeAccount a;
  FakeTransport t;
  a.ready = false;
  h.pending.push_back(CreateIntent("op-1", "3"));
  const Report r = Client(h, a, t).Sync();
  REQUIRE(r.state == "disabled" && t.requests.empty() && h.ready.empty());
  REQUIRE(!h.authority.enabled);
}

void TestSealRefusalKeepsIntent() {
  FakeHistory h;
  FakeAccount a;
  FakeTransport t;
  a.fail_seal = "secret_store_locked";
  h.pending.push_back(CreateIntent("op-1", "3"));
  const Report r = Client(h, a, t).Sync();
  REQUIRE(r.state == "stopped" && r.code == "secret_store_locked");
  REQUIRE(h.pending.size() == 1 && t.requests.empty());
}

Json Accepted(const std::string& op, int64_t seq) {
  return Json::Obj(
      {{"op_id", op}, {"status", "accepted"}, {"seq", std::to_string(seq)}});
}

// Review #39: the seal attempt is durable before the helper call, and an
// attempted intent keeps its fence when the helper authority moves on.
void TestAmbiguousSealKeepsFence() {
  FakeHistory h;
  FakeAccount a;
  FakeTransport t;
  a.history = &h;
  a.fail_seal = "helper_unavailable";  // reply lost after the request
  h.pending.push_back(CreateIntent("op-1", "3"));
  Report r = Client(h, a, t).Sync();
  REQUIRE(r.state == "stopped" && r.code == "helper_unavailable");
  REQUIRE(h.begun.count("op-1") && h.pending[0].fence == "3");
  // Re-login: fence 3 -> 4. op-1 stays at 3; a later intent moves.
  a.fail_seal.clear();
  a.fence = 4;
  h.pending.push_back(CreateIntent("op-2", "3"));
  t.replies = {Ok(Handshake()),
               Ok(Json::Obj({{"results", Json::Arr({Accepted("op-2", 1)})}})),
               Ok(Page({}, 0)), Ok(Json::Obj({}))};
  r = Client(h, a, t).Sync();
  REQUIRE(h.pending.size() == 1 && h.pending[0].op == "op-1" &&
          h.pending[0].fence == "3");
  REQUIRE(r.sealed == 1 && r.acknowledged == 1);
  REQUIRE(r.state == "held" && r.suspended == 1 && r.queued == 0);
}

// Review #39: a failed seal_committed survives the ack of the outbox row and
// is retried with the exact bytes on the next round.
void TestConfirmationRetriedAfterAck() {
  FakeHistory h;
  FakeAccount a;
  FakeTransport t;
  a.fail_commit = true;
  h.pending.push_back(CreateIntent("op-1", "3"));
  t.replies = {Ok(Handshake()),
               Ok(Json::Obj({{"results", Json::Arr({Accepted("op-1", 1)})}})),
               Ok(Page({}, 0)), Ok(Json::Obj({}))};
  Report r = Client(h, a, t).Sync();
  REQUIRE(r.acknowledged == 1 && h.ready.empty());
  REQUIRE(r.held.size() == 1 && r.held[0] == "seal_commit_unconfirmed");
  // Review #39 r2: owed confirmation work is not convergence.
  REQUIRE(r.state == "held" && r.unconfirmed == 1 && r.queued == 0 &&
          r.pending == 0);
  REQUIRE(h.unconfirmed.size() == 1);
  const std::string bytes = h.unconfirmed.at("op-1");
  a.fail_commit = false;
  t.replies = {Ok(Handshake()), Ok(Page({}, 0)), Ok(Json::Obj({}))};
  r = Client(h, a, t).Sync();
  REQUIRE(r.state == "synced" && r.held.empty() && r.unconfirmed == 0);
  REQUIRE(a.confirmations.size() == 1 &&
          a.confirmations[0] == std::make_pair(std::string("op-1"), bytes));
  REQUIRE(h.unconfirmed.empty());
}

// A crash after the helper confirmed but before the record was dropped: the
// helper's repeat answer (seal_commit_mismatch) resolves the record.
void TestConfirmationAlreadyDelivered() {
  FakeHistory h;
  FakeAccount a;
  FakeTransport t;
  h.unconfirmed["op-9"] = "bytes-9";
  a.journal_gone.insert("op-9");
  t.replies = {Ok(Handshake()), Ok(Page({}, 0)), Ok(Json::Obj({}))};
  const Report r = Client(h, a, t).Sync();
  REQUIRE(r.state == "synced" && r.held.empty() && h.unconfirmed.empty());
}

// Review #39: no confirmed ready status -> capture is durably suspended.
void TestUnavailableStatusSuspends() {
  {
    FakeHistory h;
    FakeAccount a;
    FakeTransport t;
    h.authority.enabled = true;
    a.fail_status = "secret_store_locked";
    const Report r = Client(h, a, t).Sync();
    REQUIRE(r.state == "suspended" && r.code == "secret_store_locked");
    REQUIRE(h.suspended && !h.authority.enabled && t.requests.empty());
  }
  {
    FakeHistory h;
    FakeAccount a;
    FakeTransport t;
    h.authority.enabled = true;
    a.enrolled = false;
    const Report r = Client(h, a, t).Sync();
    REQUIRE(r.state == "not_enrolled" && h.suspended);
  }
}

// Review #39: a full page of held rows does not hide a later delete.
void TestHeldRowsDoNotStarve() {
  FakeHistory h;
  FakeAccount a;
  FakeTransport t;
  for (int k = 0; k < 101; ++k)
    h.pending.push_back(CreateIntent("op-" + std::to_string(k), "3"));
  Json::Array rejected;
  for (int k = 0; k < 100; ++k)
    rejected.push_back(Json::Obj({{"op_id", "op-" + std::to_string(k)},
                                  {"status", "rejected"},
                                  {"code", "revision_conflict"}}));
  t.replies = {Ok(Handshake()), Ok(Json::Obj({{"results", rejected}})),
               Ok(Json::Obj({{"results", Json::Arr({Accepted("op-100", 7)})}})),
               Ok(Page({}, 0)), Ok(Json::Obj({}))};
  const Report r = Client(h, a, t).Sync();
  REQUIRE(t.requests[2].first == "/v1/push" &&
          t.requests[2].second.find("\"op-100\"") != std::string::npos);
  REQUIRE(r.acknowledged == 1 && r.held.size() == 100);
  REQUIRE(r.state == "held" && r.queued == 100);
}

// Review #39: malformed pull pages stop recoverably without committing.
void TestMalformedPullPage() {
  std::vector<Json> pages;
  Json no_seq = Page({}, 2);
  no_seq["cursor"] = Json::Obj({{"stream_id", "strm"}});
  pages.push_back(no_seq);
  Json no_token = Page({}, 2, true);
  no_token["page_token"] = "";
  pages.push_back(no_token);
  pages.push_back(Page({}, 0, true));  // has_more without progress
  for (const auto& page : pages) {
    FakeHistory h;
    FakeAccount a;
    FakeTransport t;
    t.replies = {Ok(Handshake()), Ok(page)};
    const Report r = Client(h, a, t).Sync();
    REQUIRE(r.state == "stopped" && r.code == "invalid_pull_response");
    REQUIRE(h.cursor == 0 && h.applied.empty());
  }
}

// Review #39: a failed Refence transaction is a stopped round.
void TestRefenceFailureStops() {
  FakeHistory h;
  FakeAccount a;
  FakeTransport t;
  h.fail_refence = true;
  const Report r = Client(h, a, t).Sync();
  REQUIRE(r.state == "stopped" && r.code == "refence_failed");
  REQUIRE(t.requests.empty());
}

// Review #39 r2: a title changed before the create receipt becomes a replace
// when the create is acknowledged; the same round seals and pushes it.
void TestAckQueuedReplaceDrains() {
  FakeHistory h;
  FakeAccount a;
  FakeTransport t;
  h.pending.push_back(CreateIntent("op-1", "3"));
  h.on_ack["op-1"] = ReplaceIntent("op-2", "1");
  t.replies = {Ok(Handshake()),
               Ok(Json::Obj({{"results", Json::Arr({Accepted("op-1", 1)})}})),
               Ok(Json::Obj({{"results", Json::Arr({Accepted("op-2", 2)})}})),
               Ok(Page({}, 0)), Ok(Json::Obj({}))};
  const Report r = Client(h, a, t).Sync();
  REQUIRE(t.requests[2].first == "/v1/push" &&
          t.requests[2].second.find("\"op-2\"") != std::string::npos &&
          t.requests[2].second.find("\"replace\"") != std::string::npos &&
          t.requests[2].second.find("\"op-1\"") == std::string::npos);
  REQUIRE(r.sealed == 2 && r.acknowledged == 2);
  REQUIRE(r.state == "synced" && r.pending == 0 && h.pending.empty());
}

// The drain pass sends only the new replace, never a row already rejected
// this round.
void TestDrainSkipsSentRows() {
  FakeHistory h;
  FakeAccount a;
  FakeTransport t;
  h.pending.push_back(CreateIntent("op-1", "3"));
  Intent other = CreateIntent("op-2", "3");
  other.entity = "1:22222222-2222-4222-a222-222222222222";
  other.payload = Payload(other.entity, "B");
  h.pending.push_back(other);
  Intent replace = ReplaceIntent("op-3", "2");
  replace.entity = other.entity;
  replace.payload = Payload(other.entity, "Renamed");
  h.on_ack["op-2"] = replace;
  t.replies = {
      Ok(Handshake()),
      Ok(Json::Obj({{"results",
                     Json::Arr({Json::Obj({{"op_id", "op-1"},
                                           {"status", "rejected"},
                                           {"code", "capacity_exceeded"}}),
                                Accepted("op-2", 2)})}})),
      Ok(Json::Obj({{"results", Json::Arr({Accepted("op-3", 3)})}})),
      Ok(Page({}, 0)), Ok(Json::Obj({}))};
  const Report r = Client(h, a, t).Sync();
  REQUIRE(t.requests[2].first == "/v1/push" &&
          t.requests[2].second.find("\"op-3\"") != std::string::npos &&
          t.requests[2].second.find("\"op-1\"") == std::string::npos);
  REQUIRE(r.acknowledged == 2 && r.held.size() == 1);
  REQUIRE(r.state == "held" && r.queued == 1 && r.pending == 0);
}

// Work still eligible after the bounded drain is reported, never `synced`.
void TestUndrainedPendingIsHeld() {
  FakeHistory h;
  FakeAccount a;
  FakeTransport t;
  h.pending.push_back(CreateIntent("op-1", "3"));
  h.on_ack["op-1"] = ReplaceIntent("op-2", "1");
  h.on_ack["op-2"] = ReplaceIntent("op-3", "2");
  h.on_ack["op-3"] = ReplaceIntent("op-4", "3");
  t.replies = {Ok(Handshake()),
               Ok(Json::Obj({{"results", Json::Arr({Accepted("op-1", 1)})}})),
               Ok(Json::Obj({{"results", Json::Arr({Accepted("op-2", 2)})}})),
               Ok(Json::Obj({{"results", Json::Arr({Accepted("op-3", 3)})}})),
               Ok(Page({}, 0)), Ok(Json::Obj({}))};
  const Report r = Client(h, a, t).Sync();
  REQUIRE(r.acknowledged == 3 && h.pending.size() == 1);
  REQUIRE(r.state == "held" && r.pending == 1 && r.queued == 0);
}

// The #9 helper as HelperPorts sees it: status/seal/open/seal_committed plus
// the four fixed sync actions, each scripted with a reply or an error code.
struct ScriptedHelper {
  FakeAccount account;
  std::deque<std::pair<std::string, Json>> sync;  // (error code | "", reply)
  std::vector<std::string> actions;
  HelperAccount::Call Call() {
    return [this](const Json& r) -> Json {
      const std::string action = r.at("action").str();
      actions.push_back(action);
      if (action == "status")
        return Json::Obj({{"status", "ready"},
                          {"authority_generation", account.fence},
                          {"device_id", "dev-a"},
                          {"binding", Json::Obj({{"account_id", "acct"},
                                                 {"stream_id", "strm"}})}});
      if (action == "seal_history") {
        const std::string wire = account.Seal(
            r.at("authority_generation").integer(), r.at("header"),
            r.at("payload"));
        return Json::Obj({{"op_id", r.at("header").at("op_id")},
                          {"operation_bytes", wire},
                          {"authority_generation",
                           r.at("authority_generation")}});
      }
      if (action == "seal_committed") {
        account.SealCommitted(r.at("op_id").str(),
                              r.at("operation_bytes").str());
        return Json::Obj({});
      }
      if (action == "open_history")
        return Json::Obj(
            {{"payload", account.Open(r.at("operation_bytes").str())}});
      REQUIRE(action.rfind("sync_", 0) == 0);
      REQUIRE(r.at("authority_generation").integer() == account.fence);
      REQUIRE(!sync.empty());
      auto [code, reply] = sync.front();
      sync.pop_front();
      if (!code.empty())
        throw Error(code);
      return reply;
    };
  }
};

// 410 through the helper (proof_expired) stops with resync_required and
// leaves the replica, outbox and cursor exactly as they were.
void TestHelperProofExpiredKeepsState() {
  FakeHistory h;
  h.cursor = 5;
  h.applied.push_back({});
  h.pending.push_back(CreateIntent("op-1", "3"));
  ScriptedHelper helper;
  helper.sync = {{"", Handshake()}, {"proof_expired", Json()}};
  HelperPorts ports(helper.Call());
  const Report r = Client(h, ports, ports).Sync();
  REQUIRE(r.state == "stopped" && r.code == "resync_required");
  REQUIRE(r.retry_after_ms == -1);
  REQUIRE(h.cursor == 5 && h.applied.size() == 1 && h.generation == 1);
  REQUIRE(h.ready.size() == 1 && h.ready[0].op == "op-1");  // Outbox kept.
  REQUIRE(h.acked.empty() && helper.account.committed == 1);
  REQUIRE(helper.actions.back() == "sync_push" && helper.sync.empty());
  // The next round re-sends the same exact bytes.
  const std::string wire = h.ready[0].wire;
  helper.sync = {{"", Handshake()}, {"proof_expired", Json()}};
  Client(h, ports, ports).Sync();
  REQUIRE(h.ready.size() == 1 && h.ready[0].wire == wire && h.cursor == 5);
}

// A retryable helper refusal carries no Retry-After, so the scheduler's
// delay is exactly the client's own capped, jittered BackoffMs.
void TestHelperRetryUsesClientBackoff() {
  for (const char* code : {"rate_limited", "service_unavailable"}) {
    FakeHistory h;
    h.cursor = 2;
    ScriptedHelper helper;
    helper.sync = {{"", Handshake()},
                   {"", Page({}, 2)},
                   {code, Json()}};  // ack refused
    HelperPorts ports(helper.Call());
    const Report r = Client(h, ports, ports).Sync();
    REQUIRE(r.state == "retry" && r.code == code);
    REQUIRE(r.retry_after_ms == -1);
    REQUIRE(h.cursor == 2);
    for (int attempt : {0, 1, 4, 20})
      REQUIRE(BackoffMs(attempt, 0.5, r.retry_after_ms) ==
              BackoffMs(attempt, 0.5, -1));
    REQUIRE(BackoffMs(0, 0.5, r.retry_after_ms) == 500);
    REQUIRE(BackoffMs(20, 1.0, r.retry_after_ms) == 300000);
  }
  // Offline from the helper (network_unavailable) is "offline", not retry.
  FakeHistory h;
  ScriptedHelper helper;
  helper.sync = {{"network_unavailable", Json()}};
  HelperPorts ports(helper.Call());
  const Report r = Client(h, ports, ports).Sync();
  REQUIRE(r.state == "offline" && r.code == "network_unavailable");
}

// A malformed push receipt from the helper (wrong op_id, short results)
// stops the round as invalid_push_response with nothing acknowledged: the
// outbox keeps the exact bytes and the cursor does not move.
void TestHelperMalformedPushAcksNothing() {
  for (int variant : {0, 1}) {
    FakeHistory h;
    h.cursor = 4;
    h.pending.push_back(CreateIntent("op-1", "3"));
    ScriptedHelper helper;
    Json reply = variant == 0
        ? Json::Obj({{"results", Json::Arr({Json::Obj({{"op_id", "op-9"},
                                                       {"status", "accepted"},
                                                       {"seq", "5"}})})}})
        : Json::Obj({{"results", Json::Arr({})}});
    helper.sync = {{"", Handshake()}, {"", reply}};
    HelperPorts ports(helper.Call());
    const Report r = Client(h, ports, ports).Sync();
    REQUIRE(r.state == "stopped" && r.code == "invalid_push_response");
    REQUIRE(r.acknowledged == 0 && h.acked.empty());
    REQUIRE(h.cursor == 4);
    REQUIRE(h.ready.size() == 1 && h.ready[0].op == "op-1");
    REQUIRE(helper.actions.back() == "sync_push" && helper.sync.empty());
  }
}

// R4: a batch split into three helper pushes. Chunk 1 is accepted, chunk 2
// answers HTTP 200 with an invalid receipt list, chunk 3 is still queued.
// The adapter fails the batch with invalid_push_response: chunk 3 is never
// sent, and nothing from the batch (not even chunk 1) is acknowledged.
void TestHelperMalformedChunkStopsBatch() {
  for (int variant : {0, 1, 2}) {
    FakeHistory h;
    h.cursor = 4;
    // Escape-heavy ops: ~60 KB raw, ~120 KB inside a helper request. 17 fit
    // one client batch (< 1 MiB body) but need three helper requests.
    for (int k = 0; k < 17; ++k) {
      Intent i = CreateIntent("op-" + std::to_string(k), "3");
      i.order = k + 1;
      i.wire = Canonical(Json::Obj({{"op_id", i.op},
                                    {"q", std::string(30000, '"')}}));
      h.ready.push_back(i);
    }
    ScriptedHelper helper;
    helper.sync = {{"", Handshake()}};
    auto base = helper.Call();
    std::vector<size_t> chunk_sizes;
    HelperPorts ports([&](const Json& r) -> Json {
      if (r.at("action").str() != "sync_push")
        return base(r);
      const auto& ops = r.at("operations").array();
      chunk_sizes.push_back(ops.size());
      Json::Array results;
      for (const auto& op : ops)
        results.push_back(Json::Obj({{"op_id", Parse(op.str()).at("op_id")},
                                     {"status", "accepted"},
                                     {"seq", "9"}}));
      if (chunk_sizes.size() == 2) {
        if (variant == 0)
          results.pop_back();  // One receipt short.
        else if (variant == 1)
          results.front() = Json::Obj({{"op_id", "op-99"},
                                       {"status", "accepted"},
                                       {"seq", "9"}});
        else
          return Json::Obj({{"ok", true}});  // No receipt list at all.
      }
      return Json::Obj({{"results", Json(std::move(results))}});
    });
    const Report r = Client(h, ports, ports).Sync();
    REQUIRE(r.state == "stopped" && r.code == "invalid_push_response");
    REQUIRE(chunk_sizes.size() == 2);       // Chunk 3 never sent.
    REQUIRE(chunk_sizes[0] + chunk_sizes[1] < 17);
    REQUIRE(r.acknowledged == 0 && h.acked.empty());
    REQUIRE(h.ready.size() == 17 && h.cursor == 4);  // Whole batch kept.
  }
}

}  // namespace

int main() {
  int passed = 0;
  for (auto [name, test] :
       std::vector<std::pair<const char*, void (*)()>>{
           {"json", TestJson},
           {"backoff", TestBackoff},
           {"decode", TestDecode},
           {"full_round", TestFullRound},
           {"offline_seals_but_stops", TestOfflineSealsButStops},
           {"rejected_stays_queued", TestRejectedStaysQueued},
           {"status_mapping", TestStatusMapping},
           {"below_floor_needs_resync", TestBelowFloorNeedsResync},
           {"foreign_operation_refused", TestForeignOperationRefused},
           {"disabled_does_not_upload", TestDisabledDoesNotUpload},
           {"seal_refusal_keeps_intent", TestSealRefusalKeepsIntent},
           {"ambiguous_seal_keeps_fence", TestAmbiguousSealKeepsFence},
           {"confirmation_retried_after_ack", TestConfirmationRetriedAfterAck},
           {"confirmation_already_delivered",
            TestConfirmationAlreadyDelivered},
           {"unavailable_status_suspends", TestUnavailableStatusSuspends},
           {"held_rows_do_not_starve", TestHeldRowsDoNotStarve},
           {"malformed_pull_page", TestMalformedPullPage},
           {"refence_failure_stops", TestRefenceFailureStops},
           {"ack_queued_replace_drains", TestAckQueuedReplaceDrains},
           {"undrained_pending_is_held", TestUndrainedPendingIsHeld},
           {"drain_skips_sent_rows", TestDrainSkipsSentRows},
           {"helper_proof_expired_keeps_state",
            TestHelperProofExpiredKeepsState},
           {"helper_retry_uses_client_backoff",
            TestHelperRetryUsesClientBackoff},
           {"helper_malformed_push_acks_nothing",
            TestHelperMalformedPushAcksNothing},
           {"helper_malformed_chunk_stops_batch",
            TestHelperMalformedChunkStopsBatch}}) {
    try {
      test();
      ++passed;
    } catch (const std::exception& e) {
      std::cerr << "FAIL " << name << ": " << e.what() << "\n";
      return 1;
    }
  }
  std::cout << "sync-tests: " << passed << " passed\n";
  return 0;
}
