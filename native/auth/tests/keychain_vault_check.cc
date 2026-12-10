// macOS-only, run by hand: round-trips the production Keychain Vault on a
// throwaway profile id in the user's login keychain, then erases it. Prints
// only pass/fail codes, never stored values. Not registered with ctest because
// it writes to the real login keychain.
#include "store.h"
#include <iostream>
#include <unistd.h>
using namespace surf::auth;
int main() {
  const std::string profile = "surf-keychain-check-" + std::to_string(getpid());
  try {
    auto vault = OpenSecretService(profile);
    Require(vault->Load().object().empty(), "check_not_empty_before_save");
    vault->Save(Json::Obj({{"check", "first"}}));
    Require(vault->Load().at("check").str() == "first", "check_load_first");
    vault->Save(Json::Obj({{"check", "replaced"}}));
    Require(vault->Load().at("check").str() == "replaced", "check_replace");
    bool capped = false;
    try {
      vault->Save(Json::Obj({{"check", std::string(512001, 'x')}}));
    } catch (const Error &e) {
      capped = std::string(e.what()) == "vault_capacity";
    }
    Require(capped, "check_capacity");
    vault->Erase();
    Require(vault->Load().object().empty(), "check_erase");
    vault->Erase();
    std::cout << "keychain-vault-check: PASS\n";
    return 0;
  } catch (const Error &e) {
    try {
      OpenSecretService(profile)->Erase();
    } catch (...) {
    }
    std::cout << "keychain-vault-check: FAIL " << e.what() << '\n';
    return 1;
  }
}
