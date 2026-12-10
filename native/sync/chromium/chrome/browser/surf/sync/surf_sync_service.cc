// Copyright 2026 Surf. SPDX-License-Identifier: BSD-3-Clause
#include "chrome/browser/surf/sync/surf_sync_service.h"

#include <algorithm>
#include <memory>
#include <utility>

#include "base/functional/bind.h"
#include "base/functional/callback_helpers.h"
#include "base/i18n/time_formatting.h"
#include "base/json/json_reader.h"
#include "base/json/json_writer.h"
#include "base/logging.h"
#include "base/memory/ref_counted.h"
#include "base/rand_util.h"
#include "base/strings/string_util.h"
#include "base/synchronization/waitable_event.h"
#include "base/task/sequenced_task_runner.h"
#include "base/task/thread_pool.h"
#include "chrome/browser/profiles/profile.h"
#include "chrome/browser/surf/account/surf_account_client.h"
#include "components/history/core/browser/history_db_task.h"
#include "content/public/browser/network_service_instance.h"

namespace surf {

// A worker blocked on a UI or history hop. The Signaller travels with the
// hop; whether the hop completes or is dropped (service gone, history shut
// down, task cancelled), destroying the Signaller wakes the worker.
struct SurfSyncService::Rendezvous
    : public base::RefCountedThreadSafe<Rendezvous> {
  base::WaitableEvent done;
  bool ran = false;
  sync_runner::HelperReply reply;

 private:
  friend class base::RefCountedThreadSafe<Rendezvous>;
  ~Rendezvous() = default;
};

class SurfSyncService::Signaller {
 public:
  explicit Signaller(scoped_refptr<Rendezvous> rendezvous)
      : rendezvous_(std::move(rendezvous)) {}
  Signaller(const Signaller&) = delete;
  Signaller& operator=(const Signaller&) = delete;
  ~Signaller() { rendezvous_->done.Signal(); }
  Rendezvous& get() { return *rendezvous_; }

 private:
  scoped_refptr<Rendezvous> rendezvous_;
};

namespace {

constexpr base::TimeDelta kStartupDelay = base::Seconds(15);
constexpr base::TimeDelta kChangeDelay = base::Seconds(10);
constexpr base::TimeDelta kRequestDelay = base::Seconds(1);
constexpr base::TimeDelta kSyncedPoll = base::Minutes(15);
constexpr base::TimeDelta kHeldRetry = base::Minutes(1);
constexpr base::TimeDelta kInactivePoll = base::Minutes(15);
// Without a binding, local changes re-check enrolment at most this often.
constexpr base::TimeDelta kNotEnrolledQuiet = base::Minutes(5);

using Rendezvous = SurfSyncService::Rendezvous;
using Signaller = SurfSyncService::Signaller;

// Runs on the HistoryBackend sequence.
class HopTask : public history::HistoryDBTask {
 public:
  HopTask(const sync_runner::HistoryWork* work,
          std::unique_ptr<Signaller> signaller)
      : work_(work), signaller_(std::move(signaller)) {}
  bool RunOnDBThread(history::HistoryBackend* backend,
                     history::HistoryDatabase* db) override {
    if (backend && db) {
      (*work_)(*backend, *db);
      signaller_->get().ran = true;
    }
    signaller_.reset();  // Wake the worker now, not after the UI reply.
    return true;
  }
  void DoneRunOnMainThread() override {}

 private:
  raw_ptr<const sync_runner::HistoryWork> work_;
  std::unique_ptr<Signaller> signaller_;
};

// Runs owned work on the HistoryBackend sequence (capture Suspend).
class OwnedWorkTask : public history::HistoryDBTask {
 public:
  explicit OwnedWorkTask(sync_runner::HistoryWork work)
      : work_(std::move(work)) {}
  bool RunOnDBThread(history::HistoryBackend* backend,
                     history::HistoryDatabase* db) override {
    if (backend && db)
      work_(*backend, *db);
    return true;
  }
  void DoneRunOnMainThread() override {}

