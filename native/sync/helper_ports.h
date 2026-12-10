#ifndef SURF_NATIVE_SYNC_HELPER_PORTS_H_
#define SURF_NATIVE_SYNC_HELPER_PORTS_H_

#include <cstdint>
#include <cstddef>
#include <string>
#include <vector>

#include "native/sync/client.h"

namespace surf::sync {

// Realizes both Account and Transport with the #9 helper. Backend requests
// use the helper's four fixed actions (sync_handshake, sync_push, sync_pull,
// sync_ack); the endpoint and bearer token never leave the helper. Each
// request carries the authority generation from this round's Status(), so a
// helper that fenced or paused since then refuses before any network I/O.
//
// Helper error codes map back to the HTTP outcomes Client expects:
// network_unavailable -> 0 (offline), rate_limited -> 429 and
// service_unavailable -> 503 (retry), reauthentication_required -> 401,
// account_access_denied -> 403, authority_conflict -> 409, proof_expired ->
// 410 (resync_required), unsupported_request -> 422, upgrade_required -> 426.
// Any other refusal (stale_authority, sync_unavailable, not_enrolled, ...)
// stops the round with that code and status 412. Retry-After is not carried
// by the helper; Client falls back to BackoffMs. A push whose helper request
// would exceed the 1 MiB IPC cap is split into several sync_push requests.
class HelperPorts final : public Account, public Transport {
 public:
  explicit HelperPorts(HelperAccount::Call call);

  AccountStatus Status() override;
  std::string Seal(int64_t authority_generation,
                   const Json& header,
                   const Json& payload) override;
  void SealCommitted(const std::string& op,
                     const std::string& operation_bytes) override;
  Json Open(const std::string& operation_bytes) override;

  Response Post(const std::string& path, const std::string& body) override;

  // The helper IPC request cap (native/auth main.cc and the browser's
  // SurfAccountClient both refuse more than 1 MiB), less headroom for
  // encoder differences such as JSONWriter's escaping.
  static constexpr size_t kHelperIpcCap = 1048576;
  static constexpr size_t kMaxHelperRequest = kHelperIpcCap - 4096;
  // Helper sync_push requests sent so far (for tests and diagnostics).
  int push_requests() const { return chunks_; }

 private:
  Response Request(Json request);
  Response Push(const std::vector<std::string>& ops);
  size_t PushRequestSize(const std::vector<std::string>& ops,
                         size_t begin,
                         size_t end) const;

  HelperAccount::Call call_;
  HelperAccount account_;
  bool bound_ = false;
  int64_t generation_ = 0;
  int chunks_ = 0;
};

// Maps one helper error code to the Response Client expects (see above).
Response HelperFailure(const std::string& code);

}  // namespace surf::sync

#endif  // SURF_NATIVE_SYNC_HELPER_PORTS_H_
