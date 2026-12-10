// Copyright 2026 Surf. SPDX-License-Identifier: BSD-3-Clause
#include "chrome/browser/surf/sync/surf_sync_runner.h"

#include <optional>
#include <utility>
#include <vector>

#include "components/history/core/browser/history_database.h"
#include "native/sync/client.h"
#include "native/sync/helper_ports.h"
#include "native/sync/json.h"
#include "native/sync/store_history.h"
#include "surf/native/history/chromium_database.h"
#include "surf/native/history/chromium_history.h"

namespace surf::sync_runner {
namespace {

using sync::Json;

// The Chromium History port. Every call constructs the accepted #7 adapter on
// the HistoryBackend sequence (README: "Every port call must run on the
// HistoryBackend task runner") and returns before the next helper call, so a
// seal or acknowledgement is durably committed by ChromiumHistory::Run
// (savepoint + CommitSurfChanges) before the client continues.
class BackendHistory final : public sync::History {
 public:
  BackendHistory(const OnHistory& on_history, const Current& current)
      : on_history_(on_history), current_(current) {}

  // True when a SetAuthority was refused because `current` answered false.
  bool stale() const { return stale_; }

  bool Generation(int64_t* generation) override {
    return Hop([&](sync::History& h) { return h.Generation(generation); });
  }
  bool Cursor(int64_t* cursor) override {
    return Hop([&](sync::History& h) { return h.Cursor(cursor); });
  }
  bool SetAuthority(const sync::Authority& authority) override {
    // The durable boundary: checked on the History sequence immediately
    // before the commit, so an account action that started first refuses it,
    // and one that starts after it posts its Suspend behind it.
    return Hop([&](sync::History& h) {
      if (current_ && !current_()) {
        stale_ = true;
        return false;
      }
      return h.SetAuthority(authority);
    });
  }
  bool Suspend() override {
    return Hop([&](sync::History& h) { return h.Suspend(); });
  }
  bool Refence(const sync::Authority& authority) override {
    return Hop([&](sync::History& h) { return h.Refence(authority); });
  }
  bool Pending(std::vector<sync::Intent>* intents) override {
    return Hop([&](sync::History& h) { return h.Pending(intents); });
  }
  bool BeginSeal(const sync::Intent& intent) override {
    return Hop([&](sync::History& h) { return h.BeginSeal(intent); });
  }
  bool Seal(const sync::Intent& intent, const std::string& wire) override {
    return Hop([&](sync::History& h) { return h.Seal(intent, wire); });
  }
  bool Unconfirmed(std::vector<sync::Sealed>* sealed) override {
    return Hop([&](sync::History& h) { return h.Unconfirmed(sealed); });
  }
  bool Confirmed(const std::string& op) override {
    return Hop([&](sync::History& h) { return h.Confirmed(op); });
  }
  bool Uploadable(int64_t after, std::vector<sync::Intent>* intents) override {
    return Hop([&](sync::History& h) { return h.Uploadable(after, intents); });
  }
  bool Outstanding(sync::Backlog* backlog) override {
    return Hop([&](sync::History& h) { return h.Outstanding(backlog); });
  }
  bool Acknowledge(const std::vector<sync::Receipt>& receipts) override {
    return Hop([&](sync::History& h) { return h.Acknowledge(receipts); });
  }
  bool ApplyPage(const sync::Authority& authority,
                 const std::vector<sync::Change>& changes,
                 int64_t expected,
                 int64_t next) override {
    return Hop([&](sync::History& h) {
      return h.ApplyPage(authority, changes, expected, next);
    });
  }
  // README: the Chromium decoder is DecodeVerifiedRecord (GURL canonical form
  // and sensitive-URL checks). Pure; runs on the worker.
  std::optional<sync::Record> Decode(const std::string& entity,
                                     const std::string& device,
                                     int64_t revision,
                                     const std::string& plaintext) override {
    return Verified(entity, device, revision, plaintext);
  }

  static std::optional<sync::Record> Verified(const std::string& entity,
                                              const std::string& device,
                                              int64_t revision,
                                              const std::string& plaintext) {
    std::optional<history::Record> r =
        history::DecodeVerifiedRecord(entity, device, revision, plaintext);
    if (!r)
      return std::nullopt;
    sync::Record out;
    out.entity = r->entity;
    out.navigation = r->navigation;
    out.url = r->url;
    out.title = r->title;
    out.time = r->time;
    out.transition = r->transition;
    out.redirects = r->redirects;
    out.payload = r->payload;
    out.device = r->device;
    out.revision = r->revision;
    return out;
  }

  // Runs `port` against the #7 store; History sequence only.
  static bool OnStore(::history::HistoryBackend& backend,
                      ::history::HistoryDatabase& db,
                      const std::function<bool(sync::History&)>& port) {
    bool result = false;
    try {
        history::ChromiumHistory chromium(backend, db);
        history::ChromiumDatabase database(db.GetSurfDatabase());
        sync::StoreHistory store(
            chromium.store(), database,
            [&chromium](const std::function<bool()>& body) {
              // No exception may cross ChromiumHistory::Run (built without
              // exceptions): a throw inside the body is a failed change, which
              // Run rolls back to its savepoint.
              return chromium.Run([&body](history::Store&) {
                try {
                  return body();
                } catch (...) {
                  return false;
                }
              });
            },
            &Verified);
        result = port(store);
      } catch (...) {
        result = false;
      }
    return result;
  }

