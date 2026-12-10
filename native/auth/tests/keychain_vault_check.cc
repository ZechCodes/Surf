// macOS-only, run by hand under a disposable macOS user account (it changes
// that user's keychain search list for the duration and can lock the login
// keychain). Not registered with ctest. Prints only pass/fail codes and counts,
// never stored values. Steps: docs/build/macos-sync-helper.md.
//
//   keychain-vault-check
//     Round-trips the production Keychain Vault on a throwaway profile id.
//     While it runs, a disposable decoy keychain holding an item with the same
//     service/account is placed first in the search list; the decoy item must
//     be unchanged at the end (the vault only touches the default keychain).
//
//   keychain-vault-check --lock-test <scan-dir>...
//     Opens the vault, saves, then locks the default keychain. Load and Save
//     of a random synthetic secret must both fail as secret_store_locked with
//     no unlock prompt, and no regular file under the scan dirs (existing
//     files included) may contain that secret. Leaves the saved item and
//     prints the profile id for --after-unlock.
//
//   keychain-vault-check --after-unlock <profile-id>
//     After `security unlock-keychain`: the item saved before the lock must
//     load unchanged. Then erases it.
#include "store.h"
#include <CoreFoundation/CoreFoundation.h>
#include <Security/Security.h>
#include <cstdlib>
#include <filesystem>
#include <fstream>
#include <functional>
#include <iostream>
#include <iterator>
#include <unistd.h>
#include <vector>
#pragma clang diagnostic push
#pragma clang diagnostic ignored "-Wdeprecated-declarations"
using namespace surf::auth;
namespace {
constexpr char kService[] = "org.surf.NativeAccount.v1";
struct CF {
  CFTypeRef p = nullptr;
  CF() = default;
  explicit CF(CFTypeRef v) : p(v) {}
  CF(const CF &) = delete;
  CF &operator=(const CF &) = delete;
  ~CF() {
    if (p)
      CFRelease(p);
  }
};
CFStringRef Str(const std::string &s) {
  auto *r = CFStringCreateWithCString(nullptr, s.c_str(), kCFStringEncodingUTF8);
  Require(r, "check_cf");
  return r;
}
std::string ErrorCode(const std::function<void()> &f) {
  try {
    f();
  } catch (const Error &e) {
    return e.what();
  }
  return "none";
}
// A disposable keychain first in the user search list, holding an item with
// the vault's service/account. Restores the search list and deletes itself.
class Decoy {
public:
  explicit Decoy(const std::string &profile) {
    path_ = std::filesystem::temp_directory_path() /
            ("surf-decoy-" + std::to_string(getpid()) + ".keychain-db");
    std::string password = "decoy-" + std::to_string(getpid());
    SecKeychainRef kc = nullptr;
    Require(SecKeychainCreate(path_.c_str(), UInt32(password.size()),
                              password.data(), false, nullptr,
                              &kc) == errSecSuccess,
            "check_decoy_create");
    keychain_.p = kc;
    CFArrayRef original = nullptr;
    Require(SecKeychainCopyDomainSearchList(kSecPreferencesDomainUser,
                                            &original) == errSecSuccess,
            "check_search_list");
    original_.p = original;
    CF list{CFArrayCreateMutableCopy(nullptr, 0, original)};
    CFArrayInsertValueAtIndex((CFMutableArrayRef)list.p, 0, kc);
    Require(SecKeychainSetDomainSearchList(kSecPreferencesDomainUser,
                                           (CFArrayRef)list.p) == errSecSuccess,
            "check_search_list");
    listed_ = true;
    CF add{Base(profile)}, data{Data()};
    CFDictionarySetValue((CFMutableDictionaryRef)add.p, kSecUseKeychain, kc);
    CFDictionarySetValue((CFMutableDictionaryRef)add.p, kSecValueData, data.p);
    Require(SecItemAdd((CFDictionaryRef)add.p, nullptr) == errSecSuccess,
            "check_decoy_add");
  }
  ~Decoy() {
    if (listed_)
      SecKeychainSetDomainSearchList(kSecPreferencesDomainUser,
                                     (CFArrayRef)original_.p);
    if (keychain_.p)
      SecKeychainDelete((SecKeychainRef)keychain_.p);
  }
  bool Unchanged(const std::string &profile) {
    CF q{Base(profile)}, list{CFArrayCreate(nullptr, &keychain_.p, 1,
                                            &kCFTypeArrayCallBacks)};
    auto *d = (CFMutableDictionaryRef)q.p;
    CFDictionarySetValue(d, kSecMatchSearchList, list.p);
    CFDictionarySetValue(d, kSecReturnData, kCFBooleanTrue);
    CFDictionarySetValue(d, kSecMatchLimit, kSecMatchLimitOne);
    CF found, expected{Data()};
    return SecItemCopyMatching(d, &found.p) == errSecSuccess && found.p &&
           CFEqual(found.p, expected.p);
  }

private:
  static CFMutableDictionaryRef Base(const std::string &profile) {
    auto *d = CFDictionaryCreateMutable(nullptr, 0,
                                        &kCFTypeDictionaryKeyCallBacks,
                                        &kCFTypeDictionaryValueCallBacks);
    Require(d, "check_cf");
    CF service{Str(kService)}, account{Str(profile)};
    CFDictionarySetValue(d, kSecClass, kSecClassGenericPassword);
    CFDictionarySetValue(d, kSecAttrService, service.p);
    CFDictionarySetValue(d, kSecAttrAccount, account.p);
    return d;
  }
  static CFDataRef Data() {
    static const char kDecoy[] = "{\"check\":\"decoy\"}";
    return CFDataCreate(nullptr, reinterpret_cast<const UInt8 *>(kDecoy),
                        CFIndex(sizeof kDecoy - 1));
  }
  std::filesystem::path path_;
  CF keychain_, original_;
  bool listed_ = false;
};
int RoundTrip() {
  const std::string profile = "surf-keychain-check-" + std::to_string(getpid());
  try {
    Decoy decoy(profile);
    auto vault = OpenSecretService(profile);
    Require(vault->Load().object().empty(), "check_not_empty_before_save");
    vault->Save(Json::Obj({{"check", "first"}}));
    Require(vault->Load().at("check").str() == "first", "check_load_first");
    vault->Save(Json::Obj({{"check", "replaced"}}));
    Require(vault->Load().at("check").str() == "replaced", "check_replace");
    Require(ErrorCode([&] {
              vault->Save(Json::Obj({{"check", std::string(512001, 'x')}}));
            }) == "vault_capacity",
            "check_capacity");
    Require(decoy.Unchanged(profile), "check_decoy_touched_by_save");
    vault->Erase();
    Require(vault->Load().object().empty(), "check_erase");
    vault->Erase();
    Require(decoy.Unchanged(profile), "check_decoy_touched_by_erase");
    std::cout << "keychain-vault-check: PASS (decoy keychain untouched)\n";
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
std::string Synthetic() {
  unsigned char b[16];
  arc4random_buf(b, sizeof b);
  std::string s = "surf-synthetic-";
  for (unsigned char c : b) {
    static const char hex[] = "0123456789abcdef";
    s += hex[c >> 4];
    s += hex[c & 15];
  }
  return s;
}
// Counts files scanned; sets `hit` if any contains `needle`.
size_t Scan(const std::vector<std::string> &dirs, const std::string &needle,
            bool &hit) {
  size_t files = 0;
  for (const auto &dir : dirs) {
    std::error_code ec;
    for (auto it = std::filesystem::recursive_directory_iterator(
             dir, std::filesystem::directory_options::skip_permission_denied,
             ec);
         !ec && it != std::filesystem::recursive_directory_iterator();
         it.increment(ec)) {
      if (!it->is_regular_file(ec))
        continue;
      std::ifstream in(it->path(), std::ios::binary);
      if (!in)
        continue;
      ++files;
      std::string body{std::istreambuf_iterator<char>(in), {}};
      if (body.find(needle) != std::string::npos)
        hit = true;
    }
    Require(!ec, "check_scan_failed");
  }
  return files;
}
int LockTest(const std::vector<std::string> &dirs) {
  const std::string profile = "surf-keychain-lock-" + std::to_string(getpid());
  try {
    Require(!dirs.empty(), "check_no_scan_dirs");
    auto vault = OpenSecretService(profile);
    vault->Save(Json::Obj({{"check", "kept"}}));
    SecKeychainRef kc = nullptr;
    Require(SecKeychainCopyDefault(&kc) == errSecSuccess && kc,
            "check_default");
    CF held{kc};
    Require(SecKeychainLock(kc) == errSecSuccess, "check_lock");
    const std::string secret = Synthetic();
    auto load = ErrorCode([&] { vault->Load(); });
    auto save = ErrorCode([&] { vault->Save(Json::Obj({{"check", secret}})); });
    Require(load == "secret_store_locked", "check_locked_load");
    Require(save == "secret_store_locked", "check_locked_save");
    bool hit = false;
    size_t files = Scan(dirs, secret, hit);
    Require(!hit, "check_plaintext_fallback");
    std::cout << "keychain-vault-check --lock-test: PASS (locked load/save "
                 "refused; synthetic secret absent from "
              << files << " files in " << dirs.size()
              << " scan dirs)\nafter unlocking run: keychain-vault-check "
                 "--after-unlock "
              << profile << '\n';
    return 0;
  } catch (const Error &e) {
    std::cout << "keychain-vault-check --lock-test: FAIL " << e.what() << '\n';
    return 1;
  }
}
int AfterUnlock(const std::string &profile) {
  try {
    auto vault = OpenSecretService(profile);
    Require(vault->Load().at("check").str() == "kept", "check_kept_after_unlock");
    vault->Erase();
    std::cout << "keychain-vault-check --after-unlock: PASS\n";
    return 0;
  } catch (const Error &e) {
    std::cout << "keychain-vault-check --after-unlock: FAIL " << e.what()
              << '\n';
    return 1;
  }
}
} // namespace
int main(int argc, char **argv) {
  std::vector<std::string> args(argv + 1, argv + argc);
  if (args.empty())
    return RoundTrip();
  if (args[0] == "--lock-test")
    return LockTest({args.begin() + 1, args.end()});
  if (args[0] == "--after-unlock" && args.size() == 2)
    return AfterUnlock(args[1]);
  std::cerr << "usage: keychain-vault-check [--lock-test <scan-dir>... | "
               "--after-unlock <profile-id>]\n";
  return 2;
}
#pragma clang diagnostic pop
