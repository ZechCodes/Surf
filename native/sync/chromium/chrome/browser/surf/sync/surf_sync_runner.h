// Copyright 2026 Surf. SPDX-License-Identifier: BSD-3-Clause
#ifndef CHROME_BROWSER_SURF_SYNC_SURF_SYNC_RUNNER_H_
#define CHROME_BROWSER_SURF_SYNC_SURF_SYNC_RUNNER_H_

// The one boundary between Chromium code (built without C++ exceptions) and
// the portable sync client in //surf/native/sync (which reports malformed
// input by exception). Only standard types cross it; nothing here throws.

#include <cstdint>
#include <functional>
#include <string>

namespace history {
class HistoryBackend;
class HistoryDatabase;
}  // namespace history

namespace surf::sync_runner {

struct HelperReply {
  bool ok = false;
  std::string result_json;  // ok: the helper's `result` value, as JSON.
  std::string error;        // !ok: the helper's fixed error code.
};
// Sends one fixed helper action (JSON object) and blocks the calling worker
// until it is answered. A dropped request must answer !ok.
using CallHelper = std::function<HelperReply(const std::string& request_json)>;

using HistoryWork =
    std::function<void(::history::HistoryBackend&, ::history::HistoryDatabase&)>;
// Runs `work` on the HistoryBackend sequence and blocks until it has run
// (true) or can no longer run (false: history unavailable or shutting down).
using OnHistory = std::function<bool(const HistoryWork& work)>;
// The caller's account-action epoch check: true while no account action that
// invalidates this round or bind has started since it was requested. Called
// on the History sequence inside the SetAuthority commit hop, so it must be
// thread-safe (atomic reads). A null Current is always current.
using Current = std::function<bool()>;

struct Round {
  std::string state;  // Client report state: synced, held, offline, retry,
                      // stopped, suspended, disabled, not_enrolled.
  std::string code;   // Stable code, never content.
  int64_t retry_after_ms = -1;
  std::string report_json;  // Counts only; never URLs, titles or tokens.
  // Token renewal (#9 contract): "" not needed, "ok" renewed and the round
  // re-run from a fresh status, "failed" the helper refused (code is the
  // helper's error; sync stays stopped until a fresh sign-in), "deferred"
  // not sent because the network was not known to be online, "spent" not
  // sent because an earlier attempt failed.
  std::string refresh;
};

// One Client::Sync round. Must run on a worker that may block; every History
// port call is made through `on_history`, every helper action through `call`.
//
// When the round stops with `invalid_token` (it reached the handshake, so the
// profile was enrolled, ready and bound this round) and `refresh` is set,
// `refresh` is called once to send the helper's argument-free `refresh`
// action. The caller decides at that moment whether to send it: it answers
// !ok with "refresh_deferred" (network not known online) or "refresh_spent"
// (an earlier attempt failed) without sending anything. On success the round
// is re-run once from a fresh status (new authority generation and fence,
// validated handshake before any transport); a begun seal keeps its original
// fence. On a helper failure the round stays stopped with the helper's code.
// invalid_token is not proof of expiry: this is one bounded attempt to renew.
//
// Every SetAuthority (here and in Bind) first checks `current` on the History
// sequence; a stale epoch refuses the commit, so a round or bind that read its
// status before an account action began can never re-enable capture.
Round RunRound(const CallHelper& call,
               const OnHistory& on_history,
               const Current& current,
               const std::function<HelperReply()>& refresh);

// Binds the profile's history to the helper's current verified authority
// without any network call: the local prefix of a round (helper `status`,
// History generation, SetAuthority, Refence). Once it returns ok, every visit
// committed on the History sequence is captured for sync; earlier `local`
// rows are untouched. Any failure leaves capture disabled (Suspend or a
// disabled authority), so no stale authority stays enabled.
//
// `expected` is the identity the caller's helper reply announced. A fresh
// helper `status` is read here and must be ready and match it exactly
// (account, stream, device and authority generation); otherwise the bind
// fails with `authority_changed` and nothing is bound, so a delayed
// completion for one account can never report another as ready.
//
// The commit is ordered against account actions by `current`, checked on the
// History sequence immediately before SetAuthority commits: false refuses it
// (`account_changed`, capture suspended). The caller invalidates `current`
// and then posts a capture Suspend to the History sequence when an action
// starts, so a commit that passed the check is always followed by that
// Suspend; the caller re-checks its epoch before reporting the bind ready.
// After the commit the helper `status` is read again as an extra check (must
// still be ready and match). Every failure after the commit suspends capture.
struct ExpectedAuthority {
  std::string account;  // binding.account_id
  std::string stream;   // binding.stream_id
  std::string device;   // device_id
  int64_t authority_generation = 0;  // 1..2^53-1
};
struct Bound {
  bool ok = false;
  std::string code;  // ok: empty. Otherwise a stable code, never content.
};
Bound Bind(const CallHelper& call,
           const OnHistory& on_history,
           const ExpectedAuthority& expected,
           const Current& current);

// History-sequence work that suspends capture through the #7 store (the same
// Suspend a failed round or bind performs).
HistoryWork SuspendCaptureWork();

// The client's jittered backoff (unit in [0,1]).
int64_t Backoff(int attempt, double unit, int64_t retry_after_ms);

// UI-sequence bookkeeping for a token renewal deferred at dispatch because no
// connection was known. Header-only and standard-only so the callback
// orderings are tested deterministically outside the browser
// (native/sync/chromium_tests/renewal_deferral_test.cc).
class RenewalDeferral {
 public:
  // Called by the dispatch check itself, in the same UI task that found no
  // known connection, so a known-online notification that arrives before the
  // round reports completion already sees the deferral.
  void Deferred() { pending_ = true; }

  // A known-online connection notification. True: a round must run (after
  // the one in flight, if any) so the deferred renewal can be sent.
  bool OnOnline() const { return pending_; }

  // The round reported; `deferred` says its renewal was deferred. True when
  // it must re-run promptly because a connection is already known, whether
  // or not that connection's notification was seen.
  bool RoundDone(bool deferred, bool online_now) {
    pending_ = deferred;
    return deferred && online_now;
  }

  bool pending() const { return pending_; }

 private:
  bool pending_ = false;
};

}  // namespace surf::sync_runner

#endif  // CHROME_BROWSER_SURF_SYNC_SURF_SYNC_RUNNER_H_
