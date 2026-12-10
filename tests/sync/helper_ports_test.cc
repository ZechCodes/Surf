// Unit tests for HelperPorts: helper-owned fixed actions, the round-bound
// authority generation, local refusal before the helper when unbound, and
// the helper error -> Client Response mapping (410, missing Retry-After).
#include <functional>
#include <iostream>
#include <stdexcept>
#include <vector>

#include "native/sync/helper_ports.h"

using namespace surf::sync;

#define REQUIRE(x)                                                    \
  do {                                                                \
    if (!(x))                                                         \
      throw std::runtime_error(std::string(__func__) + ":" +          \
                               std::to_string(__LINE__) + ": " #x);   \
  } while (0)

namespace {

const std::string kStream = "33333333-3333-4333-8333-333333333333";

struct FakeHelper {
  std::vector<Json> requests;
  std::string status = "ready";
  bool bound = true;
  int64_t generation = 7;
  std::string fail;  // Error code thrown for sync_* actions.
  Json reply = Json::Obj({{"ok", true}});
  HelperAccount::Call Call() {
    return [this](const Json& r) -> Json {
      requests.push_back(r);
      if (r.at("action").str() == "status") {
        Json s = Json::Obj({{"status", status},
                            {"authority_generation", generation}});
        if (bound) {
          s["binding"] = Json::Obj(
              {{"account_id", "acct"}, {"stream_id", kStream}});
          s["device_id"] = "dev";
        }
        return s;
      }
      if (!fail.empty())
        throw Error(fail);
      return reply;
    };
  }
};

void TestUnboundRefusesBeforeHelper() {
  FakeHelper h;
  HelperPorts ports(h.Call());
  // No Status() this round yet: refuse locally.
  Response r = ports.Post("/v1/handshake", "{}");
  REQUIRE(r.status == 412);
  REQUIRE(r.body.at("code").str() == "authority_unbound");
  REQUIRE(h.requests.empty());
  // Paused (not ready) helper: still refused locally.
  h.status = "paused";
  REQUIRE(!ports.Status().ready);
  r = ports.Post("/v1/handshake", "{}");
  REQUIRE(r.status == 412 && h.requests.size() == 1);
  // Not enrolled: refused locally.
  h.status = "ready";
  h.bound = false;
  ports.Status();
  r = ports.Post("/v1/ack", R"({"cursor":{"seq":"1","stream_id":"x"}})");
  REQUIRE(r.status == 412 && h.requests.size() == 2);
  // A Status() that throws leaves the ports unbound.
  h.bound = true;
  ports.Status();
  HelperPorts failing([](const Json&) -> Json { throw Error("locked"); });
  bool threw = false;
  try {
    failing.Status();
  } catch (const Error&) {
    threw = true;
  }
  REQUIRE(threw);
  REQUIRE(failing.Post("/v1/handshake", "{}").status == 412);
}

void TestFixedActionsCarryGeneration() {
  FakeHelper h;
  HelperPorts ports(h.Call());
  ports.Status();
  REQUIRE(ports.Post("/v1/handshake", R"({"protocol":1})").status == 200);
  const Json& hs = h.requests.back();
  REQUIRE(hs.at("action").str() == "sync_handshake");
  REQUIRE(hs.at("authority_generation").integer() == 7);
  REQUIRE(hs.object().size() == 2);  // The helper owns the handshake body.

  const std::string op =
      R"({"a":1,"envelope":{"sig":"x"},"op_id":"op-1","z":"y"})";
  const std::string push = R"({"operations":[)" + op + R"(],"protocol":1})";
  h.reply = Json::Obj({{"results", Json::Arr({Json::Obj({{"op_id", "op-1"},
                                                         {"status", "accepted"},
                                                         {"seq", "1"}})})}});
  REQUIRE(ports.Post("/v1/push", push).status == 200);
  h.reply = Json::Obj({{"ok", true}});
  const Json& p = h.requests.back();
  REQUIRE(p.at("action").str() == "sync_push");
  REQUIRE(p.at("operations").array().size() == 1);
  REQUIRE(p.at("operations").array()[0].str() == op);  // Exact bytes.
  REQUIRE(p.object().size() == 3);

  const std::string pull =
      R"({"cursor":{"seq":"4","stream_id":")" + kStream + R"("},"limit":50})";
  REQUIRE(ports.Post("/v1/pull", pull).status == 200);
  REQUIRE(h.requests.back().at("action").str() == "sync_pull");
  REQUIRE(Canonical(h.requests.back().at("request")) == pull);

  REQUIRE(ports.Post("/v1/ack", R"({"cursor":{"seq":"4","stream_id":"s"}})")
              .status == 200);
  REQUIRE(h.requests.back().at("action").str() == "sync_ack");
  REQUIRE(h.requests.back().at("cursor").at("seq").str() == "4");

  // A later round picks up the helper's new generation.
  h.generation = 9;
  ports.Status();
  ports.Post("/v1/handshake", "{}");
  REQUIRE(h.requests.back().at("authority_generation").integer() == 9);
}

void TestNonCanonicalPushAndUnknownRouteRefused() {
  FakeHelper h;
  HelperPorts ports(h.Call());
  ports.Status();
  const size_t before = h.requests.size();
  // Re-serialized (non-canonical) body: refuse, never re-encode.
  REQUIRE(ports.Post("/v1/push", R"({"protocol":1,"operations":[{"a":1}]})")
              .body.at("code")
              .str() == "invalid_request");
  REQUIRE(ports.Post("/v1/push", R"({"operations":[{"b":1, "a":2}],"protocol":1})")
              .status == 412);
  REQUIRE(ports.Post("/v1/other", "{}").body.at("code").str() ==
          "invalid_route");
  REQUIRE(ports.Post("/v1/ack", "{}").status == 412);
  REQUIRE(ports.Post("/v1/pull", "not json").status == 412);
  REQUIRE(h.requests.size() == before);
}

void TestHelperErrorMapping() {
  struct Case {
    const char* code;
    int status;
    const char* body_code;  // nullptr: null body.
  };
  const Case cases[] = {
      {"network_unavailable", 0, nullptr},
      {"rate_limited", 429, "rate_limited"},
      {"service_unavailable", 503, "service_unavailable"},
      {"reauthentication_required", 401, "reauthentication_required"},
      {"account_access_denied", 403, "account_access_denied"},
      {"authority_conflict", 409, "authority_conflict"},
      {"proof_expired", 410, "resync_required"},
      {"unsupported_request", 422, "unsupported_request"},
      {"upgrade_required", 426, "upgrade_required"},
      {"stale_authority", 412, "stale_authority"},
      {"sync_unavailable", 412, "sync_unavailable"},
      {"not_enrolled", 412, "not_enrolled"},
      {"wrong_account", 412, "wrong_account"},
      {"invalid_signature", 412, "invalid_signature"},
  };
  for (const auto& c : cases) {
    FakeHelper h;
    h.fail = c.code;
    HelperPorts ports(h.Call());
    ports.Status();
    Response r = ports.Post("/v1/handshake", "{}");
    REQUIRE(r.status == c.status);
    REQUIRE(r.retry_after_ms == -1);  // The helper never carries Retry-After.
    if (c.body_code)
      REQUIRE(r.body.at("code").str() == c.body_code);
    else
      REQUIRE(r.body.is_null());
  }
}

// A near-limit batch (the client's 1 MiB raw body) becomes several helper
// requests, each under the IPC cap, with exact bytes in order; results are
// concatenated; a failed chunk fails the whole batch.
void TestNearLimitPushIsChunked() {
  // Ops full of quotes so escaping overhead is large: ~60 KiB each.
  std::vector<std::string> ops;
  std::string body = "{\"operations\":[";
  size_t raw = 0;
  for (int k = 0; raw < 1048576 - 70000; ++k) {
    Json::Object o;
    o["op_id"] = "op-" + std::to_string(k);
    for (int f = 0; f < 600; ++f)
      o["f" + std::to_string(1000 + f)] = std::string(90, 'a');
    ops.push_back(Canonical(Json(o)));
    raw += ops.back().size() + 1;
    body += (k ? "," : "") + ops.back();
  }
  body += "],\"protocol\":1}";
  REQUIRE(body.size() <= 1048576);
  Json::Array escaped;
  for (const auto& op : ops)
    escaped.push_back(op);
  const size_t single = Canonical(Json::Obj({{"action", "sync_push"},
                                             {"authority_generation", 7},
                                             {"operations", Json(escaped)}}))
                            .size();
  REQUIRE(single > HelperPorts::kHelperIpcCap);  // One request would not fit.

  FakeHelper h;
  std::vector<size_t> sizes;
  std::vector<std::string> seen;
  auto base = h.Call();
  HelperPorts ports([&](const Json& r) -> Json {
    if (r.at("action").str() != "sync_push")
      return base(r);
    sizes.push_back(Canonical(r).size());
    Json::Array results;
    for (const auto& op : r.at("operations").array()) {
      seen.push_back(op.str());
      results.push_back(Json::Obj({{"op_id", Parse(op.str()).at("op_id")},
                                   {"status", "accepted"},
                                   {"seq", std::to_string(seen.size())}}));
    }
    return Json::Obj({{"results", Json(std::move(results))}});
  });
  ports.Status();
  Response r = ports.Post("/v1/push", body);
  REQUIRE(r.status == 200);
  REQUIRE(sizes.size() >= 2 && ports.push_requests() == int(sizes.size()));
  for (size_t n : sizes)
    REQUIRE(n <= HelperPorts::kMaxHelperRequest);
  REQUIRE(seen == ops);  // Exact bytes, original order, each once.
  const auto& results = r.body.at("results").array();
  REQUIRE(results.size() == ops.size());
  for (size_t k = 0; k < ops.size(); ++k)
    REQUIRE(results[k].at("op_id").str() == "op-" + std::to_string(k));

  // Second chunk fails: the whole batch reports that failure.
  int calls = 0;
  HelperPorts failing([&](const Json& r) -> Json {
    if (r.at("action").str() != "sync_push")
      return base(r);
    if (++calls == 2)
      throw Error("service_unavailable");
    Json::Array results;
    for (const auto& op : r.at("operations").array())
      results.push_back(Json::Obj({{"op_id", Parse(op.str()).at("op_id")},
                                   {"status", "accepted"},
                                   {"seq", "1"}}));
    return Json::Obj({{"results", Json(std::move(results))}});
  });
  failing.Status();
  r = failing.Post("/v1/push", body);
  REQUIRE(r.status == 503 && r.retry_after_ms == -1 && calls == 2);

  // Chunk 1 is well-formed; chunk 2 is malformed in each way. The adapter
  // returns an explicit non-success invalid_push_response and stops: no
  // results (not even chunk 1's) are returned, no further chunk is sent.
  const std::vector<std::pair<const char*, std::function<Json(const Json&)>>>
      malformed = {
          {"not an object", [](const Json&) { return Json::Arr({1}); }},
          {"no results", [](const Json&) { return Json::Obj({{"ok", true}}); }},
          {"results not array",
           [](const Json&) { return Json::Obj({{"results", "x"}}); }},
          {"one result short",
           [](const Json& ops) {
             Json::Array a;
             for (size_t k = 1; k < ops.array().size(); ++k)
               a.push_back(Json::Obj({{"op_id", Parse(ops.array()[k].str()).at("op_id")},
                                      {"status", "accepted"}, {"seq", "1"}}));
             return Json::Obj({{"results", Json(std::move(a))}});
           }},
          {"op_id mismatch",
           [](const Json& ops) {
             Json::Array a;
             for (const auto& op : ops.array())
               a.push_back(Json::Obj({{"op_id", Parse(op.str()).at("op_id").str() + "x"},
                                      {"status", "accepted"}, {"seq", "1"}}));
             return Json::Obj({{"results", Json(std::move(a))}});
           }},
          {"result not an object",
           [](const Json& ops) {
             Json::Array a(ops.array().size(), Json("accepted"));
             return Json::Obj({{"results", Json(std::move(a))}});
           }},
      };
  for (const auto& [name, reply] : malformed) {
    int pushes = 0;
    HelperPorts bad([&](const Json& r) -> Json {
      if (r.at("action").str() != "sync_push")
        return base(r);
      ++pushes;
      Json::Array results;
      for (const auto& op : r.at("operations").array())
        results.push_back(Json::Obj({{"op_id", Parse(op.str()).at("op_id")},
                                     {"status", "accepted"},
                                     {"seq", "1"}}));
      if (pushes == 2)
        return reply(r.at("operations"));
      return Json::Obj({{"results", Json(std::move(results))}});
    });
    bad.Status();
    r = bad.Post("/v1/push", body);
    if (!(r.status == 412 && r.body.at("code").str() == "invalid_push_response" &&
          !r.body.has("results") && pushes == 2))
      throw std::runtime_error(std::string("malformed chunk accepted: ") + name);
  }
}

}  // namespace

int main() {
  const struct {
    const char* name;
    void (*fn)();
  } tests[] = {
      {"unbound_refuses_before_helper", TestUnboundRefusesBeforeHelper},
      {"fixed_actions_carry_generation", TestFixedActionsCarryGeneration},
      {"noncanonical_push_and_unknown_route",
       TestNonCanonicalPushAndUnknownRouteRefused},
      {"helper_error_mapping", TestHelperErrorMapping},
      {"near_limit_push_is_chunked", TestNearLimitPushIsChunked},
  };
  int failed = 0;
  for (const auto& t : tests) {
    try {
      t.fn();
      std::cout << "ok   " << t.name << "\n";
    } catch (const std::exception& e) {
      ++failed;
      std::cout << "FAIL " << t.name << ": " << e.what() << "\n";
    }
  }
  std::cout << (failed ? "FAILED " : "passed ") << (5 - failed) << "/5\n";
  return failed ? 1 : 0;
}
