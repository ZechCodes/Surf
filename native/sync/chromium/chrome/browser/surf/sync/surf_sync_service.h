// Copyright 2026 Surf. SPDX-License-Identifier: BSD-3-Clause
#ifndef CHROME_BROWSER_SURF_SYNC_SURF_SYNC_SERVICE_H_
#define CHROME_BROWSER_SURF_SYNC_SURF_SYNC_SERVICE_H_

#include <atomic>
#include <cstdint>
#include <memory>
#include <string>
#include <utility>
#include <vector>

#include "base/functional/callback.h"
#include "base/memory/raw_ptr.h"
#include "base/memory/ref_counted.h"
#include "base/memory/weak_ptr.h"
#include "base/observer_list.h"
#include "base/observer_list_types.h"
#include "base/scoped_observation.h"
#include "base/task/cancelable_task_tracker.h"
#include "base/time/time.h"
#include "base/timer/timer.h"
#include "base/values.h"
#include "chrome/browser/surf/account/surf_account_client.h"
#include "chrome/browser/surf/sync/surf_sync_runner.h"
#include "components/history/core/browser/history_service.h"
#include "components/history/core/browser/history_service_observer.h"
#include "components/keyed_service/core/keyed_service.h"
#include "services/network/public/cpp/network_connection_tracker.h"

class Profile;

