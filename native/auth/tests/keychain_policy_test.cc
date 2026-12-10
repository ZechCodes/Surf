// The macOS vault's interaction policy against a fake Keychain, on every
// platform. The fake records the interaction setting each operation ran under.
#include "keychain_policy.h"
#include <iostream>
#include <stdexcept>
#include <string>
using namespace surf::auth;
using keychain::kInteractionNotAllowed;
using keychain::RunNoninteractive;
int checks = 0;
void Check(bool b, const char *what) {
  ++checks;
  if (!b)
    throw std::runtime_error(what);
}
struct FakeKeychain {
  bool allowed = true;  // process-wide interaction setting
  bool locked = false;
  bool lock_after_status_check = false; // the race: lock right after a check
  bool get_ok = true, set_ok = true;
  int calls = 0;            // operations run
  int interactive_calls = 0; // operations run while interaction was allowed
  // Runs an operation through the policy; `during` may change the fake while
  // the operation runs (for example a lock), `status` is what it returns.
  template <class During> int Run(int status, During during) {
    return RunNoninteractive(
        [this](bool &v) {
          v = allowed;
          return get_ok;
        },
        [this](bool v) {
          if (!set_ok)
            return false;
          allowed = v;
          return true;
        },
        [&] {
          ++calls;
          if (allowed)
            ++interactive_calls;
          during(*this);
          return status;
        },
        [this] {
          bool was = locked;
          if (lock_after_status_check)
            locked = true;
          return was;
        });
  }
  int Run(int status) {
    return Run(status, [](FakeKeychain &) {});
  }
};
std::string Code(FakeKeychain &k, int status,
                 void (*during)(FakeKeychain &) = [](FakeKeychain &) {}) {
  try {
    k.Run(status, during);
  } catch (const Error &e) {
    return e.what();
  }
  return "returned";
}
int main() {
  try {
    {
      FakeKeychain k;
      Check(k.Run(0) == 0, "success_returned");
      Check(k.calls == 1 && k.interactive_calls == 0, "success_noninteractive");
      Check(k.allowed, "success_restores_setting");
    }
    {
      FakeKeychain k;
      Check(k.Run(-25300) == -25300, "other_status_unchanged");
      Check(k.calls == 1 && k.interactive_calls == 0, "other_status_once");
    }
    {
      // Unlocked when the operation reports interaction required (an access
      // list that does not trust this binary): fail closed, no retry.
      FakeKeychain k;
      Check(Code(k, kInteractionNotAllowed) == "secret_store_unavailable",
            "unlocked_interaction_unavailable");
      Check(k.calls == 1 && k.interactive_calls == 0, "unlocked_no_retry");
      Check(k.allowed, "unlocked_restores_setting");
    }
    {
      // The keychain was unlocked when the vault opened and locks while the
      // operation runs, before the retry decision: locked, no interactive call.
      FakeKeychain k;
      Check(Code(k, kInteractionNotAllowed,
                 [](FakeKeychain &f) { f.locked = true; }) ==
                "secret_store_locked",
            "lock_before_decision_locked");
      Check(k.calls == 1 && k.interactive_calls == 0,
            "lock_before_decision_no_interactive_call");
      Check(k.allowed, "lock_restores_setting");
    }
    {
      // The reviewed race: the status check still reports unlocked and the
      // keychain locks immediately after it. No call may then run with
      // interaction allowed.
      FakeKeychain k;
      k.lock_after_status_check = true;
      Check(Code(k, kInteractionNotAllowed) == "secret_store_unavailable",
            "lock_after_check_unavailable");
      Check(k.calls == 1 && k.interactive_calls == 0,
            "lock_after_check_no_interactive_call");
    }
    {
      // Locked before the operation starts.
      FakeKeychain k;
      k.locked = true;
      Check(Code(k, kInteractionNotAllowed) == "secret_store_locked",
            "already_locked");
      Check(k.calls == 1 && k.interactive_calls == 0, "already_locked_once");
    }
    {
      // A caller that had interaction off keeps it off.
      FakeKeychain k;
      k.allowed = false;
      Check(k.Run(0) == 0 && !k.allowed, "previous_off_kept");
    }
    {
      // If interaction cannot be turned off, nothing runs.
      FakeKeychain k;
      k.set_ok = false;
      Check(Code(k, 0) == "secret_store_unavailable" && k.calls == 0,
            "set_failure_runs_nothing");
      FakeKeychain g;
      g.get_ok = false;
      Check(Code(g, 0) == "secret_store_unavailable" && g.calls == 0,
            "get_failure_runs_nothing");
    }
    {
      // An operation that throws still restores the setting.
      FakeKeychain k;
      std::string code = "returned";
      try {
        k.Run(0, [](FakeKeychain &) { throw Error("secret_store_write_failed"); });
      } catch (const Error &e) {
        code = e.what();
      }
      Check(code == "secret_store_write_failed" && k.allowed,
            "throw_restores_setting");
    }
    std::cout << "keychain-policy-tests: " << checks << " checks passed\n";
    return 0;
  } catch (const std::exception &e) {
    std::cerr << "keychain-policy-tests: FAIL " << e.what() << "\n";
    return 1;
  }
}
