#pragma once
// The macOS vault's interaction policy, kept free of Apple headers so it is
// unit-tested on every platform (tests/keychain_policy_test.cc).
//
// Every Keychain operation runs exactly once, with Keychain user interaction
// disallowed for its whole duration. There is no retry and no path that
// enables interaction, so the helper never shows an unlock or access prompt:
// - success and other statuses are returned unchanged;
// - "interaction required" fails closed as secret_store_locked when the
//   keychain is locked at that moment, and otherwise as
//   secret_store_unavailable (for example an item whose access list does not
//   trust this helper binary). An earlier unlocked status grants nothing.
#include "json.h"
namespace surf::auth::keychain {
// errSecInteractionNotAllowed; store_mac.cc static_asserts the match.
constexpr int kInteractionNotAllowed = -25308;
// Restores the caller's interaction setting on every exit, including throws.
template <class Get, class Set> class NoInteraction {
public:
  NoInteraction(Get get, Set set) : set_(set) {
    Require(get(previous_) && set_(false), "secret_store_unavailable");
  }
  ~NoInteraction() { set_(previous_); }
  NoInteraction(const NoInteraction &) = delete;
  NoInteraction &operator=(const NoInteraction &) = delete;

private:
  Set set_;
  bool previous_ = true;
};
// get(bool &allowed) -> bool ok; set(bool allowed) -> bool ok;
// op() -> int status; locked() -> bool.
template <class Get, class Set, class Op, class Locked>
int RunNoninteractive(Get get, Set set, Op op, Locked locked) {
  int status;
  {
    NoInteraction<Get, Set> guard(get, set);
    status = op();
  }
  if (status != kInteractionNotAllowed)
    return status;
  if (locked())
    throw Error("secret_store_locked");
  throw Error("secret_store_unavailable");
}
} // namespace surf::auth::keychain
