#include "native/sync/helper_ports.h"

#include <utility>
#include <vector>

namespace surf::sync {

HelperPorts::HelperPorts(HelperAccount::Call call)
    : call_(call), account_(std::move(call)) {}

AccountStatus HelperPorts::Status() {
  bound_ = false;
  AccountStatus status = account_.Status();
  generation_ = status.authority_generation;
  bound_ = status.enrolled && status.ready;
  return status;
}

std::string HelperPorts::Seal(int64_t authority_generation,
                              const Json& header,
                              const Json& payload) {
  return account_.Seal(authority_generation, header, payload);
}

void HelperPorts::SealCommitted(const std::string& op,
                                const std::string& operation_bytes) {
  account_.SealCommitted(op, operation_bytes);
}

Json HelperPorts::Open(const std::string& operation_bytes) {
  return account_.Open(operation_bytes);
}

// op_id of one stored operation (already canonical-checked by Post).
static std::string OpId(const std::string& op) {
  try {
    const Json parsed = Parse(op);
    if (parsed.is_object() && parsed.has("op_id") &&
        parsed.at("op_id").is_string())
      return parsed.at("op_id").str();
  } catch (const Error&) {
  }
  return std::string();
}

Response HelperFailure(const std::string& code) {
  Response r;
  r.body = Json::Obj({{"code", code}});
  if (code == "network_unavailable")
    r.status = 0;
  else if (code == "rate_limited")
    r.status = 429;
  else if (code == "service_unavailable")
    r.status = 503;
  else if (code == "reauthentication_required")
    r.status = 401;
  else if (code == "account_access_denied")
    r.status = 403;
  else if (code == "authority_conflict")
    r.status = 409;
  else if (code == "proof_expired") {
    r.status = 410;
    r.body = Json::Obj({{"code", "resync_required"}});
  } else if (code == "unsupported_request")
    r.status = 422;
  else if (code == "upgrade_required")
    r.status = 426;
  else
    r.status = 412;
  if (r.status == 0)
    r.body = Json();
  return r;
}

Response HelperPorts::Request(Json request) {
  // No round-bound authority: refuse locally, never reach the helper.
  if (!bound_)
    return HelperFailure("authority_unbound");
  request["authority_generation"] = generation_;
  try {
    Response r;
    r.status = 200;
    r.body = call_(request);
    return r;
  } catch (const Error& e) {
    return HelperFailure(e.what());
  }
}

size_t HelperPorts::PushRequestSize(const std::vector<std::string>& ops,
                                    size_t begin,
                                    size_t end) const {
  Json::Array chunk(ops.begin() + begin, ops.begin() + end);
  return Canonical(Json::Obj({{"action", "sync_push"},
                              {"authority_generation", generation_},
                              {"operations", Json(std::move(chunk))}}))
      .size();
}

Response HelperPorts::Push(const std::vector<std::string>& ops) {
  // Each operation travels as a JSON string inside the helper request, which
  // adds escaping and framing to the client's 1 MiB body budget. Split the
  // batch at operation boundaries so every request fits the helper IPC cap.
  // Results are concatenated in order; the first failed chunk is returned
  // as is (a malformed one as invalid_push_response, 412), so Client
  // acknowledges nothing from this batch and re-sends the
  // same exact bytes next round (earlier chunks then come back "duplicate"
  // with their original seq).
  Json::Array results;
  size_t begin = 0;
  while (begin < ops.size()) {
    size_t end = begin + 1;
    while (end < ops.size() &&
           PushRequestSize(ops, begin, end + 1) <= kMaxHelperRequest)
      ++end;
    if (PushRequestSize(ops, begin, end) > kMaxHelperRequest)
      return HelperFailure("request_too_large");
    Json::Array chunk(ops.begin() + begin, ops.begin() + end);
    Response r = Request(Json::Obj({{"action", "sync_push"},
                                    {"operations", Json(std::move(chunk))}}));
    if (r.status != 200)
      return r;
    // A malformed chunk fails the whole batch explicitly, before any receipt
    // from this or an earlier chunk reaches the client: the merged response
    // must never depend on Client's whole-batch checks to catch it.
    if (!r.body.is_object() || !r.body.has("results") ||
        !r.body.at("results").is_array() ||
        r.body.at("results").array().size() != end - begin)
      return HelperFailure("invalid_push_response");
    const auto& chunk_results = r.body.at("results").array();
    for (size_t k = 0; k < chunk_results.size(); ++k) {
      const Json& result = chunk_results[k];
      if (!result.is_object() || !result.has("op_id") ||
          !result.at("op_id").is_string() ||
          result.at("op_id").str().empty() ||
          result.at("op_id").str() != OpId(ops[begin + k]))
        return HelperFailure("invalid_push_response");
      results.push_back(result);
    }
    ++chunks_;
    begin = end;
  }
  Response out;
  out.status = 200;
  out.body = Json::Obj({{"results", Json(std::move(results))}});
  return out;
}

Response HelperPorts::Post(const std::string& path, const std::string& body) {
  Json parsed;
  try {
    parsed = Parse(body);
  } catch (const Error&) {
    return HelperFailure("invalid_request");
  }
  if (path == "/v1/handshake")
    // The helper sends its own fixed handshake body; Client's is identical.
    return Request(Json::Obj({{"action", "sync_handshake"}}));
  if (path == "/v1/push") {
    // Exact stored bytes: a canonical body means every operation is the
    // canonical text the helper sealed, so nothing is re-serialized.
    if (Canonical(parsed) != body || !parsed.is_object() ||
        !parsed.has("operations") || !parsed.at("operations").is_array())
      return HelperFailure("invalid_request");
    std::vector<std::string> ops;
    for (const auto& op : parsed.at("operations").array())
      ops.push_back(Canonical(op));
    return Push(ops);
  }
  if (path == "/v1/pull")
    return Request(Json::Obj({{"action", "sync_pull"}, {"request", parsed}}));
  if (path == "/v1/ack" && parsed.is_object() && parsed.has("cursor"))
    return Request(
        Json::Obj({{"action", "sync_ack"}, {"cursor", parsed.at("cursor")}}));
  return HelperFailure("invalid_route");
}

}  // namespace surf::sync
