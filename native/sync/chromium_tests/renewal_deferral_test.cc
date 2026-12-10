// Copyright 2026 Surf. SPDX-License-Identifier: BSD-3-Clause
//
// Deterministic callback orderings for a token renewal deferred at dispatch
// (#50 revision 3 review). Builds against the header the browser service uses,
// without Chromium:
//   native/sync/chromium_tests/run.sh
//
// The Loop below mirrors the parts of SurfSyncService that decide whether a
// round runs: Schedule() while a round is in flight sets rerun_, and
// OnRoundDone turns rerun_ or RoundDone()==true into exactly one next round.
// Each case drives the UI-sequence callbacks in one fixed order.

#include <cstdio>
#include <cstdlib>
#include <string>

#include "chrome/browser/surf/sync/surf_sync_runner.h"

namespace {

using surf::sync_runner::RenewalDeferral;

int failures = 0;

#define EXPECT(cond)                                                \
  do {                                                              \
    if (!(cond)) {                                                  \
      std::fprintf(stderr, "%s:%d: FAILED %s\n", __FILE__, __LINE__, \
                   #cond);                                          \
      ++failures;                                                   \
    }                                                               \
  } while (0)

struct Loop {
  RenewalDeferral renewal;
  bool online = false;       // What Online() would answer now.
  bool spent = false;        // refresh_spent_.
  bool running = false;
  bool rerun = false;
  bool timer = false;        // One pending round timer; Schedule never adds a second.
  int dispatched = 0;        // Helper `refresh` calls (the /token requests).
  std::string state = "synced";

  void Schedule() {
    if (running) {
      rerun = true;
      return;
    }
    timer = true;
  }
  // RefreshOnUI: returns the reply the worker sees.
  std::string Refresh() {
    if (spent)
      return "refresh_spent";
    if (!online) {
      renewal.Deferred();
      return "refresh_deferred";
    }
    ++dispatched;
    return "ok";
  }
  // OnConnectionChanged with a known type.
  void ConnectionOnline() {
    online = true;
    if (state == "offline" || state == "retry" || renewal.OnOnline())
      Schedule();
  }
  // OnRoundDone for a round whose renewal answer was `refresh`.
  void RoundDone(const std::string& refresh, const std::string& new_state) {
    running = false;
    if (refresh == "failed")
      spent = true;
    if (new_state == "synced")
      spent = false;
    const bool renew_now = renewal.RoundDone(refresh == "deferred", online);
    state = new_state;
    // "stopped" has no timer of its own.
    if (rerun || renew_now)
      timer = true;
    rerun = false;
  }
  // The timer fires: a round runs on the worker; the token is expired, so it
  // asks for renewal and returns `refresh`. Leaves the round in flight.
  std::string StartExpiredRound() {
    EXPECT(timer);
    timer = false;
    running = true;
    return Refresh();
  }
};

// The reported gap: connection returns after the deferral, before completion.
void InWindow() {
  Loop l;
  l.timer = true;
  const std::string r = l.StartExpiredRound();
  EXPECT(r == "refresh_deferred");
  l.ConnectionOnline();          // Between RefreshOnUI and OnRoundDone.
  EXPECT(l.rerun);
  l.RoundDone("deferred", "stopped");
  EXPECT(l.timer);               // One renewal round, no further event needed.
  const std::string r2 = l.StartExpiredRound();
  EXPECT(r2 == "ok");
  EXPECT(l.dispatched == 1);
  l.RoundDone("ok", "synced");
  EXPECT(!l.timer && !l.renewal.pending());
}

// The connection is back but its notification was never acted on (for
// example it arrived while the tracker had not yet updated): the completion
// recheck alone recovers.
void NotificationLost() {
  Loop l;
  l.timer = true;
  EXPECT(l.StartExpiredRound() == "refresh_deferred");
  l.online = true;               // No ConnectionOnline() call.
  l.RoundDone("deferred", "stopped");
  EXPECT(l.timer);
  EXPECT(l.StartExpiredRound() == "ok");
  EXPECT(l.dispatched == 1);
}

// Connection returns after completion: the notification sees the deferral.
void AfterCompletion() {
  Loop l;
  l.timer = true;
  EXPECT(l.StartExpiredRound() == "refresh_deferred");
  l.RoundDone("deferred", "stopped");
  EXPECT(!l.timer);              // Still offline: waits, nothing spent.
  EXPECT(l.renewal.pending());
  l.ConnectionOnline();
  EXPECT(l.timer);
  EXPECT(l.StartExpiredRound() == "ok");
  EXPECT(l.dispatched == 1);
}

// Online at dispatch: no deferral, and a later notification after the round
// settles schedules nothing extra.
void OnlineAtDispatch() {
  Loop l;
  l.online = true;
  l.timer = true;
  EXPECT(l.StartExpiredRound() == "ok");
  l.RoundDone("ok", "synced");
  l.timer = false;
  l.ConnectionOnline();
  EXPECT(!l.timer);
  EXPECT(l.dispatched == 1);
}

// Single attempt: a dispatched renewal that fails is spent; a reconnect does
// not dispatch another, before or after completion.
void DispatchedFailureStaysSpent() {
  Loop l;
  l.online = true;
  l.timer = true;
  EXPECT(l.StartExpiredRound() == "ok");  // Sent.
  l.ConnectionOnline();                    // Flap while it returns.
  l.RoundDone("failed", "stopped");
  EXPECT(l.spent && !l.renewal.pending());
  l.timer = false;
  l.ConnectionOnline();
  EXPECT(!l.timer);
  l.timer = true;                          // Any later round (navigation).
  EXPECT(l.StartExpiredRound() == "refresh_spent");
  EXPECT(l.dispatched == 1);
}

}  // namespace

int main() {
  InWindow();
  NotificationLost();
  AfterCompletion();
  OnlineAtDispatch();
  DispatchedFailureStaysSpent();
  if (failures) {
    std::fprintf(stderr, "%d failure(s)\n", failures);
    return 1;
  }
  std::puts("renewal_deferral_test: 5 cases passed");
  return 0;
}
