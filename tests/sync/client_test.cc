// Unit tests for the portable sync client with in-memory fakes for all ports.
#include <deque>
#include <iostream>
#include <map>
#include <stdexcept>

#include "native/sync/client.h"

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
  bool fail_apply = false;
  bool Generation(int64_t* g) override { return *g = generation, true; }
  bool Cursor(int64_t* c) override { return *c = cursor, true; }
  bool SetAuthority(const Authority& a) override {
    authority = a;
    return true;
  }
  bool Refence(const Authority& a) override {
    for (auto& i : pending)
      i.fence = a.fence;
    return true;
  }
  bool Pending(std::vector<Intent>* out) override {
    *out = pending;
    return true;
  }
  bool Seal(const Intent& i, const std::string& wire) override {
    for (auto it = pending.begin(); it != pending.end(); ++it)
      if (it->op == i.op) {
        Intent sealed = *it;
        sealed.wire = wire;
        ready.push_back(sealed);
        pending.erase(it);
        return true;
      }
    return false;
  }
  bool Uploadable(std::vector<Intent>* out) override {
    *out = ready;
    return true;
  }
  bool Acknowledge(const std::vector<Receipt>& rs) override {
    for (const auto& r : rs) {
      acked.push_back(r);
      std::erase_if(ready, [&](const Intent& i) { return i.op == r.op; });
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
  std::string fail_seal;
  int committed = 0;
  AccountStatus Status() override {
    return {true, ready, ready ? "ready" : "connecting", "acct", "strm",
            "dev-a", fence};
  }
  std::string Seal(int64_t f, const Json& header, const Json& payload) override {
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
  void SealCommitted(const std::string&, const std::string&) override {
    ++committed;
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
  REQUIRE(r.state == "synced");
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
           {"seal_refusal_keeps_intent", TestSealRefusalKeepsIntent}}) {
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
