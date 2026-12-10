#ifndef CHROME_BROWSER_SURF_ACCOUNT_SURF_ACCOUNT_CLIENT_H_
#define CHROME_BROWSER_SURF_ACCOUNT_SURF_ACCOUNT_CLIENT_H_
#include <string>

#include "base/functional/callback_forward.h"
#include "base/values.h"
class Profile;
namespace surf {
// Who sends an action. kUser (the account UI and any other browser caller) is
// announced to AccountActionObservers; kService is an observer's own action
// (history sync's status, sync_*, seal_*, open_history and refresh), which
// that observer orders itself and which is never announced.
enum class AccountActionOrigin { kUser, kService };
// Privileged browser API only. Never expose through WebUI, extensions or pages.
// Call on UI sequence; completion returns there. History adapters post to their
// DB sequence and atomically check authority_generation before committing.
void RequestAccountAction(
    Profile *profile, base::DictValue request,
    base::OnceCallback<void(base::DictValue)> callback,
    AccountActionOrigin origin = AccountActionOrigin::kUser);

// Ordering hook for profile state derived from account actions (#44 history
// sync binding). Every kUser RequestAccountAction for a regular profile calls
// OnAccountActionStarted synchronously on the UI sequence before anything is
// sent to the helper, and OnAccountActionFinished on the UI sequence at most
// once, immediately before the caller's final callback (which still runs
// exactly once with the unchanged reply, as before). Finished is skipped only
// when the profile was destroyed meanwhile (its observers are gone with it).
// `action` is request["action"], or empty. Observers filter by profile and
// action; they must not call RequestAccountAction re-entrantly from either.
class AccountActionObserver {
public:
  virtual void OnAccountActionStarted(Profile *profile,
                                      const std::string &action) = 0;
  virtual void OnAccountActionFinished(Profile *profile,
                                       const std::string &action) = 0;

protected:
  virtual ~AccountActionObserver() = default;
};
// UI sequence only. An observer must be removed before it is destroyed.
void AddAccountActionObserver(AccountActionObserver *observer);
void RemoveAccountActionObserver(AccountActionObserver *observer);
} // namespace surf
#endif