 private:
  sync_runner::HistoryWork work_;
};

// Worker side. Blocks until the UI/history hop answers or is dropped.
sync_runner::HelperReply CallHelperBlocking(
    scoped_refptr<base::SequencedTaskRunner> ui,
    base::WeakPtr<SurfSyncService> service,
    const std::string& request_json) {
  auto rendezvous = base::MakeRefCounted<Rendezvous>();
  ui->PostTask(FROM_HERE,
               base::BindOnce(&SurfSyncService::CallHelperOnUI, service,
                              request_json,
                              std::make_unique<Signaller>(rendezvous)));
  rendezvous->done.Wait();
  if (!rendezvous->ran) {
    sync_runner::HelperReply dropped;
    dropped.error = "sync_service_shutdown";
    return dropped;
  }
  return std::move(rendezvous->reply);
}

sync_runner::HelperReply RefreshBlocking(
    scoped_refptr<base::SequencedTaskRunner> ui,
    base::WeakPtr<SurfSyncService> service) {
  auto rendezvous = base::MakeRefCounted<Rendezvous>();
  ui->PostTask(FROM_HERE,
               base::BindOnce(&SurfSyncService::RefreshOnUI, service,
                              std::make_unique<Signaller>(rendezvous)));
  rendezvous->done.Wait();
  if (!rendezvous->ran) {
    sync_runner::HelperReply dropped;
    dropped.error = "sync_service_shutdown";
    return dropped;
  }
  return std::move(rendezvous->reply);
}

bool RunOnHistoryBlocking(scoped_refptr<base::SequencedTaskRunner> ui,
                          base::WeakPtr<SurfSyncService> service,
                          const sync_runner::HistoryWork& work) {
  auto rendezvous = base::MakeRefCounted<Rendezvous>();
  ui->PostTask(FROM_HERE,
               base::BindOnce(&SurfSyncService::RunOnHistoryOnUI, service,
                              base::Unretained(&work),
                              std::make_unique<Signaller>(rendezvous)));
  rendezvous->done.Wait();
  return rendezvous->ran;
}

using Epochs = SurfSyncService::Epochs;

sync_runner::Round RunRoundOnWorker(scoped_refptr<base::SequencedTaskRunner> ui,
                                    base::WeakPtr<SurfSyncService> service,
                                    scoped_refptr<Epochs> epochs,
                                    uint64_t account_epoch) {
  return sync_runner::RunRound(
      [ui, service](const std::string& request_json) {
        return CallHelperBlocking(ui, service, request_json);
      },
      [ui, service](const sync_runner::HistoryWork& work) {
        return RunOnHistoryBlocking(ui, service, work);
      },
      // History sequence, inside the SetAuthority commit hop.
      [epochs, account_epoch]() {
        return !epochs->held.load() && epochs->account.load() == account_epoch;
      },
      [ui, service]() { return RefreshBlocking(ui, service); });
}

sync_runner::Bound RunBindOnWorker(scoped_refptr<base::SequencedTaskRunner> ui,
                                   base::WeakPtr<SurfSyncService> service,
                                   sync_runner::ExpectedAuthority expected,
                                   scoped_refptr<Epochs> epochs,
                                   uint64_t account_epoch,
                                   uint64_t refresh_epoch) {
  return sync_runner::Bind(
      [ui, service](const std::string& request_json) {
        return CallHelperBlocking(ui, service, request_json);
      },
      [ui, service](const sync_runner::HistoryWork& work) {
        return RunOnHistoryBlocking(ui, service, work);
      },
      expected,
      // History sequence, inside the SetAuthority commit hop.
      [epochs, account_epoch, refresh_epoch]() {
        return epochs->account.load() == account_epoch &&
               epochs->refresh.load() == refresh_epoch;
      });
}

void ReplyToWorker(std::unique_ptr<Signaller> signaller,
                   base::DictValue reply) {
  sync_runner::HelperReply& out = signaller->get().reply;
  const std::optional<bool> ok = reply.FindBool("ok");
  if (ok.value_or(false)) {
    const base::Value* result = reply.Find("result");
    // Integers beyond int32 arrive as doubles; write them without a ".0".
    if (result &&
        base::JSONWriter::WriteWithOptions(
            *result, base::JSONWriter::OPTIONS_OMIT_DOUBLE_TYPE_PRESERVATION,
            &out.result_json)) {
      out.ok = true;
    } else {
      out.error = "account_helper_invalid_reply";
    }
  } else {
    const std::string* error = reply.FindString("error");
    out.error = error ? *error : "account_helper_invalid_reply";
  }
  signaller->get().ran = true;
}

}  // namespace

SurfSyncService::Epochs::Epochs() = default;
SurfSyncService::Epochs::~Epochs() = default;

SurfSyncService::PendingBind::PendingBind(
    sync_runner::ExpectedAuthority expected,
    BindCallback done,
    uint64_t account_epoch,
    uint64_t refresh_epoch)
    : expected(std::move(expected)),
      done(std::move(done)),
      account_epoch(account_epoch),
      refresh_epoch(refresh_epoch) {}
SurfSyncService::PendingBind::PendingBind(PendingBind&&) = default;
SurfSyncService::PendingBind& SurfSyncService::PendingBind::operator=(
    PendingBind&&) = default;
SurfSyncService::PendingBind::~PendingBind() = default;

SurfSyncService::SurfSyncService(Profile* profile,
                                 history::HistoryService* history)
    : profile_(profile),
      history_(history),
      epochs_(base::MakeRefCounted<Epochs>()) {
  AddAccountActionObserver(this);
  account_observed_ = true;
  status_.Set("state", "starting");
  status_.Set("running", false);
  status_.Set("rounds", 0);
  history_observation_.Observe(history_.get());
  if (auto* tracker = content::GetNetworkConnectionTracker()) {
    tracker->AddNetworkConnectionObserver(this);
    network_observed_ = true;
  }
  Schedule(kStartupDelay);
}

SurfSyncService::~SurfSyncService() = default;

void SurfSyncService::Shutdown() {
  shut_down_ = true;
  timer_.Stop();
  if (account_observed_) {
    RemoveAccountActionObserver(this);
    account_observed_ = false;
  }
  if (network_observed_) {
    if (auto* tracker = content::GetNetworkConnectionTracker())
      tracker->RemoveNetworkConnectionObserver(this);
    network_observed_ = false;
  }
  history_observation_.Reset();
  auto binds = std::move(binds_);
  binds_.clear();
  for (auto& bind : binds)
    std::move(bind.done).Run(false, "sync_service_shutdown");
  // Drop queued history hops and helper replies; their Signallers wake a
  // blocked worker, whose round then ends as history_unavailable/suspended.
  tracker_.TryCancelAll();
  weak_factory_.InvalidateWeakPtrs();
  history_ = nullptr;
}

void SurfSyncService::AddObserver(Observer* observer) {
  observers_.AddObserver(observer);
}

void SurfSyncService::RemoveObserver(Observer* observer) {
  observers_.RemoveObserver(observer);
}

void SurfSyncService::RequestSync() {
  quiet_until_ = base::TimeTicks();
  attempt_ = 0;
  Schedule(kRequestDelay);
}

void SurfSyncService::BindAuthority(
    const sync_runner::ExpectedAuthority& expected,
    BindCallback done) {
  if (shut_down_ || !history_) {
    std::move(done).Run(false, "sync_service_shutdown");
    return;
  }
  // The epochs as of this request: any account action that starts after it,
  // or a service refresh, makes this bind stale.
  binds_.emplace_back(expected, std::move(done), epochs_->account.load(),
                      epochs_->refresh.load());
  StartBind();  // No-op while a round, bind or account action runs.
}

void SurfSyncService::StartBind() {
  if (shut_down_ || !history_ || running_ || account_actions_ > 0 ||
      binds_.empty())
    return;
  running_ = true;
  PendingBind bind = std::move(binds_.front());
  binds_.erase(binds_.begin());
  sync_runner::ExpectedAuthority expected = bind.expected;
  const uint64_t account_epoch = bind.account_epoch;
  const uint64_t refresh_epoch = bind.refresh_epoch;
  base::ThreadPool::PostTaskAndReplyWithResult(
      FROM_HERE,
      // User-visible: the account UI waits on it.
      {base::MayBlock(), base::WithBaseSyncPrimitives(),
       base::TaskPriority::USER_BLOCKING,
       base::TaskShutdownBehavior::CONTINUE_ON_SHUTDOWN},
      base::BindOnce(&RunBindOnWorker,
                     base::SequencedTaskRunner::GetCurrentDefault(),
                     weak_factory_.GetWeakPtr(), std::move(expected), epochs_,
                     account_epoch, refresh_epoch),
      base::BindOnce(
          [](base::WeakPtr<SurfSyncService> service, PendingBind bind,
             sync_runner::Bound bound) {
            if (!service) {
              std::move(bind.done).Run(false, "sync_service_shutdown");
              return;
            }
            service->OnBindDone(std::move(bind), bound.ok,
                                std::move(bound.code));
          },
          weak_factory_.GetWeakPtr(), std::move(bind)));
}

void SurfSyncService::OnBindDone(PendingBind bind,
                                 bool bound,
                                 std::string code) {
  running_ = false;
  // The readiness boundary, on the UI sequence that orders action starts:
  // an action that started after the commit already posted a Suspend behind
  // it; this bind must not report ready for the old authority.
  if (bound && (account_actions_ > 0 ||
                epochs_->account.load() != bind.account_epoch ||
                epochs_->refresh.load() != bind.refresh_epoch)) {
    bound = false;
    code = "account_changed";
    PostSuspend();
  }
  if (bound)
    epochs_->held.store(false);  // A completed, current enable/sign-in.
  BindCallback done = std::move(bind.done);
  // A timer round or change that arrived during the bind was deferred.
  const bool deferred = rerun_;
  rerun_ = false;
  // State and code only.
  VLOG(1) << "Surf history sync bind: bound=" << bound << " code=" << code;
  if (!shut_down_ && history_) {
    if (bound) {
      refresh_spent_ = false;  // A fresh confirmed authority (e.g. sign-in).
      RequestSync();
    }
    else if (deferred)
      Schedule(kChangeDelay);  // Restore the deferred round; not a retry.
  }
  // Last: the callback may destroy UI or call back into this service.
  base::WeakPtr<SurfSyncService> self = weak_factory_.GetWeakPtr();
  std::move(done).Run(bound, code);
  if (self)
    self->StartBind();  // The next queued bind, if any.
}

void SurfSyncService::OnAccountActionStarted(Profile* profile,
                                             const std::string& action) {
  if (profile != profile_ || shut_down_ || action == "status")
    return;
  ++account_actions_;
  epochs_->account.fetch_add(1);  // Before the Suspend is posted.
  const bool stopping = action == "disable" || action == "sign_out";
  if (stopping)
    epochs_->held.store(true);
  if (running_)
    reconcile_ = true;
  // A running round or bind may already have committed from the old status;
  // a stopping action closes capture now, whatever the helper answers.
  if (running_ || stopping)
    PostSuspend();
  VLOG(1) << "Surf history sync: account action started: " << action;
}

void SurfSyncService::OnAccountActionFinished(Profile* profile,
                                              const std::string& action) {
  if (profile != profile_ || shut_down_ || action == "status" ||
      account_actions_ <= 0)
    return;
  if (--account_actions_ > 0)
    return;
  // Run only what the gate deferred, once; never a new round per action.
  if ((round_gated_ || reconcile_) && !epochs_->held.load()) {
    round_gated_ = false;
    reconcile_ = false;
    Schedule(kRequestDelay);
  }
  StartBind();  // Queued binds read the helper's post-action status.
}

void SurfSyncService::PostSuspend() {
  if (shut_down_ || !history_)
    return;
  history_->ScheduleDBTask(
      FROM_HERE,
      std::make_unique<OwnedWorkTask>(sync_runner::SuspendCaptureWork()),
      &tracker_);
}

void SurfSyncService::OnURLVisited(history::HistoryService*,
                                   const history::VisitedURLInfo& info) {
  // Visits the client applied from other devices carry a surf: originator;
  // they are not local changes and must not re-trigger a round.
  if (base::StartsWith(info.visit_row.originator_cache_guid, "surf:"))
    return;
  Schedule(kChangeDelay);
}

void SurfSyncService::OnURLsModified(history::HistoryService*,
                                     const history::URLRows&) {
  Schedule(kChangeDelay);  // Title updates queue a replace.
}

void SurfSyncService::OnHistoryDeletions(history::HistoryService*,
                                         const history::DeletionInfo&) {
  Schedule(kChangeDelay);
}

void SurfSyncService::HistoryServiceBeingDeleted(history::HistoryService*) {
  timer_.Stop();
  history_observation_.Reset();
  tracker_.TryCancelAll();
  history_ = nullptr;
}

void SurfSyncService::OnConnectionChanged(
    net::NetworkChangeNotifier::ConnectionType type) {
  if (type == net::NetworkChangeNotifier::CONNECTION_NONE ||
      type == net::NetworkChangeNotifier::CONNECTION_UNKNOWN)
    return;
  if (state_ == "offline" || state_ == "retry" ||
      renewal_.OnOnline()) {
    attempt_ = 0;
    Schedule(kRequestDelay);
  }
}

void SurfSyncService::Schedule(base::TimeDelta delay) {
  if (shut_down_ || !history_)
    return;
  if (running_) {
    rerun_ = true;
    return;
  }
  const base::TimeTicks now = base::TimeTicks::Now();
  base::TimeTicks at = std::max(now + delay, quiet_until_);
  // Keep an earlier pending round; never push one later.
  if (timer_.IsRunning() && timer_.desired_run_time() <= at)
    return;
  timer_.Start(FROM_HERE, at - now,
               base::BindOnce(&SurfSyncService::StartRound,
                              weak_factory_.GetWeakPtr()));
  status_.Set("next_round_in_ms",
              static_cast<double>((at - now).InMilliseconds()));
  Publish();
}

void SurfSyncService::StartRound() {
  if (shut_down_ || !history_)
    return;
  if (running_) {
    rerun_ = true;  // A bind is running; run after it.
    return;
  }
  if (account_actions_ > 0) {
    round_gated_ = true;  // Runs when the account action finishes.
    return;
  }
  if (epochs_->held.load()) {
    // disable/sign_out closed capture; only a completed bind reopens it.
    status_.Set("state", "suspended");
    status_.Set("code", "account_action_pending");
    status_.Remove("next_round_in_ms");
    Publish();
    return;
  }
  running_ = true;
  rerun_ = false;
  status_.Set("running", true);
  status_.Remove("next_round_in_ms");
  Publish();
  base::ThreadPool::PostTaskAndReplyWithResult(
      FROM_HERE,
      // Blocks on helper replies and history hops, never on the UI thread.
      {base::MayBlock(), base::WithBaseSyncPrimitives(),
       base::TaskPriority::BEST_EFFORT,
       base::TaskShutdownBehavior::CONTINUE_ON_SHUTDOWN},
      base::BindOnce(&RunRoundOnWorker,
                     base::SequencedTaskRunner::GetCurrentDefault(),
                     weak_factory_.GetWeakPtr(), epochs_,
                     epochs_->account.load()),
      base::BindOnce(
          [](base::WeakPtr<SurfSyncService> service,
             sync_runner::Round round) {
            if (service)
              service->OnRoundDone(std::move(round.state),
                                   std::move(round.code),
                                   round.retry_after_ms,
                                   std::move(round.report_json),
                                   std::move(round.refresh));
          },
          weak_factory_.GetWeakPtr()));
}

void SurfSyncService::CallHelperOnUI(std::string request_json,
                                     std::unique_ptr<Signaller> signaller) {
  if (shut_down_)
    return;  // Dropping the Signaller wakes the worker.
  std::optional<base::DictValue> request =
      base::JSONReader::ReadDict(request_json, base::JSON_PARSE_RFC);
  if (!request) {
    signaller->get().reply.error = "sync_request_invalid";
    signaller->get().ran = true;
    return;
  }
  RequestAccountAction(profile_, std::move(*request),
                       base::BindOnce(&ReplyToWorker, std::move(signaller)),
                       AccountActionOrigin::kService);
}

void SurfSyncService::RefreshOnUI(std::unique_ptr<Signaller> signaller) {
  if (shut_down_)
    return;  // Dropping the Signaller wakes the worker.
  if (refresh_spent_) {
    signaller->get().reply.error = "refresh_spent";
    signaller->get().ran = true;
    return;
  }
  // Checked now, at dispatch: the helper records the rotation as pending
  // before its request, so a send that cannot arrive forces a sign-in. Only a
  // known connection type counts; none and unknown defer.
  if (!Online()) {
    VLOG(1) << "Surf history sync: token renewal deferred (not online)";
    // Recorded in this UI task, before the worker is released: a
    // known-online notification that lands before OnRoundDone still sees it
    // (and marks rerun_, which OnRoundDone turns into a round).
    renewal_.Deferred();
    signaller->get().reply.error = "refresh_deferred";
    signaller->get().ran = true;
    return;
  }
  // A new helper generation: binds requested before it are stale.
  epochs_->refresh.fetch_add(1);
  RequestAccountAction(
      profile_, base::DictValue().Set("action", "refresh"),
      base::BindOnce(&ReplyToWorker, std::move(signaller)),
      AccountActionOrigin::kService);
}

void SurfSyncService::RunOnHistoryOnUI(const sync_runner::HistoryWork* work,
                                       std::unique_ptr<Signaller> signaller) {
  if (shut_down_ || !history_)
    return;
  history_->ScheduleDBTask(
      FROM_HERE, std::make_unique<HopTask>(work, std::move(signaller)),
      &tracker_);
}

bool SurfSyncService::Online() const {
  auto* tracker = content::GetNetworkConnectionTracker();
  auto type = net::NetworkChangeNotifier::CONNECTION_UNKNOWN;
  // GetConnectionType answers false when the type is not known yet, and a
  // synchronous answer may itself be CONNECTION_UNKNOWN: neither is online.
  if (!tracker || !tracker->GetConnectionType(&type, base::DoNothing()))
    return false;
  return type != net::NetworkChangeNotifier::CONNECTION_NONE &&
         type != net::NetworkChangeNotifier::CONNECTION_UNKNOWN;
}

void SurfSyncService::OnRoundDone(std::string state,
                                  std::string code,
                                  int64_t retry_after_ms,
                                  std::string report_json,
                                  std::string refresh) {
  running_ = false;
  if (refresh == "failed")
    refresh_spent_ = true;  // Helper holds a pending rotation: sign-in only.
  if (state == "synced")
    refresh_spent_ = false;
  // Stopped on the token, renewal not sent (network none or unknown at
  // dispatch): the next known-online connection re-runs the round, which may
  // then renew. The attempt is not spent. If a connection is already known
  // here, re-run now rather than wait for a notification that may have come
  // and gone while the round was returning.
  const bool renew_now = renewal_.RoundDone(refresh == "deferred", Online());
  ++rounds_;
  state_ = state;
  status_.Set("running", false);
  status_.Set("rounds", rounds_);
  status_.Set("state", state);
  status_.Set("code", code);
  status_.Set("last_round", base::TimeFormatAsIso8601(base::Time::Now()));
  if (auto report = base::JSONReader::ReadDict(report_json,
                                                  base::JSON_PARSE_RFC))
    status_.Set("report", std::move(*report));

  quiet_until_ = base::TimeTicks();
  std::optional<base::TimeDelta> next;
  if (state == "offline" || state == "retry") {
    ++attempt_;
    next = base::Milliseconds(sync_runner::Backoff(
        attempt_, base::RandDouble(), state == "retry" ? retry_after_ms : -1));
  } else {
    attempt_ = 0;
    if (state == "synced")
      next = kSyncedPoll;
    else if (state == "held")
      next = kHeldRetry;
    else if (state == "disabled" || state == "suspended")
      next = kInactivePoll;
    else if (state == "not_enrolled")
      quiet_until_ = base::TimeTicks::Now() + kNotEnrolledQuiet;
    // "stopped" waits for RequestSync, a local change or the next start;
    // the code (reauthentication_required, upgrade_required,
    // resync_required, ...) is surfaced through status() for the #9 UI.
  }
  if (renew_now) {
    VLOG(1) << "Surf history sync: online at deferred completion, re-running";
    next = next ? std::min(*next, kRequestDelay) : kRequestDelay;
  }
  if (rerun_ && state != "offline" && state != "retry")
    next = next ? std::min(*next, kChangeDelay) : kChangeDelay;
  rerun_ = false;
  // State and code only: never the report, URLs, tokens or endpoints.
  VLOG(1) << "Surf history sync round " << rounds_ << ": state=" << state
          << " code=" << code << " refresh=" << refresh << " next_ms="
          << (next ? next->InMilliseconds() : -1);
  Publish();
  if (next)
    Schedule(*next);
  StartBind();  // A bind requested during the round runs now.
}

void SurfSyncService::Publish() {
  for (Observer& observer : observers_)
    observer.OnSurfSyncStatusChanged(*this);
}

}  // namespace surf
