// Copyright 2026 Surf. SPDX-License-Identifier: BSD-3-Clause
// Desktop history push/pull client (task #37 under #10).
//
// Portable C++20: no browser, OS, network-library or key-store dependency.
// The client owns only orchestration and protocol checks. Three ports carry
// everything else:
//   History   - the #7 history Store, run on the history DB sequence.
//   Account   - the #9 account helper (seal/open; keys never leave it).
//   Transport - authorized JSON POSTs to the sync backend (protocol v1).
// Linux and macOS share this code; only the port realizations differ.
#ifndef SURF_NATIVE_SYNC_CLIENT_H_
#define SURF_NATIVE_SYNC_CLIENT_H_

#include <cstdint>
#include <functional>
#include <optional>
#include <string>
#include <vector>

#include "native/sync/json.h"

namespace surf::sync {

// Mirrors surf::history::Authority. `fence` is the decimal account-helper
// authority generation; `generation` is the history collection generation.
struct Authority {
  std::string account, stream, device, fence;
  int64_t generation = 1;
  bool enabled = false;
};
// Mirrors surf::history::Intent (one durable outbox entry).
struct Intent {
  std::string op, kind, entity, generation, payload, base_seq;
  std::string account, stream, device, fence, wire;
};
// Mirrors surf::history::Record (one verified, decoded visit).
struct Record {
  std::string entity, navigation, url, title, time, transition, redirects;
  std::string payload;
  std::string device;
  int64_t revision = 0;
};
struct Receipt {
  std::string op, status;
  int64_t seq = 0;
};
// One verified remote event, ready to apply.
struct Change {
  enum class Kind { kVisit, kDelete, kClear } kind = Kind::kVisit;
  Record record;           // kVisit
  std::string entity;      // kDelete
  int64_t generation = 0;  // kClear: the authoritative new generation
};

class History {
 public:
  virtual ~History() = default;
  virtual bool Generation(int64_t* generation) = 0;
  virtual bool Cursor(int64_t* cursor) = 0;
  virtual bool SetAuthority(const Authority& authority) = 0;
  // Moves still-unsealed intents of the SAME account/stream/device/history
  // generation to the current fence. Other bindings and sealed bytes are
  // never touched.
  virtual bool Refence(const Authority& authority) = 0;
  virtual bool Pending(std::vector<Intent>* intents) = 0;
  // Durable commit of the helper's exact bytes for an unchanged intent.
  virtual bool Seal(const Intent& intent, const std::string& wire) = 0;
  virtual bool Uploadable(std::vector<Intent>* intents) = 0;
  // All receipts of one push response in ONE durable transaction.
  virtual bool Acknowledge(const std::vector<Receipt>& receipts) = 0;
  // Changes plus cursor CAS (expected -> next) in ONE durable transaction.
  // False rolls the whole page back.
  virtual bool ApplyPage(const Authority& authority,
                         const std::vector<Change>& changes,
                         int64_t expected,
                         int64_t next) = 0;
  // Validates a verified history.visit@1 plaintext. Production may route this
  // to #7's DecodeVerifiedRecord; DecodeVisit below is the portable default.
  virtual std::optional<Record> Decode(const std::string& entity,
                                       const std::string& device,
                                       int64_t revision,
                                       const std::string& plaintext) = 0;
};

struct AccountStatus {
  bool enrolled = false;  // A binding exists.
  bool ready = false;     // Consent, authentication, keys and recovery ready.
  std::string state;      // Helper status string, for display only.
  std::string account, stream, device;
  int64_t authority_generation = 0;
};

// Throws Error(code) with the helper's fixed error code on refusal.
class Account {
 public:
  virtual ~Account() = default;
  virtual AccountStatus Status() = 0;
  virtual std::string Seal(int64_t authority_generation,
                           const Json& header,
                           const Json& payload) = 0;
  virtual void SealCommitted(const std::string& op,
                             const std::string& operation_bytes) = 0;
  // Verifies signer, header and AEAD; returns the payload (null: control).
  virtual Json Open(const std::string& operation_bytes) = 0;
};

// Realizes Account with the #9 helper's JSON request/reply actions. `call`
// sends one request (e.g. surf::RequestAccountAction from the history DB
// sequence) and returns the reply's `result`, throwing Error(code) on an
// `error` reply.
class HelperAccount final : public Account {
 public:
  using Call = std::function<Json(const Json& request)>;
  explicit HelperAccount(Call call) : call_(std::move(call)) {}
  AccountStatus Status() override;
  std::string Seal(int64_t authority_generation,
                   const Json& header,
                   const Json& payload) override;
  void SealCommitted(const std::string& op,
                     const std::string& operation_bytes) override;
  Json Open(const std::string& operation_bytes) override;

 private:
  Call call_;
};

struct Response {
  int status = 0;  // 0: network unavailable (no HTTP response).
  Json body;
  int64_t retry_after_ms = -1;
};
// Authorized POST of an exact JSON body. The realization owns credentials;
// the client never sees a token.
class Transport {
 public:
  virtual ~Transport() = default;
  virtual Response Post(const std::string& path, const std::string& body) = 0;
};

struct Report {
  // synced | offline | retry | disabled | not_enrolled | stopped
  std::string state;
  std::string code;  // Stable stop/retry code, never content.
  int sealed = 0;
  int acknowledged = 0;
  std::vector<std::string> held;  // Per-operation rejection codes kept queued.
  int events = 0;                 // Events scanned past the durable cursor.
  int applied = 0, deleted = 0, cleared = 0;
  int64_t cursor = 0;
  int64_t retry_after_ms = -1;
  Json ToJson() const;
};

class Client {
 public:
  struct Options {
    int pull_limit = 100;
  };
  Client(History& history, Account& account, Transport& transport)
      : Client(history, account, transport, Options()) {}
  Client(History& history,
         Account& account,
         Transport& transport,
         Options options)
      : history_(history),
        account_(account),
        transport_(transport),
        options_(options) {}
  // One round: bind authority, seal queued intents (works offline), then
  // handshake, push, pull/apply and acknowledge when the backend is reachable.
  Report Sync();

 private:
  bool SealPending(const Authority& authority, Report* report);
  bool Handshake(const Authority& authority, Report* report);
  bool Push(Report* report);
  bool Pull(Authority* authority, Report* report);
  bool Failed(const Response& response, Report* report);
  History& history_;
  Account& account_;
  Transport& transport_;
  Options options_;
};

// Exponential backoff with full jitter, capped at five minutes (protocol §4).
// `unit` is a uniform random sample in [0,1); Retry-After wins when longer.
int64_t BackoffMs(int attempt, double unit, int64_t retry_after_ms);

// Portable history.visit@1 validation for verified plaintext.
std::optional<Record> DecodeVisit(const std::string& entity,
                                  const std::string& device,
                                  int64_t revision,
                                  const std::string& plaintext);

}  // namespace surf::sync

#endif  // SURF_NATIVE_SYNC_CLIENT_H_
