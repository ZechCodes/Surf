#pragma once
#include "json.h"
#include <span>
#include <vector>
namespace surf::auth {
using Bytes = std::vector<unsigned char>;
Bytes BytesOf(const std::string &);
std::string Text(const Bytes &);
Bytes Random(size_t);
Bytes Hash(const Bytes &);
std::string B64(const Bytes &);
Bytes Unb64(const std::string &, size_t exact_size = 0);
std::string Uuid();
bool IsUuid(const std::string &);
Bytes Public(const Bytes &seed, bool x25519 = false);
Bytes Sign(const Bytes &seed, const Bytes &message);
bool Verify(const Bytes &pub, const Bytes &message, const Bytes &sig);
std::string SignJson(const Bytes &, const Json &);
void VerifyJson(const std::string &pub, const Json &, const std::string &sig);
Bytes Hkdf(const Bytes &, const Bytes &salt, const std::string &info);
Bytes Encrypt(const Bytes &key, const Bytes &nonce, const Bytes &aad,
              const Bytes &plain);
Bytes Decrypt(const Bytes &key, const Bytes &nonce, const Bytes &aad,
              const Bytes &cipher);
// Encoded envelope is enc(32) || ciphertext || GCM tag; suite is fixed.
std::string HpkeSeal(const Bytes &recipient, const std::string &info,
                     const Bytes &aad, const Bytes &plain);
Bytes HpkeOpen(const Bytes &seed, const std::string &info, const Bytes &aad,
               const std::string &wrapped);
std::string Fingerprint(const Json &);
std::string RecoveryCode(const Json &binding, const Bytes &secret);
Json ParseRecoveryCode(const std::string &code);
} // namespace surf::auth
