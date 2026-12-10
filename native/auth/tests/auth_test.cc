#include "account.h"
#include <fstream>
#include <functional>
#include <iostream>
using namespace surf::auth;
int checks = 0;
void Check(bool b) {
  ++checks;
  if (!b)
    throw std::runtime_error("test_failed");
}
void Reject(std::function<void()> f) {
  try {
    f();
  } catch (const Error &) {
    ++checks;
    return;
  }
  throw std::runtime_error("expected_rejection");
}
Bytes Hex(const std::string &s) {
  Bytes b;
  for (size_t i = 0; i < s.size(); i += 2)
    b.push_back(std::stoi(s.substr(i, 2), nullptr, 16));
  return b;
}
int main(int argc, char **argv) {
  try {
    Check(argc == 2);
    auto root = std::string(argv[1]);
    auto vector =
        Parse(ReadFile(root + "/vendor/contracts/sync/envelope-vector.json"));
    auto op = vector.at("operation");
    Check(Canonical(vector.at("plaintext")) ==
          vector.at("plaintext_utf8").str());
    auto unsigned_op = op;
    unsigned_op.erase("signature");
    Check(Canonical(unsigned_op) == vector.at("unsigned_utf8").str());
    auto aad = Parse(vector.at("aad_utf8").str());
    Check(Canonical(aad) == vector.at("aad_utf8").str());
    auto key = Hkdf(Hex(vector.at("epoch_key_hex").str()),
                    BytesOf(op.at("account_id").str()),
                    "surf-sync-v1/history.visit/1/" + op.at("op_id").str());
    Check(key == Hex(vector.at("derived_key_hex").str()));
    auto cipher = Encrypt(key, Unb64(op.at("envelope").at("nonce").str(), 12),
                          BytesOf(Canonical(aad)),
                          BytesOf(Canonical(vector.at("plaintext"))));
    Check(B64(cipher) == op.at("envelope").at("ciphertext").str());
    Check(SignJson(Hex(vector.at("signing_seed_hex").str()), unsigned_op) ==
          op.at("signature").str());
    Check(Decrypt(key, Unb64(op.at("envelope").at("nonce").str(), 12),
                  BytesOf(Canonical(aad)),
                  cipher) == BytesOf(Canonical(vector.at("plaintext"))));
    cipher[0] ^= 1;
    Reject([&] {
      Decrypt(key, Unb64(op.at("envelope").at("nonce").str(), 12),
              BytesOf(Canonical(aad)), cipher);
    });
    for (auto s : {"{\"a\":1,\"a\":2}", "{\"a\":1,\"\\u0061\":2}",
                   "\"\\ud800\"", "\"\\udfff\"", "9007199254740992", "1.5",
                   "1e0", "[1,]", "{\"a\":1,}", "NaN", "{}x", "01"})
      Reject([&] { Parse(s); });
    Reject([&] { Parse(std::string("\"\xc0\xaf\"")); });
    Check(Parse("\"\\ud83d\\ude00\"").str() == "😀");
    Check(Canonical(Parse("-0")) == "0");
    Reject([&] { Unb64("AA="); });
    Reject([&] { Unb64("AB"); });
    auto hpke_vector =
        Parse(ReadFile(root + "/tests/hpke-rfc9180.json")).at("vector");
    auto encryption = hpke_vector.at("encryptions").array().at(0);
    auto wrapped = Hex(hpke_vector.at("enc").str());
    auto ct = Hex(encryption.at("ct").str());
    wrapped.insert(wrapped.end(), ct.begin(), ct.end());
    Check(HpkeOpen(Hex(hpke_vector.at("skRm").str()),
                   Text(Hex(hpke_vector.at("info").str())),
                   Hex(encryption.at("aad").str()),
                   B64(wrapped)) == Hex(encryption.at("pt").str()));
    auto seed = Random(32);
    auto context = BytesOf("context"), plain = BytesOf("confidential keyring");
    auto hpke = HpkeSeal(Public(seed, true), "info", context, plain);
    Check(HpkeOpen(seed, "info", context, hpke) == plain);
    Reject([&] { HpkeOpen(seed, "wrong info", context, hpke); });
    Reject([&] { HpkeOpen(seed, "info", BytesOf("wrong aad"), hpke); });
    Reject([&] { HpkeOpen(Random(32), "info", context, hpke); });
    Reject([&] { HpkeSeal(Bytes(32), "info", context, plain); });
    auto code = RecoveryCode(Json::Obj({{"account_id", Uuid()}}), Random(32));
    Check(ParseRecoveryCode(code).at("version").integer() == 1);
    code.back() = code.back() == 'A' ? 'B' : 'A';
    Reject([&] { ParseRecoveryCode(code); });
    std::cout << checks << " native crypto/canonicalization checks passed\n";
    return 0;
  } catch (const std::exception &e) {
    std::cerr << "native tests failed: " << e.what() << '\n';
    return 1;
  }
}