 private:
  bool Hop(const std::function<bool(sync::History&)>& port) {
    bool result = false;
    const bool ran = on_history_([&](::history::HistoryBackend& backend,
                                     ::history::HistoryDatabase& db) {
      result = OnStore(backend, db, port);
    });
    return ran && result;
  }

  const OnHistory& on_history_;
  const Current& current_;
  bool stale_ = false;
};

Json CallJson(const CallHelper& call, const Json& request) {
  HelperReply reply = call(sync::Canonical(request));
  if (!reply.ok)
    throw sync::Error(reply.error.empty() ? "account_helper_unavailable"
                                          : reply.error);
  return sync::Parse(reply.result_json);
}

}  // namespace

Round RunRound(const CallHelper& call,
               const OnHistory& on_history,
               const Current& current,
               const std::function<HelperReply()>& refresh) {
  Round out;
  try {
    BackendHistory history(on_history, current);
    const auto run = [&]() {
      // A fresh client and ports per pass: nothing from the first pass's
      // status, generation or fence carries into the renewed round.
      sync::HelperPorts ports(
          [&call](const Json& request) { return CallJson(call, request); });
      sync::Client client(history, ports, ports);
      return client.Sync();
    };
    sync::Report report = run();
    if (refresh && report.state == "stopped" &&
        report.code == "invalid_token") {
      const HelperReply renewed = refresh();
      if (renewed.ok) {
        out.refresh = "ok";
        report = run();
      } else if (renewed.error == "refresh_deferred") {
        out.refresh = "deferred";  // Not sent; still invalid_token.
      } else if (renewed.error == "refresh_spent") {
        out.refresh = "spent";
      } else {
        out.refresh = "failed";
        report.code = renewed.error.empty() ? "refresh_failed" : renewed.error;
      }
    }
    out.state = report.state;
    out.code = report.code;
    out.retry_after_ms = report.retry_after_ms;
    out.report_json = sync::Canonical(report.ToJson());
  } catch (...) {
    const std::string attempted = out.refresh;
    out = Round();
    out.state = "stopped";
    out.code = "client_error";
    out.refresh = attempted;
  }
  return out;
}

Bound Bind(const CallHelper& call,
           const OnHistory& on_history,
           const ExpectedAuthority& expected,
           const Current& current) {
  Bound out;
  try {
    BackendHistory history(on_history, current);
    sync::HelperPorts ports(
        [&call](const Json& request) { return CallJson(call, request); });
    // Mirrors the local prefix of sync::Client::Round (client.cc): every
    // path that does not end with an enabled, refenced authority suspends
    // capture, as Round's Suspended() does.
    const auto fail = [&history, &out](std::string code) {
      out.ok = false;
      out.code = history.Suspend() ? std::move(code) : "suspend_failed";
      return out;
    };
    // "" when `status` is enrolled, ready and exactly `expected`.
    const auto mismatch = [&expected](const sync::AccountStatus& status)
        -> std::string {
      if (!status.enrolled)
        return "not_enrolled";
      if (expected.authority_generation < 1 ||
          expected.authority_generation > 9007199254740991LL ||
          status.account != expected.account ||
          status.stream != expected.stream ||
          status.device != expected.device ||
          status.authority_generation != expected.authority_generation)
        return "authority_changed";
      if (!status.ready)
        return "disabled";
      return "";
    };
    sync::AccountStatus status;
    try {
      status = ports.Status();
    } catch (const sync::Error& e) {
      return fail(e.what());
    }
    int64_t generation = 0;
    if (!history.Generation(&generation))
      return fail("history_unavailable");
    if (std::string code = mismatch(status); !code.empty())
      return fail(std::move(code));
    const sync::Authority authority{status.account,
                                    status.stream,
                                    status.device,
                                    std::to_string(status.authority_generation),
                                    generation,
                                    status.ready};
    if (!history.SetAuthority(authority))
      return fail(history.stale() ? "account_changed" : "authority_refused");
    if (!history.Refence(authority))
      return fail("refence_failed");
    // An extra check only; ordering comes from `current` at the commit and
    // the caller's epoch re-check before it reports ready.
    try {
      if (std::string code = mismatch(ports.Status()); !code.empty())
        return fail(std::move(code));
    } catch (const sync::Error& e) {
      return fail(e.what());
    }
    out.ok = true;
    out.code.clear();
  } catch (...) {
    out = Bound();
    out.code = "client_error";
  }
  return out;
}

HistoryWork SuspendCaptureWork() {
  return [](::history::HistoryBackend& backend,
            ::history::HistoryDatabase& db) {
    BackendHistory::OnStore(backend, db,
                            [](sync::History& h) { return h.Suspend(); });
  };
}

int64_t Backoff(int attempt, double unit, int64_t retry_after_ms) {
  return sync::BackoffMs(attempt, unit, retry_after_ms);
}

}  // namespace surf::sync_runner