namespace surf {

// Per-profile opt-in history sync (#44). One round at a time runs the
// accepted portable client (//surf/native/sync) on a blocking worker:
//  - helper actions go through RequestAccountAction (#9: the helper alone
//    holds the token and endpoint; enrolment/opt-in, binding, suspension and
//    Authorized("surf:sync") are enforced there and by the client);
//  - History port calls run on the HistoryBackend sequence (#7 adapter).
// Rounds start after local history changes (debounced), when the network
// returns, and on a timer with the client's backoff. Off-the-record, guest
// and system profiles never get this service.
//
// Ordering with account actions (#9 hook): every user-origin account action
// except `status` is a mutation. When one starts (on UI, before the helper
// runs) the service bumps its account epoch; while any is in flight no bind
// or round starts. A round or bind captures the epoch when requested, and its
// SetAuthority commit checks it on the History sequence immediately before
// committing; if a round or bind was running when the mutation started, a
// capture Suspend is posted to the History sequence after the bump, so it
// lands behind any commit that passed the check. A bind reports ready only
// if the epoch is unchanged on UI afterwards. `disable` and `sign_out` hold
// capture closed (Suspend, no rounds) whatever their outcome: the helper
// takes its stop marker only once it holds the profile lock, so a refused
// (account_busy) disable has not changed consent and its still-enabled status
// must not reopen capture. Only a successful BindAuthority (a completed
// enable/sign-in/recovery in the account UI) or a restart reopens it.
// Service-owned helper calls (status, sync_*, seal_*, open_history, refresh)
// are kService origin: they run inside the serialized round, are never
// announced, and so cannot invalidate or re-trigger the service itself. A
// service refresh changes the helper generation and invalidates any bind
// requested before it.
class SurfSyncService : public KeyedService,
                        public AccountActionObserver,
                        public history::HistoryServiceObserver,
                        public network::NetworkConnectionTracker::
                            NetworkConnectionObserver {
 public:
  class Observer : public base::CheckedObserver {
   public:
    virtual void OnSurfSyncStatusChanged(const SurfSyncService& service) = 0;
  };

  SurfSyncService(Profile* profile, history::HistoryService* history);
  SurfSyncService(const SurfSyncService&) = delete;
  SurfSyncService& operator=(const SurfSyncService&) = delete;
  ~SurfSyncService() override;

  // Status for the account UI: {state, code, running, rounds, last_round,
  // next_round_in_ms, report:{counts}}. No URLs, titles or credentials.
  const base::DictValue& status() const { return status_; }
  void AddObserver(Observer* observer);
  void RemoveObserver(Observer* observer);

  // Explicit request (e.g. after the account UI enables sync): run soon,
  // including after a stop.
  void RequestSync();

  // Binds this profile's history to the helper's current verified authority
  // before the account UI reports a completed account action (#9 list:
  // confirm_recovery, finish_pair, continue_recovery, finish_trust, sign_in,
  // enable). `done` runs exactly once on the UI sequence, independent of any
  // dialog's lifetime:
  //  - bound=true only when a fresh helper `status` is ready and matches
  //    `expected` exactly (account, stream, device, authority generation) and
  //    that authority is committed on the History sequence. Every visit
  //    committed after that is captured for sync; earlier `local` rows are
  //    untouched. A round is then scheduled as RequestSync does.
  //  - bound=false with a stable code otherwise: authority_changed (identity
  //    or generation differs: no promotion), disabled, not_enrolled,
  //    authority_refused, history_unavailable, refence_failed,
  //    suspend_failed, client_error, a helper error code, account_changed
  //    (a user account action started, or a service token renewal was sent,
  //    after this call: the commit was refused or, if it had already
  //    landed, suspended again), or sync_service_shutdown (also when the
  //    service is gone before the bind runs). Capture is left disabled and this call schedules NO round; any
  //    round already pending keeps its time. Retrying means calling
  //    BindAuthority again.
  // Binds run one at a time in call order and never overlap a round: a bind
  // waits for a running round, and no round starts while a bind runs. Both
  // wait while a user account action is in flight.
  using BindCallback =
      base::OnceCallback<void(bool bound, const std::string& code)>;
  void BindAuthority(const sync_runner::ExpectedAuthority& expected,
                     BindCallback done);

  // KeyedService:
  void Shutdown() override;

  // AccountActionObserver (#9 account client; UI sequence):
  void OnAccountActionStarted(Profile* profile,
                              const std::string& action) override;
  void OnAccountActionFinished(Profile* profile,
                               const std::string& action) override;

  // history::HistoryServiceObserver:
  void OnURLVisited(history::HistoryService* history_service,
                    const history::VisitedURLInfo& info) override;
  void OnURLsModified(history::HistoryService* history_service,
                      const history::URLRows& changed_urls) override;
  void OnHistoryDeletions(history::HistoryService* history_service,
                          const history::DeletionInfo& deletion_info) override;
  void HistoryServiceBeingDeleted(
      history::HistoryService* history_service) override;

  // network::NetworkConnectionTracker::NetworkConnectionObserver:
  void OnConnectionChanged(
      net::NetworkChangeNotifier::ConnectionType type) override;

  // Worker -> UI hops (public for the bound tasks; UI sequence only).
  struct Rendezvous;
  class Signaller;
  void CallHelperOnUI(std::string request_json,
                      std::unique_ptr<Signaller> signaller);
  void RunOnHistoryOnUI(const sync_runner::HistoryWork* work,
                        std::unique_ptr<Signaller> signaller);
  // A round's one token renewal, gated when it is dispatched: answers
  // refresh_spent or refresh_deferred (network not known online: none or
  // unknown) without sending anything.
  void RefreshOnUI(std::unique_ptr<Signaller> signaller);

  // Read on the History sequence by SetAuthority's commit check.
  struct Epochs : public base::RefCountedThreadSafe<Epochs> {
    Epochs();
    std::atomic<uint64_t> account{0};  // User-origin mutations started.
    std::atomic<uint64_t> refresh{0};  // Service refreshes sent.
    std::atomic<bool> held{false};     // disable/sign_out: capture closed.

   private:
    friend class base::RefCountedThreadSafe<Epochs>;
    ~Epochs();
  };

 private:
  struct PendingBind {
    PendingBind(sync_runner::ExpectedAuthority expected,
                BindCallback done,
                uint64_t account_epoch,
                uint64_t refresh_epoch);
    PendingBind(PendingBind&&);
    PendingBind& operator=(PendingBind&&);
    ~PendingBind();
    sync_runner::ExpectedAuthority expected;
    BindCallback done;
    uint64_t account_epoch = 0;
    uint64_t refresh_epoch = 0;
  };

  void Schedule(base::TimeDelta delay);
  void StartRound();
  void StartBind();
  void OnBindDone(PendingBind bind, bool bound, std::string code);
  // Posts a capture Suspend to the History sequence (FIFO behind any commit
  // already queued or running there).
  void PostSuspend();
  void OnRoundDone(std::string state,
                   std::string code,
                   int64_t retry_after_ms,
                   std::string report_json,
                   std::string refresh);
  bool Online() const;
  void Publish();

  raw_ptr<Profile> profile_;
  raw_ptr<history::HistoryService> history_;
  base::ScopedObservation<history::HistoryService,
                          history::HistoryServiceObserver>
      history_observation_{this};
  bool network_observed_ = false;
  bool shut_down_ = false;

  base::OneShotTimer timer_;
  bool running_ = false;
  bool rerun_ = false;
  int attempt_ = 0;     // Consecutive offline/retry rounds.
  int rounds_ = 0;
  std::string state_;   // Last round state; empty before the first.
  base::TimeTicks quiet_until_;  // Change-triggered rounds wait until then.
  // Token renewal (#9): at most one helper `refresh` per episode. Spent by a
  // failed attempt until a successful bind (fresh sign-in) or synced round;
  // deferred while offline so a reconnect can renew without a sign-in.
  bool refresh_spent_ = false;
  sync_runner::RenewalDeferral renewal_;

  scoped_refptr<Epochs> epochs_;
  int account_actions_ = 0;   // User-origin mutations in flight.
  bool round_gated_ = false;  // A round came due while one was in flight.
  bool reconcile_ = false;    // A mutation overlapped a running round/bind.
  bool account_observed_ = false;

  // Binds waiting for the current round or bind, in call order.
  std::vector<PendingBind> binds_;

  base::DictValue status_;
  base::ObserverList<Observer> observers_;
  base::CancelableTaskTracker tracker_;
  base::WeakPtrFactory<SurfSyncService> weak_factory_{this};
};

}  // namespace surf

#endif  // CHROME_BROWSER_SURF_SYNC_SURF_SYNC_SERVICE_H_
