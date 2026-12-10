#include "crypto.h"
#include <algorithm>
#include <memory>
#include <openssl/evp.h>
#include <openssl/hpke.h>
#include <openssl/kdf.h>
#include <openssl/rand.h>
#include <regex>
namespace surf::auth {
namespace {
template <class T, void (*F)(T *)>
using Owned = std::unique_ptr<T, decltype(F)>;
using Key = Owned<EVP_PKEY, EVP_PKEY_free>;
Key Private(const Bytes &seed, bool x = false) {
  Require(seed.size() == 32, "invalid_key");
  Key k(EVP_PKEY_new_raw_private_key(x ? EVP_PKEY_X25519 : EVP_PKEY_ED25519,
                                     nullptr, seed.data(), seed.size()),
        EVP_PKEY_free);
  Require(bool(k), "crypto_failed");
  return k;
}
constexpr OSSL_HPKE_SUITE suite{OSSL_HPKE_KEM_ID_X25519,
                                OSSL_HPKE_KDF_ID_HKDF_SHA256,
                                OSSL_HPKE_AEAD_ID_AES_GCM_256};
} // namespace
Bytes BytesOf(const std::string &s) { return Bytes(s.begin(), s.end()); }
std::string Text(const Bytes &b) { return std::string(b.begin(), b.end()); }
Bytes Random(size_t n) {
  Require(n <= 1048576, "crypto_size");
  Bytes b(n);
  Require(RAND_bytes(b.data(), int(n)) == 1, "random_failed");
  return b;
}
Bytes Hash(const Bytes &b) {
  Bytes out(32);
  unsigned len = 32;
  Require(EVP_Digest(b.data(), b.size(), out.data(), &len, EVP_sha256(),
                     nullptr) == 1 &&
              len == 32,
          "crypto_failed");
  return out;
}
std::string B64(const Bytes &b) {
  if (b.empty())
    return "";
  std::string s(4 * ((b.size() + 2) / 3), '\0');
  EVP_EncodeBlock(reinterpret_cast<unsigned char *>(s.data()), b.data(),
                  int(b.size()));
  while (!s.empty() && s.back() == '=')
    s.pop_back();
  for (char &c : s) {
    if (c == '+')
      c = '-';
    else if (c == '/')
      c = '_';
  }
  return s;
}
Bytes Unb64(const std::string &s, size_t n) {
  Require(s.size() <= 1398102 && s.size() % 4 != 1, "invalid_base64");
  for (char c : s)
    Require((c >= 'A' && c <= 'Z') || (c >= 'a' && c <= 'z') ||
                (c >= '0' && c <= '9') || c == '-' || c == '_',
            "invalid_base64");
  if (s.empty()) {
    Require(!n, "invalid_size");
    return {};
  }
  std::string t = s;
  for (char &c : t) {
    if (c == '-')
      c = '+';
    if (c == '_')
      c = '/';
  }
  while (t.size() % 4)
    t += '=';
  Bytes out(t.size() / 4 * 3);
  int len = EVP_DecodeBlock(out.data(),
                            reinterpret_cast<const unsigned char *>(t.data()),
                            int(t.size()));
  Require(len >= 0, "invalid_base64");
  out.resize(size_t(len) - (t.size() - s.size()));
  Require(B64(out) == s && (!n || out.size() == n), "invalid_base64");
  return out;
}
std::string Uuid() {
  auto b = Random(16);
  b[6] = (b[6] & 15) | 64;
  b[8] = (b[8] & 63) | 128;
  const char *hex = "0123456789abcdef";
  std::string s;
  for (size_t i = 0; i < b.size(); ++i) {
    if (i == 4 || i == 6 || i == 8 || i == 10)
      s += '-';
    s += hex[b[i] >> 4];
    s += hex[b[i] & 15];
  }
  return s;
}
bool IsUuid(const std::string &s) {
  static const std::regex re(
      "[0-9a-f]{8}-[0-9a-f]{4}-4[0-9a-f]{3}-[89ab][0-9a-f]{3}-[0-9a-f]{12}");
  return std::regex_match(s, re);
}
Bytes Public(const Bytes &seed, bool x) {
  auto k = Private(seed, x);
  Bytes out(32);
  size_t n = 32;
  Require(EVP_PKEY_get_raw_public_key(k.get(), out.data(), &n) == 1 && n == 32,
          "crypto_failed");
  return out;
}
Bytes Sign(const Bytes &seed, const Bytes &m) {
  auto k = Private(seed);
  Owned<EVP_MD_CTX, EVP_MD_CTX_free> ctx(EVP_MD_CTX_new(), EVP_MD_CTX_free);
  Bytes out(64);
  size_t n = 64;
  Require(
      ctx &&
          EVP_DigestSignInit(ctx.get(), nullptr, nullptr, nullptr, k.get()) ==
              1 &&
          EVP_DigestSign(ctx.get(), out.data(), &n, m.data(), m.size()) == 1 &&
          n == 64,
      "crypto_failed");
  return out;
}
bool Verify(const Bytes &pub, const Bytes &m, const Bytes &sig) {
  if (pub.size() != 32 || sig.size() != 64)
    return false;
  Key k(EVP_PKEY_new_raw_public_key(EVP_PKEY_ED25519, nullptr, pub.data(),
                                    pub.size()),
        EVP_PKEY_free);
  Owned<EVP_MD_CTX, EVP_MD_CTX_free> ctx(EVP_MD_CTX_new(), EVP_MD_CTX_free);
  return k && ctx &&
         EVP_DigestVerifyInit(ctx.get(), nullptr, nullptr, nullptr, k.get()) ==
             1 &&
         EVP_DigestVerify(ctx.get(), sig.data(), sig.size(), m.data(),
                          m.size()) == 1;
}
std::string SignJson(const Bytes &seed, const Json &j) {
  return B64(Sign(seed, BytesOf(Canonical(j))));
}
void VerifyJson(const std::string &pub, const Json &j, const std::string &sig) {
  Require(Verify(Unb64(pub, 32), BytesOf(Canonical(j)), Unb64(sig, 64)),
          "invalid_signature");
}
Bytes Hkdf(const Bytes &key, const Bytes &salt, const std::string &info) {
  Owned<EVP_PKEY_CTX, EVP_PKEY_CTX_free> c(
      EVP_PKEY_CTX_new_id(EVP_PKEY_HKDF, nullptr), EVP_PKEY_CTX_free);
  Bytes out(32);
  size_t n = 32;
  Require(c && EVP_PKEY_derive_init(c.get()) > 0 &&
              EVP_PKEY_CTX_set_hkdf_md(c.get(), EVP_sha256()) > 0 &&
              EVP_PKEY_CTX_set1_hkdf_salt(c.get(), salt.data(),
                                          int(salt.size())) > 0 &&
              EVP_PKEY_CTX_set1_hkdf_key(c.get(), key.data(), int(key.size())) >
                  0 &&
              EVP_PKEY_CTX_add1_hkdf_info(
                  c.get(), reinterpret_cast<const unsigned char *>(info.data()),
                  int(info.size())) > 0 &&
              EVP_PKEY_derive(c.get(), out.data(), &n) > 0 && n == 32,
          "crypto_failed");
  return out;
}
Bytes Encrypt(const Bytes &key, const Bytes &nonce, const Bytes &aad,
              const Bytes &plain) {
  Require(key.size() == 32 && nonce.size() == 12 && plain.size() <= 1048576,
          "invalid_crypto_input");
  Owned<EVP_CIPHER_CTX, EVP_CIPHER_CTX_free> c(EVP_CIPHER_CTX_new(),
                                               EVP_CIPHER_CTX_free);
  Bytes out(plain.size() + 16);
  int n = 0, total = 0;
  Require(c &&
              EVP_EncryptInit_ex(c.get(), EVP_aes_256_gcm(), nullptr,
                                 key.data(), nonce.data()) == 1 &&
              EVP_EncryptUpdate(c.get(), nullptr, &n, aad.data(),
                                int(aad.size())) == 1 &&
              EVP_EncryptUpdate(c.get(), out.data(), &n, plain.data(),
                                int(plain.size())) == 1,
          "crypto_failed");
  total = n;
  Require(EVP_EncryptFinal_ex(c.get(), out.data() + total, &n) == 1,
          "crypto_failed");
  total += n;
  Require(EVP_CIPHER_CTX_ctrl(c.get(), EVP_CTRL_GCM_GET_TAG, 16,
                              out.data() + total) == 1,
          "crypto_failed");
  out.resize(total + 16);
  return out;
}
Bytes Decrypt(const Bytes &key, const Bytes &nonce, const Bytes &aad,
              const Bytes &cipher) {
  Require(key.size() == 32 && nonce.size() == 12 && cipher.size() >= 16 &&
              cipher.size() <= 1048592,
          "invalid_crypto_input");
  Owned<EVP_CIPHER_CTX, EVP_CIPHER_CTX_free> c(EVP_CIPHER_CTX_new(),
                                               EVP_CIPHER_CTX_free);
  Bytes out(cipher.size());
  int n = 0, total = 0;
  Require(c &&
              EVP_DecryptInit_ex(c.get(), EVP_aes_256_gcm(), nullptr,
                                 key.data(), nonce.data()) == 1 &&
              EVP_DecryptUpdate(c.get(), nullptr, &n, aad.data(),
                                int(aad.size())) == 1 &&
              EVP_DecryptUpdate(c.get(), out.data(), &n, cipher.data(),
                                int(cipher.size() - 16)) == 1,
          "crypto_failed");
  total = n;
  Require(EVP_CIPHER_CTX_ctrl(c.get(), EVP_CTRL_GCM_SET_TAG, 16,
                              const_cast<unsigned char *>(
                                  cipher.data() + cipher.size() - 16)) == 1,
          "crypto_failed");
  if (EVP_DecryptFinal_ex(c.get(), out.data() + total, &n) != 1) {
    OPENSSL_cleanse(out.data(), out.size());
    throw Error("integrity_error");
  }
  out.resize(total + n);
  return out;
}
std::string HpkeSeal(const Bytes &recipient, const std::string &info,
                     const Bytes &aad, const Bytes &plain) {
  Require(recipient.size() == 32 && info.size() <= 1024, "invalid_hpke_input");
  Owned<OSSL_HPKE_CTX, OSSL_HPKE_CTX_free> c(
      OSSL_HPKE_CTX_new(OSSL_HPKE_MODE_BASE, suite, OSSL_HPKE_ROLE_SENDER,
                        nullptr, nullptr),
      OSSL_HPKE_CTX_free);
  Bytes enc(32), cipher(plain.size() + 16);
  size_t en = enc.size(), cn = cipher.size();
  Require(c &&
              OSSL_HPKE_encap(
                  c.get(), enc.data(), &en, recipient.data(), recipient.size(),
                  reinterpret_cast<const unsigned char *>(info.data()),
                  info.size()) == 1 &&
              en == 32 &&
              OSSL_HPKE_seal(c.get(), cipher.data(), &cn, aad.data(),
                             aad.size(), plain.data(), plain.size()) == 1,
          "hpke_failed");
  enc.insert(enc.end(), cipher.begin(), cipher.begin() + cn);
  return B64(enc);
}
Bytes HpkeOpen(const Bytes &seed, const std::string &info, const Bytes &aad,
               const std::string &wrapped) {
  auto all = Unb64(wrapped);
  Require(all.size() >= 48 && info.size() <= 1024, "invalid_hpke_input");
  auto k = Private(seed, true);
  Owned<OSSL_HPKE_CTX, OSSL_HPKE_CTX_free> c(
      OSSL_HPKE_CTX_new(OSSL_HPKE_MODE_BASE, suite, OSSL_HPKE_ROLE_RECEIVER,
                        nullptr, nullptr),
      OSSL_HPKE_CTX_free);
  Bytes plain(all.size());
  size_t n = plain.size();
  Require(
      c && OSSL_HPKE_decap(c.get(), all.data(), 32, k.get(),
                           reinterpret_cast<const unsigned char *>(info.data()),
                           info.size()) == 1,
      "hpke_failed");
  if (OSSL_HPKE_open(c.get(), plain.data(), &n, aad.data(), aad.size(),
                     all.data() + 32, all.size() - 32) != 1) {
    OPENSSL_cleanse(plain.data(), plain.size());
    throw Error("integrity_error");
  }
  plain.resize(n);
  return plain;
}
std::string Fingerprint(const Json &j) {
  return B64(Hash(BytesOf(Canonical(j))));
}
std::string RecoveryCode(const Json &binding, const Bytes &secret) {
  Require(secret.size() == 32, "invalid_key");
  auto j = Json::Obj(
      {{"binding", binding}, {"secret", B64(secret)}, {"version", 1}});
  auto body = B64(BytesOf(Canonical(j)));
  return "SURF1." + body + "." +
         B64(Hash(BytesOf("surf-recovery-code-v1." + body)));
}
Json ParseRecoveryCode(const std::string &code) {
  Require(code.starts_with("SURF1.") && code.size() < 4096,
          "invalid_recovery_code");
  auto p = code.find('.', 6);
  Require(p != std::string::npos, "invalid_recovery_code");
  auto body = code.substr(6, p - 6);
  Require(code.substr(p + 1) ==
              B64(Hash(BytesOf("surf-recovery-code-v1." + body))),
          "invalid_recovery_code");
  auto j = Parse(Text(Unb64(body)));
  Exact(j, {"binding", "secret", "version"});
  Require(j.at("version").integer() == 1, "invalid_recovery_code");
  Unb64(j.at("secret").str(), 32);
  return j;
}
} // namespace surf::auth
