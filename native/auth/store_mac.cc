// macOS Vault: one generic-password item per profile in the user's default
// (login) keychain. Same service name, profile key, value encoding, capacity
// and error codes as the libsecret Vault in store.cc. The file-based keychain
// is used because the data-protection keychain needs a team-signed
// keychain-access-groups entitlement.
//
// Scope: the vault keeps the default keychain it checked when it opened. Every
// lookup is restricted to that keychain (kSecMatchSearchList), Add targets it
// (kSecUseKeychain), and Update/Delete act on the exact item ref found there.
// An item with the same service/account in another keychain is never touched.
//
// Interaction policy, enforced on every operation, not only at open:
// - Each Keychain call runs first with user interaction disallowed.
// - If that needs interaction and the keychain is locked (including a lock
//   during the OAuth wait), the operation fails as secret_store_locked. The
//   helper never shows an unlock prompt.
// - If the keychain is unlocked, the only interaction left is the item's
//   access-control confirmation for a changed helper binary (an ad-hoc-signed
//   rebuild or update). That one prompt is intentionally allowed: the call is
//   retried once with interaction allowed. Denying it fails closed.
#include "store.h"
#include <CoreFoundation/CoreFoundation.h>
#include <Security/Security.h>
#include <memory>
#pragma clang diagnostic push
#pragma clang diagnostic ignored "-Wdeprecated-declarations"
namespace surf::auth {
namespace {
constexpr char kService[] = "org.surf.NativeAccount.v1";
constexpr char kLabel[] = "Surf encrypted history account";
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
  auto *r = CFStringCreateWithBytes(nullptr,
                                    reinterpret_cast<const UInt8 *>(s.data()),
                                    CFIndex(s.size()), kCFStringEncodingUTF8,
                                    false);
  Require(r, "secret_store_unavailable");
  return r;
}
CFMutableDictionaryRef Dict() {
  auto *d = CFDictionaryCreateMutable(nullptr, 0,
                                      &kCFTypeDictionaryKeyCallBacks,
                                      &kCFTypeDictionaryValueCallBacks);
  Require(d, "secret_store_unavailable");
  return d;
}
// Disallows Keychain UI for this (single-threaded) helper process while in
// scope, restoring the previous setting afterwards.
class NoInteraction {
public:
  NoInteraction() {
    Require(SecKeychainGetUserInteractionAllowed(&previous_) == errSecSuccess &&
                SecKeychainSetUserInteractionAllowed(false) == errSecSuccess,
            "secret_store_unavailable");
  }
  ~NoInteraction() { SecKeychainSetUserInteractionAllowed(previous_); }

private:
  Boolean previous_ = true;
};
// errSecInteractionNotAllowed never reaches here: Run() maps it.
[[noreturn]] void Fail(OSStatus, const char *fallback) { throw Error(fallback); }
class KeychainVault final : public Vault {
public:
  explicit KeychainVault(std::string profile) : profile_(std::move(profile)) {
    SecKeychainRef keychain = nullptr;
    OSStatus s = SecKeychainCopyDefault(&keychain);
    if (s != errSecSuccess || !keychain) {
      if (keychain)
        CFRelease(keychain);
      throw Error("secret_store_missing");
    }
    keychain_.p = keychain;
    if (Locked())
      throw Error("secret_store_locked");
  }
  Json Load() override {
    CF result;
    OSStatus s = Run([&] {
      CF q{Query()};
      auto *d = (CFMutableDictionaryRef)q.p;
      CFDictionarySetValue(d, kSecReturnData, kCFBooleanTrue);
      CFDictionarySetValue(d, kSecReturnRef, kCFBooleanTrue);
      CFDictionarySetValue(d, kSecMatchLimit, kSecMatchLimitOne);
      if (result.p) {
        CFRelease(result.p);
        result.p = nullptr;
      }
      return SecItemCopyMatching(d, &result.p);
    });
    if (s == errSecItemNotFound)
      return Json::Object{};
    if (s != errSecSuccess)
      Fail(s, "secret_store_unavailable");
    Require(result.p && CFGetTypeID(result.p) == CFDictionaryGetTypeID(),
            "secret_store_unavailable");
    auto *found = (CFDictionaryRef)result.p;
    RequireSelected(CFDictionaryGetValue(found, kSecValueRef));
    auto *data = CFDictionaryGetValue(found, kSecValueData);
    Require(data && CFGetTypeID(data) == CFDataGetTypeID(),
            "secret_store_unavailable");
    auto *bytes = (CFDataRef)data;
    auto len = CFDataGetLength(bytes);
    Require(len >= 0 && len <= 512000, "vault_capacity");
    std::string text(reinterpret_cast<const char *>(CFDataGetBytePtr(bytes)),
                     size_t(len));
    return Parse(text);
  }
  void Save(const Json &value) override {
    auto text = Canonical(value);
    Require(text.size() <= 512000, "vault_capacity");
    CF data{CFDataCreate(nullptr, reinterpret_cast<const UInt8 *>(text.data()),
                         CFIndex(text.size()))};
    Require(data.p, "secret_store_write_failed");
    CF item;
    OSStatus s = FindRef(item);
    if (s == errSecSuccess) {
      CF match{ItemQuery(item.p)}, update{Dict()};
      CFDictionarySetValue((CFMutableDictionaryRef)update.p, kSecValueData,
                           data.p);
      s = Run([&] {
        return SecItemUpdate((CFDictionaryRef)match.p,
                             (CFDictionaryRef)update.p);
      });
    } else if (s == errSecItemNotFound) {
      CF add{Dict()}, service{Str(kService)}, account{Str(profile_)},
          label{Str(kLabel)};
      auto *d = (CFMutableDictionaryRef)add.p;
      CFDictionarySetValue(d, kSecClass, kSecClassGenericPassword);
      CFDictionarySetValue(d, kSecAttrService, service.p);
      CFDictionarySetValue(d, kSecAttrAccount, account.p);
      CFDictionarySetValue(d, kSecAttrLabel, label.p);
      CFDictionarySetValue(d, kSecUseKeychain, keychain_.p);
      CFDictionarySetValue(d, kSecValueData, data.p);
      s = Run([&] { return SecItemAdd(d, nullptr); });
    }
    if (s != errSecSuccess)
      Fail(s, "secret_store_write_failed");
  }
  void Erase() override {
    CF item;
    OSStatus s = FindRef(item);
    if (s == errSecSuccess) {
      CF match{ItemQuery(item.p)};
      s = Run([&] { return SecItemDelete((CFDictionaryRef)match.p); });
    }
    if (s != errSecSuccess && s != errSecItemNotFound)
      Fail(s, "secret_store_unavailable");
  }

private:
  bool Locked() {
    SecKeychainStatus status = 0;
    Require(SecKeychainGetStatus((SecKeychainRef)keychain_.p, &status) ==
                errSecSuccess,
            "secret_store_unavailable");
    return !(status & kSecUnlockStateStatus);
  }
  // The interaction policy described at the top of this file.
  template <class Op> OSStatus Run(Op op) {
    OSStatus s;
    {
      NoInteraction no_ui;
      s = op();
    }
    if (s != errSecInteractionNotAllowed)
      return s;
    if (Locked())
      throw Error("secret_store_locked");
    return op();
  }
  // Class, service, account, restricted to the selected keychain.
  CFMutableDictionaryRef Query() {
    auto *q = Dict();
    CF service{Str(kService)}, account{Str(profile_)};
    CF list{CFArrayCreate(nullptr, &keychain_.p, 1, &kCFTypeArrayCallBacks)};
    Require(list.p, "secret_store_unavailable");
    CFDictionarySetValue(q, kSecClass, kSecClassGenericPassword);
    CFDictionarySetValue(q, kSecAttrService, service.p);
    CFDictionarySetValue(q, kSecAttrAccount, account.p);
    CFDictionarySetValue(q, kSecMatchSearchList, list.p);
    return q;
  }
  // The exact item, so Update/Delete cannot reach a same-named item elsewhere.
  CFMutableDictionaryRef ItemQuery(CFTypeRef item) {
    auto *q = Dict();
    CFDictionarySetValue(q, kSecClass, kSecClassGenericPassword);
    CFDictionarySetValue(q, kSecValueRef, item);
    return q;
  }
  // Finds the item's ref (attributes only, so no access prompt) in the
  // selected keychain.
  OSStatus FindRef(CF &item) {
    OSStatus s = Run([&] {
      CF q{Query()};
      auto *d = (CFMutableDictionaryRef)q.p;
      CFDictionarySetValue(d, kSecReturnRef, kCFBooleanTrue);
      CFDictionarySetValue(d, kSecMatchLimit, kSecMatchLimitOne);
      if (item.p) {
        CFRelease(item.p);
        item.p = nullptr;
      }
      return SecItemCopyMatching(d, &item.p);
    });
    if (s == errSecSuccess)
      RequireSelected(item.p);
    return s;
  }
  // Defence in depth: the found item must live in the selected keychain.
  void RequireSelected(CFTypeRef item) {
    Require(item, "secret_store_unavailable");
    SecKeychainRef owner = nullptr;
    OSStatus s = SecKeychainItemCopyKeychain((SecKeychainItemRef)item, &owner);
    CF held{owner};
    Require(s == errSecSuccess && owner && CFEqual(owner, keychain_.p),
            "secret_store_unavailable");
  }
  std::string profile_;
  CF keychain_;
};
} // namespace
std::unique_ptr<Vault> OpenSecretService(const std::string &p) {
  return std::make_unique<KeychainVault>(p);
}
} // namespace surf::auth
#pragma clang diagnostic pop
