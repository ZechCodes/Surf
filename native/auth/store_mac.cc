// macOS Vault: one generic-password item per profile in the user's default
// (login) keychain. Same service name, profile key, value encoding, capacity
// and error codes as the libsecret Vault in store.cc. The file-based keychain
// is used because the data-protection keychain needs a team-signed
// keychain-access-groups entitlement. The item ACL trusts the creating helper;
// Keychain itself asks the user when a different binary reads the item.
#include "store.h"
#include <CoreFoundation/CoreFoundation.h>
#include <Security/Security.h>
#include <memory>
namespace surf::auth {
namespace {
constexpr char kService[] = "org.surf.NativeAccount.v1";
constexpr char kLabel[] = "Surf encrypted history account";
struct CF {
  CFTypeRef p = nullptr;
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
[[noreturn]] void Fail(OSStatus s, const char *fallback) {
  if (s == errSecInteractionNotAllowed)
    throw Error("secret_store_locked");
  throw Error(fallback);
}
class KeychainVault final : public Vault {
public:
  explicit KeychainVault(std::string profile) : profile_(std::move(profile)) {
    // A missing default keychain fails before any account state is touched.
    SecKeychainRef keychain = nullptr;
#pragma clang diagnostic push
#pragma clang diagnostic ignored "-Wdeprecated-declarations"
    OSStatus s = SecKeychainCopyDefault(&keychain);
    if (s == errSecSuccess && keychain) {
      SecKeychainStatus status = 0;
      OSStatus ss = SecKeychainGetStatus(keychain, &status);
      CFRelease(keychain);
      Require(ss == errSecSuccess, "secret_store_unavailable");
      if (!(status & kSecUnlockStateStatus))
        throw Error("secret_store_locked");
      return;
    }
#pragma clang diagnostic pop
    if (keychain)
      CFRelease(keychain);
    throw Error("secret_store_missing");
  }
  Json Load() override {
    CF query{Query()};
    auto *q = (CFMutableDictionaryRef)query.p;
    CFDictionarySetValue(q, kSecReturnData, kCFBooleanTrue);
    CFDictionarySetValue(q, kSecMatchLimit, kSecMatchLimitOne);
    CF data;
    OSStatus s = SecItemCopyMatching(q, &data.p);
    if (s == errSecItemNotFound)
      return Json::Object{};
    if (s != errSecSuccess)
      Fail(s, "secret_store_unavailable");
    Require(data.p && CFGetTypeID(data.p) == CFDataGetTypeID(),
            "secret_store_unavailable");
    auto *bytes = (CFDataRef)data.p;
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
    CF query{Query()};
    CF update{CFDictionaryCreateMutable(nullptr, 0,
                                        &kCFTypeDictionaryKeyCallBacks,
                                        &kCFTypeDictionaryValueCallBacks)};
    Require(update.p, "secret_store_write_failed");
    CFDictionarySetValue((CFMutableDictionaryRef)update.p, kSecValueData,
                         data.p);
    OSStatus s = SecItemUpdate((CFDictionaryRef)query.p,
                               (CFDictionaryRef)update.p);
    if (s == errSecItemNotFound) {
      auto *add = (CFMutableDictionaryRef)query.p;
      CF label{Str(kLabel)};
      CFDictionarySetValue(add, kSecAttrLabel, label.p);
      CFDictionarySetValue(add, kSecValueData, data.p);
      s = SecItemAdd(add, nullptr);
    }
    if (s != errSecSuccess)
      Fail(s, "secret_store_write_failed");
  }
  void Erase() override {
    CF query{Query()};
    OSStatus s = SecItemDelete((CFDictionaryRef)query.p);
    if (s != errSecSuccess && s != errSecItemNotFound)
      Fail(s, "secret_store_unavailable");
  }

private:
  CFMutableDictionaryRef Query() {
    auto *q = CFDictionaryCreateMutable(nullptr, 0,
                                        &kCFTypeDictionaryKeyCallBacks,
                                        &kCFTypeDictionaryValueCallBacks);
    Require(q, "secret_store_unavailable");
    CF service{Str(kService)}, account{Str(profile_)};
    CFDictionarySetValue(q, kSecClass, kSecClassGenericPassword);
    CFDictionarySetValue(q, kSecAttrService, service.p);
    CFDictionarySetValue(q, kSecAttrAccount, account.p);
    return q;
  }
  std::string profile_;
};
} // namespace
std::unique_ptr<Vault> OpenSecretService(const std::string &p) {
  return std::make_unique<KeychainVault>(p);
}
} // namespace surf::auth
