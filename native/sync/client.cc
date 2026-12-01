// Copyright 2026 Surf. SPDX-License-Identifier: BSD-3-Clause
#include "native/sync/client.h"

#include <algorithm>
#include <charconv>

namespace surf::sync {
namespace {

constexpr char kCollection[] = "history.visit";
constexpr size_t kMaxBody = 1048576;
constexpr size_t kMaxBatch = 100;
// Seal+push passes per round: covers an ack-queued replace and its follow-up.
constexpr int kDrainPasses = 3;
constexpr int64_t kMaxBackoffMs = 300000;

const Json& Capabilities() {
  static const Json caps = Json::Arr(
      {"history.visit@1", "delete@1", "clear@1", "checkpoint@1",
       "envelope.aes256gcm@1", "history.until-delete@1",
       "history.offline-read@1"});
  return caps;
}

// Decimal sequence/generation string: 0..INT64_MAX, no leading zeroes.
int64_t Decimal(const std::string& s) {
  if (s.empty() || s.size() > 19 || (s.size() > 1 && s[0] == '0'))
    return -1;
  int64_t v = -1;
  auto [end, err] = std::from_chars(s.data(), s.data() + s.size(), v);
  return err == std::errc() && end == s.data() + s.size() ? v : -1;
}
int64_t Decimal(const Json& v) {
  return v.is_string() ? Decimal(v.str()) : -1;
}

bool IsHex(char c) {
  return (c >= '0' && c <= '9') || (c >= 'a' && c <= 'f');
}
bool IsUuid4(const std::string& s) {
  if (s.size() != 36)
    return false;
  for (size_t i = 0; i < s.size(); ++i) {
    if (i == 8 || i == 13 || i == 18 || i == 23) {
      if (s[i] != '-')
        return false;
    } else if (!IsHex(s[i])) {
      return false;
    }
  }
  return s[14] == '4' && (s[19] == '8' || s[19] == '9' || s[19] == 'a' ||
                          s[19] == 'b');
}
bool IsEntity(const std::string& s) {
  const auto colon = s.find(':');
  return colon != std::string::npos && Decimal(s.substr(0, colon)) > 0 &&
         IsUuid4(s.substr(colon + 1));
}
bool IsWebUrl(const std::string& s) {
  return s.size() <= 8192 &&
         (s.rfind("http://", 0) == 0 || s.rfind("https://", 0) == 0);
}
bool IsTimestamp(const std::string& s) {
  // YYYY-MM-DDTHH:MM:SS.mmmZ
  static const char kShape[] = "dddd-dd-ddTdd:dd:dd.dddZ";
  if (s.size() != sizeof(kShape) - 1)
    return false;
  for (size_t i = 0; i < s.size(); ++i) {
    if (kShape[i] == 'd' ? (s[i] < '0' || s[i] > '9') : s[i] != kShape[i])
      return false;
  }
  return true;
}
const std::string* Text(const Json& o, const char* key) {
  if (!o.has(key) || !o.at(key).is_string())
    return nullptr;
  return &o.at(key).str();
}
std::string CodeOf(const Response& r) {
  const auto* code = Text(r.body, "code");
  return code ? *code : "http_" + std::to_string(r.status);
}

}  // namespace

Json Report::ToJson() const {
  Json::Array held_codes;
  for (const auto& h : held)
    held_codes.push_back(h);
  Json out = Json::Obj({{"state", state},
                        {"pending", pending},
                        {"queued", queued},
                        {"suspended", suspended},
                        {"unconfirmed", unconfirmed},
                        {"sealed", sealed},
                        {"acknowledged", acknowledged},
                        {"held", held_codes},
                        {"events", events},
                        {"applied", applied},
                        {"deleted", deleted},
                        {"cleared", cleared},
                        {"cursor", cursor}});
  if (!code.empty())
    out["code"] = code;
  if (retry_after_ms >= 0)
    out["retry_after_ms"] = retry_after_ms;
  return out;
}

// ---------------------------------------------------------------- helper --

AccountStatus HelperAccount::Status() {
  const Json r = call_(Json::Obj({{"action", "status"}}));
  AccountStatus s;
  if (const auto* state = Text(r, "status"))
    s.state = *state;
  s.ready = s.state == "ready";
  if (r.has("authority_generation") && r.at("authority_generation").is_int())
    s.authority_generation = r.at("authority_generation").integer();
  if (r.has("binding") && r.at("binding").is_object()) {
    const Json& b = r.at("binding");
    const auto* account = Text(b, "account_id");
    const auto* stream = Text(b, "stream_id");
    const auto* device = Text(r, "device_id");
    if (account && stream && device) {
      s.enrolled = true;
      s.account = *account;
      s.stream = *stream;
      s.device = *device;
    }
  }
  if (!s.enrolled)
    s.ready = false;
  return s;
}
std::string HelperAccount::Seal(int64_t authority_generation,
                                const Json& header,
                                const Json& payload) {
  const Json r = call_(Json::Obj({{"action", "seal_history"},
                                  {"authority_generation",
                                   authority_generation},
                                  {"header", header},
                                  {"payload", payload}}));
  const auto* bytes = Text(r, "operation_bytes");
  const auto* op = Text(r, "op_id");
  if (!bytes || !op || *op != header.at("op_id").str() ||
      !r.has("authority_generation") ||
      r.at("authority_generation") != Json(authority_generation))
    throw Error("stale_seal_reply");
  return *bytes;
}
void HelperAccount::SealCommitted(const std::string& op,
                                  const std::string& operation_bytes) {
  call_(Json::Obj({{"action", "seal_committed"},
                   {"op_id", op},
                   {"operation_bytes", operation_bytes}}));
}
Json HelperAccount::Open(const std::string& operation_bytes) {
  const Json r = call_(Json::Obj(
      {{"action", "open_history"}, {"operation_bytes", operation_bytes}}));
  if (!r.has("payload"))
    throw Error("integrity_error");
  return r.at("payload");
}

// ---------------------------------------------------------------- client --

Report Client::Sync() {
  try {
    return Round();
  } catch (const Error&) {
    // Defensive: every expected malformed input has an explicit check. A
    // throw that still escapes leaves durable state untouched.
    Report report;
    report.state = "stopped";
    report.code = "client_error";
    return report;
  }
}

Report Client::Suspended(Report report,
                         const std::string& state,
                         const std::string& code) {
  // No confirmed authority this round: stop new capture entering the sync
  // outbox, keeping the binding, fence and queued bytes for a later ready.
  if (!history_.Suspend()) {
    report.state = "stopped";
    report.code = "suspend_failed";
    return report;
  }
  report.state = state;
  report.code = code;
  return report;
}

Report Client::Round() {
  Report report;
  AccountStatus status;
  try {
    status = account_.Status();
  } catch (const Error& e) {
    return Suspended(report, "suspended", e.what());
  }
  int64_t generation = 0;
  if (!history_.Generation(&generation) || !history_.Cursor(&report.cursor))
    return Suspended(report, "stopped", "history_unavailable");
  if (!status.enrolled)
    return Suspended(report, "not_enrolled", "");
  Authority authority{status.account,
                      status.stream,
                      status.device,
                      std::to_string(status.authority_generation),
                      generation,
                      status.ready};
  // A disabled authority keeps the binding and pauses upload. A refused
  // binding (another account, older fence) is never relabelled.
  if (!history_.SetAuthority(authority))
    return Suspended(report, "stopped", "authority_refused");
  if (!status.ready) {
    report.state = "disabled";
    report.code = status.state;
    return report;
  }
  if (!history_.Refence(authority)) {
    report.state = "stopped";
    report.code = "refence_failed";
    return report;
  }
  Confirm(&report);
  if (!SealPending(authority, &report))
    return report;
  if (!Handshake(authority, &report))
    return report;
  // An acknowledged create can queue a title replace (#7 Acknowledge):
  // seal and push it in this round. Each pass rescans the outbox (SQLite
  // can reuse an acknowledged row's rowid for the new replace) and skips ops
  // already sent this round, so held rows are not resent. Anything left
  // after kDrainPasses is reported.
  std::set<std::string> sent;
  for (int pass = 1;; ++pass) {
    if (!Push(&report, &sent))
      return report;
    std::vector<Intent> more;
    if (!history_.Pending(&more)) {
      report.state = "stopped";
      report.code = "history_unavailable";
      return report;
    }
    if (more.empty() || pass == kDrainPasses)
      break;
    if (!SealPending(authority, &report))
      return report;
  }
  if (!Pull(&authority, &report))
    return report;
  Backlog backlog;
  if (!history_.Outstanding(&backlog)) {
    report.state = "stopped";
    report.code = "history_unavailable";
    return report;
  }
  report.pending = backlog.pending;
  report.queued = backlog.queued;
  report.suspended = backlog.suspended;
  report.unconfirmed = backlog.unconfirmed;
  report.state = backlog.pending || backlog.queued || backlog.suspended ||
                         backlog.unconfirmed
                     ? "held"
                     : "synced";
  return report;
}

void Client::Confirm(Report* report) {
  // Retry helper confirmations left over from earlier rounds or processes.
  std::vector<Sealed> sealed;
  if (!history_.Unconfirmed(&sealed)) {
    report->held.push_back("seal_commit_unconfirmed");
    return;
  }
  for (const auto& s : sealed) {
    try {
      account_.SealCommitted(s.op, s.wire);
    } catch (const Error& e) {
      // The #9 helper erases its journal entry on the first confirmation and
      // answers a repeat with seal_commit_mismatch. These bytes are exactly
      // what it returned for `op`, so that answer means the entry is already
      // gone (confirmed before a crash that lost our record).
      if (std::string(e.what()) != "seal_commit_mismatch") {
        report->held.push_back("seal_commit_unconfirmed");
        continue;
      }
    }
    if (!history_.Confirmed(s.op))
      report->held.push_back("seal_commit_unconfirmed");
  }
}

bool Client::SealPending(const Authority& authority, Report* report) {
  // Pending() pages 100 at a time; every iteration must seal or stop.
  for (;;) {
    std::vector<Intent> intents;
    if (!history_.Pending(&intents)) {
      report->state = "stopped";
      report->code = "history_unavailable";
      return false;
    }
    if (intents.empty())
      return true;
    for (const auto& i : intents) {
      const bool data = i.kind == "create" || i.kind == "replace";
      if (i.account != authority.account || i.stream != authority.stream ||
          i.device != authority.device || i.fence != authority.fence ||
          Decimal(i.generation) != authority.generation ||
          (i.kind != "clear" && !IsEntity(i.entity)) ||
          (!data && i.kind != "delete" && i.kind != "clear")) {
        report->state = "stopped";
        report->code = "intent_binding_mismatch";
        return false;
      }
      Json header = Json::Obj(
          {{"protocol", 1},
           {"account_id", i.account},
           {"stream_id", i.stream},
           {"device_id", i.device},
           {"op_id", i.op},
           {"collection", kCollection},
           {"generation", i.generation},
           {"kind", i.kind},
           {"entity_id", i.kind == "clear" ? Json() : Json(i.entity)},
           {"schema", data ? Json(1) : Json()},
           {"base_seq", i.kind == "create"    ? Json("0")
                        : i.kind == "replace" ? Json(i.base_seq)
                                              : Json()}});
      // Durable before the helper sees the request: from here on the intent
      // is never refenced, so its original identity stays recoverable.
      if (!history_.BeginSeal(i)) {
        report->state = "stopped";
        report->code = "seal_journal_failed";
        return false;
      }
      std::string bytes;
      try {
        bytes = account_.Seal(Decimal(authority.fence), header,
                              data ? Parse(i.payload) : Json());
      } catch (const Error& e) {
        // Sealing is local and works offline; a refusal (locked keys,
        // stale authority, full journal) keeps the intent queued.
        report->state = "stopped";
        report->code = e.what();
        return false;
      }
      if (!history_.Seal(i, bytes)) {
        // Do not confirm: the helper keeps its journal entry for retry.
        report->state = "stopped";
        report->code = "seal_commit_failed";
        return false;
      }
      ++report->sealed;
      try {
        account_.SealCommitted(i.op, bytes);
      } catch (const Error&) {
        // The unconfirmed record keeps the bytes; Confirm retries next round.
        report->held.push_back("seal_commit_unconfirmed");
        continue;
      }
      if (!history_.Confirmed(i.op))
        report->held.push_back("seal_commit_unconfirmed");
    }
  }
}

bool Client::Failed(const Response& r, Report* report) {
  report->code = CodeOf(r);
  if (r.status == 0) {
    report->state = "offline";
    report->code = "network_unavailable";
  } else if (r.status == 429 || r.status == 503) {
    report->state = "retry";
    report->retry_after_ms = r.retry_after_ms;
  } else {
    // 401 reauthenticate, 403 revoked/denied, 409 conflict/capacity,
    // 410 resync_required (checkpoint), 422 unsupported, 426 upgrade.
    report->state = "stopped";
  }
  return false;
}

bool Client::Handshake(const Authority& authority, Report* report) {
  const Json body = Json::Obj(
      {{"protocol", 1},
       {"device_id", authority.device},
       {"read_schemas", Json::Obj({{kCollection, Json::Arr({1})}})},
       {"write_schemas", Json::Obj({{kCollection, Json::Arr({1})}})},
       {"capabilities", Capabilities()}});
  const Response r = transport_.Post("/v1/handshake", Canonical(body));
  if (r.status != 200)
    return Failed(r, report);
  const Json& h = r.body;
  const auto* account = Text(h, "account_id");
  const auto* stream = Text(h, "stream_id");
  if (!account || !stream || *account != authority.account ||
      *stream != authority.stream) {
    report->state = "stopped";
    report->code = "wrong_account";
    return false;
  }
  // Selected policy: until explicit delete, offline-readable, no expiry.
  bool caps = h.has("capabilities") && h.at("capabilities").is_array();
  if (caps)
    for (const auto& c : Capabilities().array())
      caps = caps && std::find(h.at("capabilities").array().begin(),
                               h.at("capabilities").array().end(),
                               c) != h.at("capabilities").array().end();
  const auto* mode = Text(h, "retention_mode");
  if (!caps || !mode || *mode != "until_delete" || !h.has("offline_read") ||
      h.at("offline_read") != Json(true) ||
      (h.has("expires_at") && !h.at("expires_at").is_null())) {
    report->state = "stopped";
    report->code = "upgrade_required";
    return false;
  }
  const int64_t floor = h.has("min_cursor") ? Decimal(h.at("min_cursor")) : -1;
  if (floor < 0) {
    report->state = "stopped";
    report->code = "invalid_handshake";
    return false;
  }
  if (report->cursor < floor) {
    // Checkpoint staging is not implemented here; keep replica and outbox.
    report->state = "stopped";
    report->code = "resync_required";
    return false;
  }
  return true;
}

bool Client::Push(Report* report, std::set<std::string>* sent) {
  // Page forward through the outbox by order. Rejected rows and accepted
  // clears stay queued behind `after`, so they never starve later operations;
  // rows already sent this round are skipped.
  int64_t after = 0;
  for (;;) {
    std::vector<Intent> ready;
    if (!history_.Uploadable(after, &ready)) {
      report->state = "stopped";
      report->code = "history_unavailable";
      return false;
    }
    if (ready.empty())
      return true;
    std::vector<const Intent*> batch;
    size_t size = 32;
    int64_t last = after;
    for (const auto& i : ready) {
      if (sent->count(i.op)) {
        last = i.order;
        continue;
      }
      if (i.kind == "clear" && !batch.empty())
        break;  // Clear travels alone.
      if (batch.size() == kMaxBatch || size + i.wire.size() + 1 > kMaxBody)
        break;
      batch.push_back(&i);
      size += i.wire.size() + 1;
      last = i.order;
      if (i.kind == "clear")
        break;
    }
    if (last <= after) {  // No progress: the port broke its ordering.
      report->state = "stopped";
      report->code = "history_unavailable";
      return false;
    }
    after = last;
    if (batch.empty())
      continue;
    for (const auto* i : batch)
      sent->insert(i->op);
    // Exact stored bytes, never re-serialized.
    std::string body = "{\"operations\":[";
    for (size_t k = 0; k < batch.size(); ++k) {
      if (k)
        body.push_back(',');
      body += batch[k]->wire;
    }
    body += "],\"protocol\":1}";
    const Response r = transport_.Post("/v1/push", body);
    if (r.status != 200)
      return Failed(r, report);
    if (!r.body.has("results") || !r.body.at("results").is_array() ||
        r.body.at("results").array().size() != batch.size()) {
      report->state = "stopped";
      report->code = "invalid_push_response";
      return false;
    }
    std::vector<Receipt> receipts;
    for (size_t k = 0; k < batch.size(); ++k) {
      const Json& result = r.body.at("results").array()[k];
      const auto* op = Text(result, "op_id");
      const auto* status = Text(result, "status");
      if (!op || *op != batch[k]->op || !status) {
        report->state = "stopped";
        report->code = "invalid_push_response";
        return false;
      }
      if (*status == "rejected") {
        // Exact bytes stay queued (capacity, conflict, unsupported...).
        const auto* code = Text(result, "code");
        report->held.push_back(code ? *code : "rejected");
        continue;
      }
      const int64_t seq = result.has("seq") ? Decimal(result.at("seq")) : -1;
      if ((*status != "accepted" && *status != "duplicate" &&
           *status != "already_deleted") ||
          seq < 0) {
        report->state = "stopped";
        report->code = "invalid_push_response";
        return false;
      }
      // A clear is resolved only by the authoritative pulled control, which
      // carries the new generation (LearnClear).
      if (batch[k]->kind == "clear")
        continue;
      receipts.push_back({*op, *status, seq});
    }
    if (!receipts.empty() && !history_.Acknowledge(receipts)) {
      report->state = "stopped";
      report->code = "acknowledge_failed";
      return false;
    }
    report->acknowledged += static_cast<int>(receipts.size());
  }
}

bool Client::Pull(Authority* authority, Report* report) {
  int64_t cursor = report->cursor;
  std::string token;
  for (;;) {
    Json request = Json::Obj({{"limit", options_.pull_limit}});
    if (token.empty())
      request["cursor"] = Json::Obj(
          {{"stream_id", authority->stream}, {"seq", std::to_string(cursor)}});
    else
      request["page_token"] = token;
    const Response r = transport_.Post("/v1/pull", Canonical(request));
    if (r.status != 200)
      return Failed(r, report);
    const Json& page = r.body;
    if (!page.has("cursor") || !page.at("cursor").is_object() ||
        !page.has("events") || !page.at("events").is_array() ||
        !page.has("has_more") || !page.at("has_more").is_bool()) {
      report->state = "stopped";
      report->code = "invalid_pull_response";
      return false;
    }
    const Json& page_cursor = page.at("cursor");
    const auto* stream = Text(page_cursor, "stream_id");
    const int64_t next =
        page_cursor.has("seq") ? Decimal(page_cursor.at("seq")) : -1;
    const bool more = page.at("has_more").boolean();
    const auto* continuation = more ? Text(page, "page_token") : nullptr;
    // A continuation must advance and be usable before this page commits.
    if (!stream || *stream != authority->stream || next < 0 || next < cursor ||
        (more && (!continuation || continuation->empty() || next <= cursor))) {
      report->state = "stopped";
      report->code = "invalid_pull_response";
      return false;
    }
    std::vector<Change> changes;
    Authority applying = *authority;
    int64_t last = -1;
    for (const auto& event : page.at("events").array()) {
      const int64_t seq = event.has("seq") ? Decimal(event.at("seq")) : -1;
      if (seq <= last || seq > next) {
        report->state = "stopped";
        report->code = "invalid_pull_response";
        return false;
      }
      last = seq;
      if (seq <= cursor)
        continue;  // Replayed page: already durably applied.
      ++report->events;
      if (!event.has("operation")) {
        const auto* kind = Text(event, "kind");
        if (kind && *kind == "redacted")
          continue;  // Later delete/clear/checkpoint supplies the absence.
        report->state = "stopped";
        report->code = "unsupported_control";
        return false;
      }
      const Json& op = event.at("operation");
      const auto* collection = Text(op, "collection");
      const auto* kind = Text(op, "kind");
      const auto* account = Text(op, "account_id");
      const auto* op_stream = Text(op, "stream_id");
      if (!collection || *collection != kCollection) {
        // Opaque-cache storage for future types is not implemented: stop
        // rather than acknowledging past it.
        report->state = "stopped";
        report->code = "unsupported_type";
        return false;
      }
      if (!kind || !account || !op_stream || *account != authority->account ||
          *op_stream != authority->stream) {
        report->state = "stopped";
        report->code = "integrity_error";
        return false;
      }
      Change change;
      if (*kind == "create" || *kind == "replace") {
        if (!event.has("expires_at") || !event.at("expires_at").is_null()) {
          report->state = "stopped";
          report->code = "policy_conflict";
          return false;
        }
        Json payload;
        try {
          payload = account_.Open(Canonical(op));
        } catch (const Error& e) {
          report->state = "stopped";
          report->code = e.what();
          return false;
        }
        const auto* entity = Text(op, "entity_id");
        const auto* device = Text(op, "device_id");
        std::optional<Record> record;
        if (entity && device && payload.is_object())
          record = history_.Decode(*entity, *device, seq, Canonical(payload));
        if (!record) {
          report->state = "stopped";
          report->code = "integrity_error";
          return false;
        }
        change.kind = Change::Kind::kVisit;
        change.record = std::move(*record);
        ++report->applied;
      } else if (*kind == "delete") {
        const auto* entity = Text(op, "entity_id");
        if (!entity || !IsEntity(*entity)) {
          report->state = "stopped";
          report->code = "integrity_error";
          return false;
        }
        // Deletes are signed too; verify before honoring the barrier.
        try {
          account_.Open(Canonical(op));
        } catch (const Error& e) {
          report->state = "stopped";
          report->code = e.what();
          return false;
        }
        change.kind = Change::Kind::kDelete;
        change.entity = *entity;
        ++report->deleted;
      } else if (*kind == "clear") {
        const int64_t from =
            event.has("old_generation") ? Decimal(event.at("old_generation"))
                                        : -1;
        const int64_t to =
            event.has("new_generation") ? Decimal(event.at("new_generation"))
                                        : -1;
        try {
          account_.Open(Canonical(op));
        } catch (const Error& e) {
          report->state = "stopped";
          report->code = e.what();
          return false;
        }
        if (from != applying.generation || to <= from) {
          report->state = "stopped";
          report->code = "generation_conflict";
          return false;
        }
        change.kind = Change::Kind::kClear;
        change.generation = to;
        applying.generation = to;
        ++report->cleared;
      } else {
        report->state = "stopped";
        report->code = "unsupported_control";
        return false;
      }
      changes.push_back(std::move(change));
    }
    if (next != cursor || !changes.empty()) {
      if (!history_.ApplyPage(*authority, changes, cursor, next)) {
        report->state = "stopped";
        report->code = "apply_failed";
        return false;
      }
      *authority = applying;
      cursor = next;
      report->cursor = cursor;
    }
    if (!more)
      break;
    token = *continuation;
  }
  // Acknowledge only what is durably applied; this also renews the lease.
  const Json ack = Json::Obj({{"cursor", Json::Obj({{"stream_id",
                                                     authority->stream},
                                                    {"seq", std::to_string(
                                                                cursor)}})}});
  const Response r = transport_.Post("/v1/ack", Canonical(ack));
  if (r.status != 200)
    return Failed(r, report);
  return true;
}

int64_t BackoffMs(int attempt, double unit, int64_t retry_after_ms) {
  int64_t ceiling = 1000;
  for (int k = 0; k < attempt && ceiling < kMaxBackoffMs; ++k)
    ceiling *= 2;
  ceiling = std::min(ceiling, kMaxBackoffMs);
  unit = std::clamp(unit, 0.0, 1.0);
  const auto jittered = static_cast<int64_t>(unit * double(ceiling));
  return std::max(jittered, retry_after_ms);
}

std::optional<Record> DecodeVisit(const std::string& entity,
                                  const std::string& device,
                                  int64_t revision,
                                  const std::string& plaintext) {
  if (plaintext.size() > 65536 || revision <= 0 || device.empty() ||
      !IsEntity(entity))
    return std::nullopt;
  Json v;
  try {
    v = Parse(plaintext);
  } catch (const Error&) {
    return std::nullopt;
  }
  if (!v.is_object())
    return std::nullopt;
  const auto* id = Text(v, "visit_id");
  const auto* navigation = Text(v, "navigation_id");
  const auto* url = Text(v, "url");
  const auto* title = Text(v, "title");
  const auto* time = Text(v, "visited_at");
  const auto* transition = Text(v, "transition");
  if (!id || !navigation || !url || !title || !time || !transition ||
      !v.has("redirect_chain") || !v.at("redirect_chain").is_array())
    return std::nullopt;
  const auto& chain = v.at("redirect_chain").array();
  if (*id != entity || !IsUuid4(*navigation) || !IsWebUrl(*url) ||
      title->size() > 4096 || !IsTimestamp(*time) || chain.empty() ||
      chain.size() > 20 ||
      (*transition != "link" && *transition != "typed" &&
       *transition != "reload" && *transition != "history" &&
       *transition != "other"))
    return std::nullopt;
  for (const auto& hop : chain)
    if (!hop.is_string() || !IsWebUrl(hop.str()))
      return std::nullopt;
  if (chain.back().str() != *url)
    return std::nullopt;
  Record r;
  r.entity = entity;
  r.navigation = *navigation;
  r.url = *url;
  r.title = *title;
  r.time = *time;
  r.transition = *transition;
  r.redirects = Canonical(v.at("redirect_chain"));
  r.payload = plaintext;
  r.device = device;
  r.revision = revision;
  return r;
}

}  // namespace surf::sync
