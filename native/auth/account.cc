#include "account.h"
#include <algorithm>
#include <regex>
#include <set>
namespace surf::auth {
namespace {
std::string Str(const Json &j, const char *k) { return j.at(k).str(); }
int64_t Num(const Json &j, const char *k) { return j.at(k).integer(); }
Json Caps() {
  return Json::Arr({"history.visit@1", "delete@1", "clear@1", "checkpoint@1",
                    "envelope.aes256gcm@1", "history.until-delete@1",
                    "history.offline-read@1"});
}
Json CleanBinding(const Json &j) {
  auto b = Json::Obj({});
  for (auto k : {"account_id", "stream_id", "root_signing", "roster_version",
                 "key_version", "generations", "head"})
    b[k] = j.at(k);
  return b;
}
Json Unsigned(Json j) {
  j.erase("signature");
  return j;
}
Json DeviceRecord(const Json &s) {
  return Json::Obj(
      {{"id", s.at("device_id")},
       {"signing", B64(Public(Unb64(Str(s, "signing_seed"), 32)))},
       {"wrapping", B64(Public(Unb64(Str(s, "wrapping_seed"), 32), true))},
       {"revoked", 0}});
}
Json Devices(Json d) {
  std::sort(d.array().begin(), d.array().end(),
            [](auto &a, auto &b) { return Str(a, "id") < Str(b, "id"); });
  std::set<std::string> ids;
  for (auto &v : d.array()) {
    Exact(v, {"id", "signing", "wrapping", "revoked"});
    Require(IsUuid(Str(v, "id")) && ids.insert(Str(v, "id")).second,
            "invalid_roster");
    Unb64(Str(v, "signing"), 32);
    Unb64(Str(v, "wrapping"), 32);
    Require(Num(v, "revoked") == 0 || Num(v, "revoked") == 1, "invalid_roster");
  }
  Require(d.array().size() <= 10, "invalid_roster");
  return d;
}
const Json &Find(const Json &d, const std::string &id) {
  for (auto &v : d.array())
    if (Str(v, "id") == id)
      return v;
  throw Error("not_enrolled");
}
std::string RecoveryAad(const Json &b, int64_t rv, int64_t kv) {
  return Canonical(Json::Obj({{"domain", "surf-recovery-wrap-v1"},
                              {"account_id", b.at("account_id")},
                              {"stream_id", b.at("stream_id")},
                              {"root_signing", b.at("root_signing")},
                              {"recovery_version", rv},
                              {"key_version", kv}}));
}
Json PairContext(const Json &c) {
  return Json::Obj({{"domain", "surf-pair-hpke-v1"},
                    {"account_id", c.at("account_id")},
                    {"stream_id", c.at("stream_id")},
                    {"device_id", c.at("device_id")},
                    {"transcript_hash", Fingerprint(c)}});
}
Bytes MacKey(const std::string &secret) {
  return Hkdf(Unb64(secret, 32), BytesOf("surf-pair-return-v1"),
              "return-receipt");
}
// AES-GCM authenticates the complete return receipt with the secret that was
// exchanged out of band. No short code and no server-provided trust anchor.
std::string ReturnSeal(const std::string &secret, const Json &receipt) {
  auto nonce = Random(12),
       ct = Encrypt(MacKey(secret), nonce, BytesOf("surf-pair-return-v1"),
                    BytesOf(Canonical(receipt)));
  nonce.insert(nonce.end(), ct.begin(), ct.end());
  return B64(nonce);
}
Json ReturnOpen(const std::string &secret, const std::string &receipt) {
  auto all = Unb64(receipt);
  Require(all.size() >= 28, "invalid_return_receipt");
  return Parse(Text(Decrypt(
      MacKey(secret), Bytes(all.begin(), all.begin() + 12),
      BytesOf("surf-pair-return-v1"), Bytes(all.begin() + 12, all.end()))));
}
bool Decimal(const std::string &s, bool positive = false) {
  if (s.empty() || s.size() > 19 || (s.size() > 1 && s[0] == '0'))
    return false;
  for (char c : s)
    if (c < '0' || c > '9')
      return false;
  return (!positive || s != "0") &&
         (s.size() < 19 || s <= "9223372036854775807");
}
void Payload(const Json &p, const Json &op) {
  Require(p.at("visit_id") == op.at("entity_id") &&
              IsUuid(Str(p, "navigation_id")),
          "invalid_payload");
  auto url = [](const std::string &u) {
    return u.size() <= 8192 &&
           (u.starts_with("https://") || u.starts_with("http://"));
  };
  Require(url(Str(p, "url")) && Str(p, "title").size() <= 4096,
          "invalid_payload");
  static const std::regex time(
      "[0-9]{4}-[0-9]{2}-[0-9]{2}T[0-9]{2}:[0-9]{2}:[0-9]{2}\\.[0-9]{3}Z");
  Require(std::regex_match(Str(p, "visited_at"), time), "invalid_payload");
  auto t = Str(p, "transition");
  Require(t == "link" || t == "typed" || t == "reload" || t == "history" ||
              t == "other",
          "invalid_payload");
  Require(p.at("redirect_chain").array().size() <= 20, "invalid_payload");
  for (auto &u : p.at("redirect_chain").array())
    Require(url(u.str()), "invalid_payload");
}
void Header(const Json &o) {
  Exact(o, {"protocol", "account_id", "stream_id", "device_id", "op_id",
            "collection", "generation", "kind", "entity_id", "schema",
            "base_seq"});
  Require(Num(o, "protocol") == 1 && IsUuid(Str(o, "account_id")) &&
              IsUuid(Str(o, "stream_id")) && IsUuid(Str(o, "device_id")) &&
              IsUuid(Str(o, "op_id")) &&
              Str(o, "collection") == "history.visit" &&
              Decimal(Str(o, "generation"), true),
          "invalid_operation");
  auto k = Str(o, "kind");
  Require(k == "create" || k == "replace" || k == "delete" || k == "clear",
          "invalid_operation");
  if (k == "clear")
    Require(o.at("entity_id").null(), "invalid_operation");
  else {
    auto e = Str(o, "entity_id");
    auto p = e.find(':');
    Require(p != std::string::npos && Decimal(e.substr(0, p), true) &&
                IsUuid(e.substr(p + 1)),
            "invalid_operation");
    if (k == "create")
      Require(e.substr(0, p) == Str(o, "generation"), "invalid_operation");
  }
  if (k == "create" || k == "replace")
    Require(Num(o, "schema") == 1 && Decimal(Str(o, "base_seq")) &&
                (k != "create" || Str(o, "base_seq") == "0"),
            "invalid_operation");
  else
    Require(o.at("schema").null() && o.at("base_seq").null(),
            "invalid_operation");
}
} // namespace
Account::Account(Vault &v, Transport &t, Json c)
    : vault_(v), transport_(t), config_(std::move(c)), s_(v.Load()) {
  if (s_.object().empty())
    s_ = Json::Obj({{"version", 1},
                    {"authority_generation", 1},
                    {"consent", false},
                    {"authenticated", false},
                    {"recovery_confirmed", false},
                    {"rotation_required", false},
                    {"sealed", Json::Object{}},
                    {"encrypted_count", 0}});
  Require(Num(s_, "version") == 1, "unsupported_vault");
}
void Account::Save() { vault_.Save(s_); }
void Account::Fence() {
  s_["authority_generation"] = Num(s_, "authority_generation") + 1;
  Save();
}
void Account::Candidate() {
  if (s_.has("device_id"))
    return;
  s_["device_id"] = Uuid();
  s_["signing_seed"] = B64(Random(32));
  s_["wrapping_seed"] = B64(Random(32));
  s_["vault_key"] = B64(Random(32));
  Save();
}
std::string Account::Device() {
  Candidate();
  return Str(s_, "device_id");
}
Json Account::Binding() const {
  Require(s_.has("binding"), "not_enrolled");
  return s_.at("binding");
}
Json Account::Snapshot() const {
  return Json::Obj({{"binding", Binding()},
                    {"devices", s_.at("devices")},
                    {"recovery_version", s_.at("recovery_version")},
                    {"rotation_required", s_.at("rotation_required")}});
}
Json Account::Keyring() const {
  return Json::Obj({{"snapshot", Snapshot()}, {"keys", s_.at("keys")}});
}
Json Account::Status() const {
  auto out = Json::Obj({{"status", "local_only"},
                        {"message", "History stays on this device."},
                        {"consent", s_.at("consent")},
                        {"authenticated", s_.at("authenticated")},
                        {"keys_ready", s_.has("keys")},
                        {"recovery_ready", s_.at("recovery_confirmed")},
                        {"authority_generation", s_.at("authority_generation")},
                        {"rotation_required", s_.at("rotation_required")}});
  if (s_.has("binding")) {
    out["binding"] = Binding();
    out["device_id"] = s_.at("device_id");
    out["devices"] = s_.at("devices");
  }
  if (s_.at("consent").boolean()) {
    out["status"] = "connecting";
    out["message"] = "History sync setup is incomplete.";
    if (s_.at("authenticated").boolean() && s_.has("keys") &&
        s_.at("recovery_confirmed").boolean()) {
      out["status"] =
          s_.at("rotation_required").boolean() ? "rotation_required" : "ready";
      out["message"] = s_.at("rotation_required").boolean()
                           ? "Rotate encryption keys before uploading history."
                           : "Account and keys are ready. History transport "
                             "determines sync progress.";
    }
  }
  if (s_.has("integrity_blocked")) {
    out["keys_ready"] = false;
    out["status"] = "verification_required";
    out["message"] = "Device authority needs verification. Use a current "
                     "approved device or recovery bundle before syncing.";
  }
  return out;
}
void Account::Credentials(const Json &t) {
  Candidate();
  ValidateConfig(config_);
  auto claims = ValidateAccessToken(
      Str(t, "access_token"), config_,
      s_.has("subject") ? Str(s_, "subject") : "",
      s_.has("binding") ? Str(Binding(), "account_id") : "");
  Require(Str(t, "token_type") == "Bearer" && !Str(t, "refresh_token").empty(),
          "invalid_token_response");
  s_["subject"] = claims.at("sub");
  s_["tokens"] = t;
  s_["claims"] = claims;
  s_["authenticated"] = true;
  s_.erase("refresh_pending");
  Fence();
}
void Account::Authorized(const std::string &scope, bool fresh) {
  Require(s_.at("authenticated").boolean() && s_.has("tokens"),
          "reauthentication_required");
  auto claims = ValidateAccessToken(
      Str(s_.at("tokens"), "access_token"), config_, Str(s_, "subject"),
      scope == "surf:sync" ? Str(Binding(), "account_id") : "",
      scope == "surf:sync" ? Str(s_, "device_id") : "");
  auto scopes = " " + Str(claims, "scope") + " ";
  Require(scopes.find(" " + scope + " ") != std::string::npos,
          "scope_required");
  if (fresh)
    Require(NowMs() / 1000 - Num(claims, "auth_time") <= 300,
            "fresh_auth_required");
}
Json Account::Call(const std::string &p, const Json &body) {
  auto r = transport_.Post(p, Str(s_.at("tokens"), "access_token"), body);
  if (r.status == 401) {
    s_["authenticated"] = false;
    Fence();
    throw Error("reauthentication_required");
  }
  if (r.status == 403) {
    s_["authenticated"] = false;
    s_["consent"] = false;
    Fence();
    throw Error("account_access_denied");
  }
  Require(r.status == 200, r.status == 409   ? "authority_conflict"
                           : r.status == 410 ? "proof_expired"
                           : r.status == 422 ? "unsupported_request"
                           : r.status == 426 ? "upgrade_required"
                           : r.status == 429 ? "rate_limited"
                                             : "service_unavailable");
  if (r.body.has("request_id")) {
    Require(IsUuid(Str(r.body, "request_id")), "invalid_response");
    r.body.erase("request_id");
  }
  return r.body;
}
void Account::CheckBinding(const Json &b) const {
  auto old = Binding();
  for (auto k : {"account_id", "stream_id", "root_signing"})
    Require(b.at(k) == old.at(k), "wrong_account_or_root");
  Require(Num(b, "roster_version") >= Num(old, "roster_version") &&
              Num(b, "key_version") >= Num(old, "key_version"),
          "authority_rollback");
}
Json Account::Bootstrap() {
  Require(s_.at("consent").boolean(), "consent_required");
  Authorized("surf:bootstrap", true);
  Candidate();
  if (s_.has("binding"))
    return Status();
  if (!s_.has("bootstrap")) {
    auto dev = DeviceRecord(s_);
    s_["provisional_recovery"] = B64(Random(32));
    s_["keys"] = Json::Obj({{"1", B64(Random(32))}});
    auto b =
        Json::Obj({{"protocol", 1},
                   {"opt_in", true},
                   {"device_id", s_.at("device_id")},
                   {"signing", dev.at("signing")},
                   {"wrapping", dev.at("wrapping")},
                   {"recovery_signing",
                    B64(Public(Unb64(Str(s_, "provisional_recovery"), 32)))},
                   {"recovery_bundle", B64(Random(64))},
                   {"nonce", Uuid()}});
    b["signature"] = SignJson(Unb64(Str(s_, "signing_seed"), 32),
                              Json::Obj({{"domain", "surf-bootstrap-v1"},
                                         {"issuer", config_.at("issuer")},
                                         {"subject", s_.at("subject")},
                                         {"body", b}}));
    s_["bootstrap"] = b;
    Save();
  }
  auto b = Call("/v1/bootstrap", s_.at("bootstrap"));
  Require(IsUuid(Str(b, "account_id")) && IsUuid(Str(b, "stream_id")) &&
              Str(b, "root_signing") == Str(DeviceRecord(s_), "signing") &&
              Num(b, "roster_version") == 1 && Num(b, "key_version") == 1,
          "invalid_bootstrap_response");
  s_["binding"] = CleanBinding(b);
  s_["devices"] = Json::Arr({DeviceRecord(s_)});
  s_["recovery_version"] = 1;
  s_.erase("provisional_recovery");
  Fence();
  return Status();
}
Json Account::Lifecycle(const std::string &path, const Json &payload) {
  Authorized("surf:sync", true);
  Require(!s_.has("pending_lifecycle"), "pending_lifecycle");
  auto b = Binding();
  auto transcript = Json::Obj({{"domain", "surf-lifecycle-v1"},
                               {"path", path},
                               {"account_id", b.at("account_id")},
                               {"stream_id", b.at("stream_id")},
                               {"roster_version", b.at("roster_version")},
                               {"payload", payload}});
  auto body =
      Json::Obj({{"roster_version", b.at("roster_version")},
                 {"payload", payload},
                 {"signature",
                  SignJson(Unb64(Str(s_, "signing_seed"), 32), transcript)}});
  s_["pending_lifecycle"] =
      Json::Obj({{"path", path}, {"body", body}, {"transcript", transcript}});
  Save();
  return RetryLifecycle();
}
Json Account::RetryLifecycle() {
  Require(s_.has("pending_lifecycle"), "no_pending_action");
  Authorized("surf:sync", true);
  auto pending = s_.at("pending_lifecycle");
  auto result = Call(Str(pending, "path"), pending.at("body"));
  CheckBinding(result);
  Require(Num(result, "roster_version") == Num(Binding(), "roster_version") + 1,
          "roster_gap");
  auto path = Str(pending, "path");
  auto payload = pending.at("body").at("payload");
  if (path == "/v1/recovery/configure") {
    s_["recovery_version"] = payload.at("recovery_version");
    s_["recovery_confirmed"] = false;
    s_["recovery_configured"] = true;
  } else if (path == "/v1/devices/revoke") {
    for (auto &d : s_["devices"].array())
      if (d.at("id") == payload.at("device_id"))
        d["revoked"] = 1;
    s_["rotation_required"] = true;
  } else if (path == "/v1/devices/approve") {
    auto c = payload.at("challenge");
    s_["devices"].array().push_back(Json::Obj({{"id", c.at("device_id")},
                                               {"signing", c.at("signing")},
                                               {"wrapping", c.at("wrapping")},
                                               {"revoked", 0}}));
  } else if (path == "/v1/keys/rotate") {
    s_["keys"] = s_.at("pending_keys");
    s_.erase("pending_keys");
    s_["rotation_required"] = false;
    s_["encrypted_count"] = 0;
  }
  s_["binding"] = CleanBinding(result);
  s_["devices"] = Devices(s_.at("devices"));
  s_["last_proof"] = pending;
  if (path == "/v1/devices/approve" && s_.has("pending_pair_ticket")) {
    auto ticket = s_.at("pending_pair_ticket");
    auto receipt = Json::Obj({{"before", s_.at("pending_pair_before")},
                              {"transcript", pending.at("transcript")},
                              {"signature", pending.at("body").at("signature")},
                              {"approver", s_.at("device_id")}});
    s_["pair_return"] = Json::Obj(
        {{"challenge_id", ticket.at("challenge").at("challenge_id")},
         {"receipt", ReturnSeal(Str(ticket, "one_use_secret"), receipt)}});
    s_.erase("pending_pair_ticket");
    s_.erase("pending_pair_before");
  }
  s_.erase("pending_lifecycle");
  Fence();
  return result;
}
std::string Account::Bundle(const Json &ring, int64_t rv,
                            const Bytes &secret) const {
  auto b = Binding();
  auto kv = Num(ring.at("snapshot").at("binding"), "key_version");
  auto aad = RecoveryAad(b, rv, kv);
  auto nonce = Random(12);
  auto cipher = Encrypt(
      Hkdf(secret, BytesOf(Str(b, "account_id")), "surf-recovery-wrap-v1"),
      nonce, BytesOf(aad), BytesOf(Canonical(ring)));
  nonce.insert(nonce.end(), cipher.begin(), cipher.end());
  return B64(nonce);
}
Json Account::Unbundle(const std::string &bundle, int64_t rv, int64_t kv,
                       const Bytes &secret) const {
  auto all = Unb64(bundle);
  Require(all.size() >= 28, "invalid_bundle");
  auto b = Binding();
  return Parse(Text(Decrypt(
      Hkdf(secret, BytesOf(Str(b, "account_id")), "surf-recovery-wrap-v1"),
      Bytes(all.begin(), all.begin() + 12), BytesOf(RecoveryAad(b, rv, kv)),
      Bytes(all.begin() + 12, all.end()))));
}
Json Account::ConfigureRecovery() {
  Authorized("surf:sync", true);
  Require(s_.has("keys"), "keys_missing");
  if (s_.has("pending_lifecycle")) {
    Require(Str(s_.at("pending_lifecycle"), "path") == "/v1/recovery/configure",
            "pending_lifecycle");
    RetryLifecycle();
  } else if (!s_.has("recovery_configured")) {
    if (!s_.has("recovery_secret")) {
      s_["recovery_secret"] = B64(Random(32));
      Save();
    }
    auto secret = Unb64(Str(s_, "recovery_secret"), 32);
    auto version = Num(s_, "recovery_version") + 1;
    auto ring = Keyring();
    ring["snapshot"]["recovery_version"] = version;
    ring["snapshot"]["binding"]["roster_version"] =
        Num(Binding(), "roster_version") + 1;
    Lifecycle("/v1/recovery/configure",
              Json::Obj({{"recovery_version", version},
                         {"signing",
                          B64(Public(Hkdf(secret,
                                          BytesOf(Str(Binding(), "account_id")),
                                          "surf-recovery-sign-v1")))},
                         {"bundle", Bundle(ring, version, secret)}}));
  }
  auto binding = Json::Obj({{"account_id", Binding().at("account_id")},
                            {"stream_id", Binding().at("stream_id")},
                            {"root_signing", Binding().at("root_signing")},
                            {"recovery_version", s_.at("recovery_version")}});
  auto code = RecoveryCode(binding, Unb64(Str(s_, "recovery_secret"), 32));
  return Json::Obj(
      {{"status", "save_recovery_code"},
       {"recovery_code", code},
       {"message", "Save this recovery code outside Surf, then enter it to "
                   "confirm. Losing all devices and this code loses access to "
                   "encrypted history."}});
}
Json Account::ConfirmRecovery(const std::string &code) {
  auto parsed = ParseRecoveryCode(code);
  Require(parsed.at("secret") == s_.at("recovery_secret") &&
              parsed.at("binding").at("account_id") ==
                  Binding().at("account_id") &&
              parsed.at("binding").at("root_signing") ==
                  Binding().at("root_signing") &&
              parsed.at("binding").at("recovery_version") ==
                  s_.at("recovery_version") &&
              s_.has("recovery_configured") && !s_.has("pending_lifecycle"),
          "recovery_code_mismatch");
  s_["recovery_confirmed"] = true;
  Fence();
  return Status();
}
Json Account::Handshake(bool accept) {
  Authorized("surf:sync");
  auto h = Call(
      "/v1/handshake",
      Json::Obj(
          {{"protocol", 1},
           {"device_id", s_.at("device_id")},
           {"read_schemas", Json::Obj({{"history.visit", Json::Arr({1})}})},
           {"write_schemas", Json::Obj({{"history.visit", Json::Arr({1})}})},
           {"capabilities", Caps()}}));
  try {
    CheckBinding(h);
    Require(Str(h, "retention_mode") == "until_delete" &&
                h.at("offline_read").boolean(),
            "policy_mismatch");
    auto devices = Devices(h.at("devices"));
    auto own = Find(devices, Str(s_, "device_id"));
    Require(Num(own, "revoked") == 0 && own == DeviceRecord(s_),
            "device_revoked_or_substituted");
    if (accept) {
      Require(Num(h, "roster_version") == Num(Binding(), "roster_version") &&
                  devices == Devices(s_.at("devices")) &&
                  h.at("key_version") == Binding().at("key_version"),
              "roster_gap");
      if (s_.has("integrity_blocked")) {
        s_.erase("integrity_blocked");
        Fence();
      }
      s_["rotation_required"] = h.at("rotation_required");
      s_["server_time"] = h.at("server_time");
      Save();
    }
  } catch (const Error &) {
    s_["integrity_blocked"] = true;
    Fence();
    throw;
  }
  return h;
}
Json Account::Challenge(const std::string &path) {
  Authorized("surf:enroll", true);
  Candidate();
  if (!s_.has("candidate_body")) {
    auto d = DeviceRecord(s_);
    auto body = Json::Obj({{"device_id", d.at("id")},
                           {"signing", d.at("signing")},
                           {"wrapping", d.at("wrapping")},
                           {"nonce", Uuid()}});
    body["signature"] =
        SignJson(Unb64(Str(s_, "signing_seed"), 32),
                 Json::Obj({{"domain", "surf-candidate-v1"},
                            {"account_id", Binding().at("account_id")},
                            {"stream_id", Binding().at("stream_id")},
                            {"body", body}}));
    s_["candidate_body"] = body;
    Save();
  }
  auto c = Call(path, s_.at("candidate_body"));
  Exact(c, {"domain", "challenge_id", "account_id", "stream_id",
            "roster_version", "recovery_version", "root_signing", "mode",
            "device_id", "signing", "wrapping", "nonce", "expires_at"});
  Require(Str(c, "domain") == "surf-enrollment-v1" && Str(c, "mode") == path &&
              IsUuid(Str(c, "challenge_id")) &&
              Num(c, "expires_at") > NowMs() &&
              Num(c, "expires_at") <= NowMs() + 600000,
          "invalid_challenge");
  for (auto k : {"account_id", "stream_id", "root_signing"})
    Require(c.at(k) == Binding().at(k), "root_substitution");
  for (auto k : {"device_id", "signing", "wrapping", "nonce"})
    Require(c.at(k) == s_.at("candidate_body").at(k), "candidate_substitution");
  s_["challenge"] = c;
  Save();
  return c;
}
Json Account::BeginPair(const Json &r) {
  Require(!s_.has("keys") && s_.at("consent").boolean(), "invalid_pair_state");
  Authorized("surf:enroll", true);
  auto anchor = r.has("anchor") ? r.at("anchor")
                                : Parse(Text(Unb64(Str(r, "anchor_code"))));
  Exact(anchor, {"account_id", "stream_id", "root_signing"});
  Require(IsUuid(Str(anchor, "account_id")) && IsUuid(Str(anchor, "stream_id")),
          "invalid_anchor");
  Unb64(Str(anchor, "root_signing"), 32);
  Require(s_.at("claims").at("account_id") == anchor.at("account_id"),
          "wrong_account");
  if (s_.has("binding"))
    for (auto k : {"account_id", "stream_id", "root_signing"})
      Require(Binding().at(k) == anchor.at(k), "root_substitution");
  else {
    anchor["roster_version"] = 1;
    anchor["key_version"] = 1;
    s_["binding"] = anchor;
    s_["devices"] = Json::Array{};
    s_["recovery_version"] = 1;
    Save();
  }
  auto c = Challenge("/v1/devices/challenge");
  if (!s_.has("pair_secret")) {
    s_["pair_secret"] = B64(Random(32));
    Save();
  }
  auto ticket =
      Json::Obj({{"challenge", c}, {"one_use_secret", s_.at("pair_secret")}});
  return Json::Obj(
      {{"status", "pair_candidate"},
       {"ticket", B64(BytesOf(Canonical(ticket)))},
       {"fingerprint", Fingerprint(ticket)},
       {"message", "Transfer this ticket directly to your approved device. "
                   "Compare the complete fingerprint on both devices."}});
}
Json Account::ApprovePair(const Json &r) {
  Handshake();
  Authorized("surf:sync", true);
  Require(s_.has("keys") && s_.at("recovery_confirmed").boolean(),
          "keys_not_ready");
  auto ticket = Parse(Text(Unb64(Str(r, "ticket"))));
  Exact(ticket, {"challenge", "one_use_secret"});
  Unb64(Str(ticket, "one_use_secret"), 32);
  Require(Str(r, "fingerprint") == Fingerprint(ticket), "fingerprint_mismatch");
  auto c = ticket.at("challenge");
  for (auto k : {"account_id", "stream_id", "root_signing"})
    Require(c.at(k) == Binding().at(k), "root_substitution");
  Require(Str(c, "mode") == "/v1/devices/challenge" &&
              Num(c, "expires_at") > NowMs() &&
              Num(c, "roster_version") == Num(Binding(), "roster_version") &&
              c.at("recovery_version") == s_.at("recovery_version"),
          "stale_challenge");
  auto context = PairContext(c);
  auto before = Snapshot();
  auto ring = Keyring();
  auto wrap = HpkeSeal(Unb64(Str(c, "wrapping"), 32), Canonical(context),
                       BytesOf(Canonical(context)), BytesOf(Canonical(ring)));
  s_["pending_pair_ticket"] = ticket;
  s_["pending_pair_before"] = before;
  Save();
  auto result =
      Lifecycle("/v1/devices/approve",
                Json::Obj({{"challenge", c}, {"wrapped_keyring", wrap}}));
  auto sealed = Str(s_.at("pair_return"), "receipt");
  (void)result;
  return Json::Obj(
      {{"status", "pair_approved"},
       {"receipt", sealed},
       {"message", "Transfer this return receipt directly to the new device to "
                   "authenticate this account root and complete pairing."}});
}
void Account::InstallSnapshot(const Json &snapshot) {
  auto b = snapshot.at("binding");
  CheckBinding(b);
  auto devices = Devices(snapshot.at("devices"));
  for (auto &[version, key] : s_.at("keys").object()) {
    (void)version;
    Unb64(key.str(), 32);
  }
  Require(Num(snapshot, "recovery_version") >= Num(s_, "recovery_version"),
          "recovery_rollback");
  s_["binding"] = CleanBinding(b);
  s_["devices"] = devices;
  s_["recovery_version"] = snapshot.at("recovery_version");
  s_["rotation_required"] = snapshot.at("rotation_required");
  s_.erase("integrity_blocked");
}
Json Account::FinishPair(const Json &r) {
  Require(s_.has("pair_secret") && s_.has("challenge") && !s_.has("keys"),
          "invalid_pair_state");
  auto receipt = ReturnOpen(Str(s_, "pair_secret"), Str(r, "receipt"));
  Exact(receipt, {"before", "transcript", "signature", "approver"});
  auto before = receipt.at("before"), transcript = receipt.at("transcript"),
       c = s_.at("challenge");
  Require(Num(c, "expires_at") > NowMs(), "proof_expired");
  CheckBinding(before.at("binding"));
  auto devices = Devices(before.at("devices"));
  auto approver = Find(devices, Str(receipt, "approver"));
  Require(Num(approver, "revoked") == 0, "revoked_approver");
  VerifyJson(Str(approver, "signing"), transcript, Str(receipt, "signature"));
  Exact(transcript, {"domain", "path", "account_id", "stream_id",
                     "roster_version", "payload"});
  Require(Str(transcript, "domain") == "surf-lifecycle-v1" &&
              Str(transcript, "path") == "/v1/devices/approve" &&
              transcript.at("account_id") == Binding().at("account_id") &&
              transcript.at("stream_id") == Binding().at("stream_id") &&
              transcript.at("roster_version") == c.at("roster_version") &&
              before.at("binding").at("roster_version") ==
                  c.at("roster_version") &&
              transcript.at("payload").at("challenge") == c,
          "transcript_mismatch");
  auto context = PairContext(c);
  auto ring =
      Parse(Text(HpkeOpen(Unb64(Str(s_, "wrapping_seed"), 32),
                          Canonical(context), BytesOf(Canonical(context)),
                          Str(transcript.at("payload"), "wrapped_keyring"))));
  Require(ring.at("snapshot") == before, "snapshot_mismatch");
  s_["keys"] = ring.at("keys");
  InstallSnapshot(before);
  s_["devices"].array().push_back(DeviceRecord(s_));
  s_["devices"] = Devices(s_.at("devices"));
  s_["binding"]["roster_version"] = Num(c, "roster_version") + 1;
  s_["recovery_confirmed"] = true;
  s_.erase("pair_secret");
  s_.erase("challenge");
  s_.erase("candidate_body");
  Fence();
  return Status();
}
Json Account::BeginRecovery(const std::string &code) {
  Require(s_.at("consent").boolean(), "consent_required");
  Authorized("surf:enroll", true);
  auto parsed = ParseRecoveryCode(code), b = parsed.at("binding");
  Exact(b, {"account_id", "stream_id", "root_signing", "recovery_version"});
  Require(s_.at("claims").at("account_id") == b.at("account_id"),
          "wrong_account");
  Require(IsUuid(Str(b, "account_id")) && IsUuid(Str(b, "stream_id")),
          "invalid_recovery_code");
  Unb64(Str(b, "root_signing"), 32);
  if (s_.has("binding")) {
    for (auto k : {"account_id", "stream_id", "root_signing"})
      Require(Binding().at(k) == b.at(k), "root_substitution");
  } else {
    b["roster_version"] = 1;
    b["key_version"] = 1;
    s_["binding"] = b;
    s_["devices"] = Json::Array{};
    s_["recovery_version"] = parsed.at("binding").at("recovery_version");
  }
  if (s_.has("recovery_secret"))
    Require(s_.at("recovery_secret") == parsed.at("secret"),
            "recovery_code_mismatch");
  s_["recovery_secret"] = parsed.at("secret");
  Save();
  auto c = Challenge("/v1/recovery/challenge");
  Require(c.at("recovery_version") ==
              parsed.at("binding").at("recovery_version"),
          "recovery_code_obsolete");
  auto seed =
      Hkdf(Unb64(Str(s_, "recovery_secret"), 32),
           BytesOf(Str(Binding(), "account_id")), "surf-recovery-sign-v1");
  if (!s_.has("recovery_enroll")) {
    s_["recovery_enroll"] = Json::Obj({{"challenge_id", c.at("challenge_id")},
                                       {"signature", SignJson(seed, c)}});
    Save();
  }
  auto response = Call("/v1/recovery/enroll", s_.at("recovery_enroll"));
  CheckBinding(response);
  s_["recovery_response"] = response;
  Save();
  return Json::Obj(
      {{"status", "recovery_enrolled"},
       {"message",
        "Candidate enrollment committed. Reauthenticate this same device, then "
        "continue recovery; do not allocate another device."},
       {"device_id", s_.at("device_id")}});
}
Json Account::ContinueRecovery() {
  Authorized("surf:sync", true);
  Require(s_.has("recovery_secret"), "recovery_code_required");
  auto h = Handshake(false);
  Require(h.at("recovery_version") == s_.at("recovery_version"),
          "recovery_code_obsolete");
  auto proof = Json::Obj({{"roster_version", h.at("roster_version")},
                          {"recovery_version", h.at("recovery_version")},
                          {"key_version", h.at("key_version")},
                          {"issued_at", h.at("server_time")},
                          {"expires_at", Num(h, "server_time") + 300000},
                          {"nonce", Uuid()}});
  auto transcript = Json::Obj({{"domain", "surf-recovery-bundle-v1"},
                               {"account_id", Binding().at("account_id")},
                               {"stream_id", Binding().at("stream_id")},
                               {"device_id", s_.at("device_id")},
                               {"body", proof}});
  auto secret = Unb64(Str(s_, "recovery_secret"), 32);
  proof["signature"] = SignJson(Unb64(Str(s_, "signing_seed"), 32), transcript);
  proof["recovery_signature"] =
      SignJson(Hkdf(secret, BytesOf(Str(Binding(), "account_id")),
                    "surf-recovery-sign-v1"),
               transcript);
  auto response = Call("/v1/recovery/bundle", proof);
  CheckBinding(response);
  Require(response.at("roster_version") == h.at("roster_version") &&
              response.at("key_version") == h.at("key_version") &&
              response.at("recovery_version") == h.at("recovery_version") &&
              response.at("device_id") == s_.at("device_id"),
          "recovery_binding_changed");
  auto ring =
      Unbundle(Str(response, "recovery_bundle"), Num(h, "recovery_version"),
               Num(h, "key_version"), secret);
  auto snap = ring.at("snapshot");
  CheckBinding(snap.at("binding"));
  auto roster = Devices(snap.at("devices"));
  auto target = Devices(h.at("devices"));
  auto version = Num(snap.at("binding"), "roster_version");
  // A bundle may predate this candidate's own signed recovery enrollment by one
  // version. Other missing transitions require a newer trusted peer/code
  // bundle.
  if (version + 1 == Num(h, "roster_version") && s_.has("challenge") &&
      Str(s_.at("challenge"), "mode") == "/v1/recovery/challenge" &&
      Num(s_.at("challenge"), "roster_version") == version) {
    roster.array().push_back(DeviceRecord(s_));
    roster = Devices(roster);
    version++;
  }
  Require(version == Num(h, "roster_version") && roster == target &&
              snap.at("binding").at("key_version") == h.at("key_version"),
          "roster_gap");
  s_["keys"] = ring.at("keys");
  snap["devices"] = roster;
  snap["binding"] = h;
  InstallSnapshot(snap);
  s_["rotation_required"] = h.at("rotation_required");
  s_["recovery_confirmed"] = true;
  s_.erase("candidate_body");
  s_.erase("recovery_enroll");
  s_.erase("recovery_response");
  s_.erase("challenge");
  Fence();
  return Status();
}
Json Account::Revoke(const std::string &id) {
  Handshake();
  Require(IsUuid(id) && id != Str(s_, "device_id"), "invalid_revoke_target");
  Find(s_.at("devices"), id);
  Lifecycle("/v1/devices/revoke", Json::Obj({{"device_id", id}}));
  return Status();
}
Json Account::Rotate() {
  Handshake();
  Authorized("surf:sync", true);
  Require(s_.has("recovery_secret") && s_.at("recovery_confirmed").boolean(),
          "recovery_code_required");
  auto next = Num(Binding(), "key_version") + 1;
  Require(next <= 2147483647, "key_version_exhausted");
  auto ring = Keyring();
  ring["keys"][std::to_string(next)] = B64(Random(32));
  ring["snapshot"]["rotation_required"] = false;
  ring["snapshot"]["binding"]["key_version"] = next;
  ring["snapshot"]["binding"]["roster_version"] =
      Num(Binding(), "roster_version") + 1;
  auto wraps = Json::Obj({});
  for (auto &d : s_.at("devices").array())
    if (!Num(d, "revoked")) {
      auto context =
          Json::Obj({{"domain", "surf-rotation-hpke-v1"},
                     {"account_id", Binding().at("account_id")},
                     {"stream_id", Binding().at("stream_id")},
                     {"device_id", d.at("id")},
                     {"roster_version", Binding().at("roster_version")},
                     {"key_version", next}});
      wraps[Str(d, "id")] =
          HpkeSeal(Unb64(Str(d, "wrapping"), 32), Canonical(context),
                   BytesOf(Canonical(context)), BytesOf(Canonical(ring)));
    }
  s_["pending_keys"] = ring.at("keys");
  Save();
  Lifecycle("/v1/keys/rotate",
            Json::Obj({{"key_version", next},
                       {"wraps", wraps},
                       {"recovery_bundle",
                        Bundle(ring, Num(s_, "recovery_version"),
                               Unb64(Str(s_, "recovery_secret"), 32))}}));
  return Status();
}
Json Account::Seal(const Json &r) {
  Require(s_.at("consent").boolean() && s_.at("authenticated").boolean() &&
              s_.has("keys") && s_.at("recovery_confirmed").boolean() &&
              !s_.has("integrity_blocked"),
          "signing_disabled");
  Require(r.at("authority_generation") == s_.at("authority_generation"),
          "stale_authority");
  auto op = r.at("header");
  Header(op);
  for (auto k : {"account_id", "stream_id"})
    Require(op.at(k) == Binding().at(k), "wrong_account");
  Require(op.at("device_id") == s_.at("device_id") &&
              op.at("generation") ==
                  Binding().at("generations").at("history.visit"),
          "stale_generation");
  auto id = Str(op, "op_id"), digest = Fingerprint(r);
  auto &sealed = s_["sealed"];
  if (sealed.has(id)) {
    Require(Str(sealed.at(id), "intent_hash") == digest, "op_id_conflict");
    return sealed.at(id).at("result");
  }
  Require(sealed.object().size() < 128, "seal_journal_full");
  auto kind = Str(op, "kind");
  if (kind == "create" || kind == "replace") {
    Require(!s_.at("rotation_required").boolean() &&
                Num(s_, "encrypted_count") < 1000000,
            "rotation_required");
    Payload(r.at("payload"), op);
    auto version = Num(Binding(), "key_version");
    auto key = Unb64(s_.at("keys").at(std::to_string(version)).str(), 32);
    key = Hkdf(key, BytesOf(Str(op, "account_id")),
               "surf-sync-v1/history.visit/" + std::to_string(version) + "/" +
                   id);
    auto aad = op;
    aad["suite"] = "A256GCM";
    aad["key_version"] = version;
    auto nonce = Random(12);
    op["envelope"] = Json::Obj(
        {{"suite", "A256GCM"},
         {"key_version", version},
         {"nonce", B64(nonce)},
         {"ciphertext", B64(Encrypt(key, nonce, BytesOf(Canonical(aad)),
                                    BytesOf(Canonical(r.at("payload")))))}});
    s_["encrypted_count"] = Num(s_, "encrypted_count") + 1;
  } else {
    Require(r.at("payload").null(), "invalid_control");
    op["envelope"] = nullptr;
  }
  op["signature"] = SignJson(Unb64(Str(s_, "signing_seed"), 32), op);
  auto bytes = Canonical(op);
  Require(bytes.size() <= 65536, "operation_too_large");
  auto result =
      Json::Obj({{"authority_generation", s_.at("authority_generation")},
                 {"op_id", id},
                 {"operation_bytes", bytes}});
  sealed[id] = Json::Obj({{"intent_hash", digest}, {"result", result}});
  Save();
  return result;
}
Json Account::Open(const Json &r) {
  auto op = Parse(Str(r, "operation_bytes"));
  auto sig = Str(op, "signature");
  auto unsigned_op = Unsigned(op), header = unsigned_op;
  header.erase("envelope");
  Header(header);
  for (auto k : {"account_id", "stream_id"})
    Require(op.at(k) == Binding().at(k), "wrong_account");
  auto signer = Find(s_.at("devices"), Str(op, "device_id"));
  VerifyJson(Str(signer, "signing"), unsigned_op, sig);
  bool data = Str(op, "kind") == "create" || Str(op, "kind") == "replace";
  Require(data != op.at("envelope").null(), "invalid_operation");
  if (op.at("envelope").null())
    return Json::Obj({{"header", header}, {"payload", nullptr}});
  auto e = op.at("envelope");
  Exact(e, {"suite", "key_version", "nonce", "ciphertext"});
  Require(Str(e, "suite") == "A256GCM", "unsupported_suite");
  auto key =
      Unb64(s_.at("keys").at(std::to_string(Num(e, "key_version"))).str(), 32);
  key =
      Hkdf(key, BytesOf(Str(op, "account_id")),
           "surf-sync-v1/history.visit/" +
               std::to_string(Num(e, "key_version")) + "/" + Str(op, "op_id"));
  auto aad = header;
  aad["suite"] = e.at("suite");
  aad["key_version"] = e.at("key_version");
  auto payload = Parse(
      Text(Decrypt(key, Unb64(Str(e, "nonce"), 12), BytesOf(Canonical(aad)),
                   Unb64(Str(e, "ciphertext")))));
  Payload(payload, header);
  return Json::Obj({{"header", header}, {"payload", payload}});
}
Json Account::TrustReconnect(const Json &r) {
  const auto action = Str(r, "action");
  if (action == "trust_request") {
    Require(s_.has("binding") && s_.has("keys"), "not_enrolled");
    auto b = Binding();
    auto ticket = Json::Obj({{"domain", "surf-trust-reconnect-v1"},
                             {"account_id", b.at("account_id")},
                             {"stream_id", b.at("stream_id")},
                             {"root_signing", b.at("root_signing")},
                             {"device", DeviceRecord(s_)},
                             {"nonce", Uuid()},
                             {"expires_at", NowMs() + 600000},
                             {"one_use_secret", B64(Random(32))}});
    s_["trust_ticket"] = ticket;
    Save();
    return Json::Obj(
        {{"ticket", B64(BytesOf(Canonical(ticket)))},
         {"fingerprint", Fingerprint(ticket)},
         {"message", "Transfer this reconnect ticket to a current approved "
                     "device. Compare the complete fingerprint."}});
  }
  if (action == "approve_trust") {
    Handshake();
    Authorized("surf:sync", true);
    auto ticket = Parse(Text(Unb64(Str(r, "ticket"))));
    Exact(ticket, {"domain", "account_id", "stream_id", "root_signing",
                   "device", "nonce", "expires_at", "one_use_secret"});
    Require(Str(ticket, "domain") == "surf-trust-reconnect-v1" &&
                Num(ticket, "expires_at") > NowMs() &&
                Num(ticket, "expires_at") <= NowMs() + 600000 &&
                Str(r, "fingerprint") == Fingerprint(ticket),
            "invalid_trust_ticket");
    for (auto k : {"account_id", "stream_id", "root_signing"})
      Require(ticket.at(k) == Binding().at(k), "wrong_account_or_root");
    auto device = ticket.at("device");
    Require(device == Find(s_.at("devices"), Str(device, "id")) &&
                Num(device, "revoked") == 0,
            "device_revoked_or_substituted");
    auto context = "surf-trust-reconnect-v1/" + Fingerprint(ticket);
    auto proof = Json::Obj(
        {{"domain", "surf-trust-reconnect-v1"},
         {"request_hash", Fingerprint(ticket)},
         {"snapshot", Snapshot()},
         {"approver", s_.at("device_id")},
         {"wrapped_keyring",
          HpkeSeal(Unb64(Str(device, "wrapping"), 32), context,
                   BytesOf(context), BytesOf(Canonical(Keyring())))}});
    proof["signature"] = SignJson(Unb64(Str(s_, "signing_seed"), 32), proof);
    return Json::Obj(
        {{"receipt", ReturnSeal(Str(ticket, "one_use_secret"), proof)},
         {"message", "Return this authenticated reconnect receipt directly to "
                     "the requesting device."}});
  }
  Require(action == "finish_trust" && s_.has("trust_ticket"),
          "no_trust_request");
  auto ticket = s_.at("trust_ticket");
  Require(Num(ticket, "expires_at") > NowMs(), "proof_expired");
  auto proof = ReturnOpen(Str(ticket, "one_use_secret"), Str(r, "receipt"));
  Exact(proof, {"domain", "request_hash", "snapshot", "approver",
                "wrapped_keyring", "signature"});
  Require(Str(proof, "domain") == "surf-trust-reconnect-v1" &&
              Str(proof, "request_hash") == Fingerprint(ticket),
          "transcript_mismatch");
  auto snapshot = proof.at("snapshot");
  CheckBinding(snapshot.at("binding"));
  auto devices = Devices(snapshot.at("devices"));
  Require(Find(devices, Str(s_, "device_id")) == DeviceRecord(s_),
          "device_revoked_or_substituted");
  auto signer = Find(devices, Str(proof, "approver"));
  Require(Num(signer, "revoked") == 0, "revoked_approver");
  VerifyJson(Str(signer, "signing"), Unsigned(proof), Str(proof, "signature"));
  auto context = "surf-trust-reconnect-v1/" + Fingerprint(ticket);
  auto ring =
      Parse(Text(HpkeOpen(Unb64(Str(s_, "wrapping_seed"), 32), context,
                          BytesOf(context), Str(proof, "wrapped_keyring"))));
  Require(ring.at("snapshot") == snapshot, "snapshot_mismatch");
  for (const auto &[version, key] : s_.at("keys").object())
    Require(ring.at("keys").has(version) && ring.at("keys").at(version) == key,
            "historical_key_mismatch");
  s_["keys"] = ring.at("keys");
  InstallSnapshot(snapshot);
  s_.erase("trust_ticket");
  Fence();
  return Status();
}
// History transport for the browser's sync client. Four fixed actions map to
// fixed routes; the endpoint and bearer token never leave the helper. Every
// check below runs before any network I/O, then the request goes through
// Call(), so 401/403 fencing and the status codes stay shared with lifecycle.
Json Account::Sync(const std::string &action, const Json &r) {
  Require(s_.has("binding") && s_.has("device_id"), "not_enrolled");
  Require(s_.at("consent").boolean() && s_.at("authenticated").boolean() &&
              s_.has("keys") && s_.at("recovery_confirmed").boolean() &&
              !s_.has("integrity_blocked"),
          "sync_unavailable");
  Require(r.has("authority_generation") &&
              r.at("authority_generation") == s_.at("authority_generation"),
          "stale_authority");
  auto cursor = [&](const Json &c) {
    Exact(c, {"stream_id", "seq"});
    Require(c.at("stream_id") == Binding().at("stream_id"), "wrong_account");
    Require(Decimal(Str(c, "seq")), "invalid_request");
  };
  std::string path;
  Json body;
  if (action == "sync_handshake") {
    Exact(r, {"action", "authority_generation"});
  } else if (action == "sync_push") {
    Exact(r, {"action", "authority_generation", "operations"});
    const auto &bytes = r.at("operations").array();
    Require(!bytes.empty() && bytes.size() <= 100, "invalid_request");
    auto own = Find(s_.at("devices"), Str(s_, "device_id"));
    Json::Array ops;
    for (const auto &b : bytes) {
      // Only exact canonical operations this device signed for this stream.
      auto op = Parse(b.str());
      Require(Canonical(op) == b.str(), "invalid_operation");
      auto header = Unsigned(op);
      header.erase("envelope");
      Header(header);
      for (auto k : {"account_id", "stream_id"})
        Require(op.at(k) == Binding().at(k), "wrong_account");
      Require(op.at("device_id") == s_.at("device_id"), "wrong_device");
      VerifyJson(Str(own, "signing"), Unsigned(op), Str(op, "signature"));
      ops.push_back(std::move(op));
    }
    path = "/v1/push";
    body = Json::Obj({{"operations", Json(std::move(ops))}, {"protocol", 1}});
  } else if (action == "sync_pull") {
    Exact(r, {"action", "authority_generation", "request"});
    const auto &q = r.at("request");
    // Backend ef4a22f accepts 1..500; anything else would become a 400.
    Require(q.has("limit") && q.at("limit").integer() >= 1 &&
                q.at("limit").integer() <= 500,
            "invalid_request");
    if (q.has("cursor")) {
      Exact(q, {"limit", "cursor"});
      cursor(q.at("cursor"));
    } else {
      Exact(q, {"limit", "page_token"});
      Require(!Str(q, "page_token").empty() &&
                  Str(q, "page_token").size() <= 4096,
              "invalid_request");
    }
    path = "/v1/pull";
    body = q;
  } else {
    Exact(r, {"action", "authority_generation", "cursor"});
    cursor(r.at("cursor"));
    path = "/v1/ack";
    body = Json::Obj({{"cursor", r.at("cursor")}});
  }
  Authorized("surf:sync");
  // The verified handshake checks binding, policy and roster, and fences on
  // any mismatch.
  if (path.empty())
    return Handshake();
  return Call(path, body);
}
Json Account::Dispatch(const Json &r) {
  auto action = Str(r, "action");
  if (action == "trust_request" || action == "approve_trust" ||
      action == "finish_trust")
    return TrustReconnect(r);
  if (action == "status")
    return Status();
  if (action == "enable") {
    s_["consent"] = true;
    Fence();
    return Status();
  }
  if (action == "disable") {
    s_["consent"] = false;
    Fence();
    return Status();
  }
  if (action == "sign_out") {
    s_["consent"] = false;
    s_["authenticated"] = false;
    s_.erase("tokens");
    s_.erase("claims");
    Fence();
    return Status();
  }
  if (action == "bootstrap")
    return Bootstrap();
  if (action == "configure_recovery")
    return ConfigureRecovery();
  if (action == "confirm_recovery")
    return ConfirmRecovery(Str(r, "code"));
  if (action == "handshake") {
    Handshake();
    return Status();
  }
  if (action == "retry_lifecycle") {
    RetryLifecycle();
    return Status();
  }
  if (action == "pair_anchor") {
    auto b = Binding();
    auto anchor = Json::Obj({{"account_id", b.at("account_id")},
                             {"stream_id", b.at("stream_id")},
                             {"root_signing", b.at("root_signing")}});
    return Json::Obj({{"anchor", anchor},
                      {"anchor_code", B64(BytesOf(Canonical(anchor)))},
                      {"message", "Transfer this account code to the new "
                                  "device, then start pairing there."}});
  }
  if (action == "begin_pair")
    return BeginPair(r);
  if (action == "approve_pair")
    return ApprovePair(r);
  if (action == "finish_pair")
    return FinishPair(r);
  if (action == "pair_return") {
    Require(s_.has("pair_return"), "no_pair_receipt");
    return s_.at("pair_return");
  }
  if (action == "begin_recovery")
    return BeginRecovery(Str(r, "code"));
  if (action == "continue_recovery")
    return ContinueRecovery();
  if (action == "revoke_device")
    return Revoke(Str(r, "device_id"));
  if (action == "rotate_keys")
    return Rotate();
  if (action == "sync_handshake" || action == "sync_push" ||
      action == "sync_pull" || action == "sync_ack")
    return Sync(action, r);
  if (action == "seal_history")
    return Seal(r);
  if (action == "open_history")
    return Open(r);
  if (action == "seal_committed") {
    auto id = Str(r, "op_id");
    Require(s_.at("sealed").has(id) &&
                s_.at("sealed").at(id).at("result").at("operation_bytes") ==
                    r.at("operation_bytes"),
            "seal_commit_mismatch");
    s_["sealed"].erase(id);
    Save();
    return Json::Obj({{"status", "committed"}});
  }
  if (action == "refresh") {
    Require(s_.has("tokens") && !s_.has("refresh_pending"),
            "reauthentication_required");
    auto old = s_.at("claims");
    auto refresh = Str(s_.at("tokens"), "refresh_token");
    s_["refresh_pending"] = true;
    Save();
    auto tokens = Refresh(config_, refresh);
    auto claims = ValidateAccessToken(
        Str(tokens, "access_token"), config_, Str(s_, "subject"),
        s_.has("binding") ? Str(Binding(), "account_id") : "",
        s_.has("binding") ? Str(s_, "device_id") : "");
    Require(claims.at("auth_time") == old.at("auth_time"),
            "refresh_auth_time_changed");
    Credentials(tokens);
    s_.erase("refresh_pending");
    Save();
    return Status();
  }
  throw Error("unsupported_action");
}
} // namespace surf::auth
