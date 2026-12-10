#include "account.h"
#include <functional>
#include <iostream>
using namespace surf::auth;
namespace {
int checks = 0;
void Check(bool v) {
  ++checks;
  Require(v, "test_failed");
}
void Reject(const std::function<void()> &f) {
  try {
    f();
  } catch (const Error &) {
    ++checks;
    return;
  }
  throw Error("expected_rejection");
}
std::string Token(const Bytes &key, const Json &header, const Json &claims) {
  auto body =
      B64(BytesOf(Canonical(header))) + "." + B64(BytesOf(Canonical(claims)));
  return body + "." + B64(Sign(key, BytesOf(body)));
}
} // namespace
int main() {
  try {
    auto key = Random(32);
    auto now = NowMs() / 1000;
    auto config = Json::Obj(
        {{"issuer", "https://broker.surf-integration.net"},
         {"client_id", "surf-native"},
         {"audience", "surf-sync"},
         {"authorization_endpoint",
          "https://broker.surf-integration.net/authorize"},
         {"token_endpoint", "https://broker.surf-integration.net/token"},
         {"revocation_endpoint", "https://broker.surf-integration.net/revoke"},
         {"api_base_url", "https://api.surf-integration.net"},
         {"pinned_jwks",
          Json::Obj(
              {{"keys", Json::Arr({Json::Obj({{"kty", "OKP"},
                                              {"crv", "Ed25519"},
                                              {"kid", "staging-fixture"},
                                              {"x", B64(Public(key))}})})}})}});
    ValidateConfig(config);
    checks++;
    auto header = Json::Obj(
        {{"alg", "EdDSA"}, {"typ", "at+jwt"}, {"kid", "staging-fixture"}});
    auto claims = Json::Obj({{"iss", config.at("issuer")},
                             {"aud", "surf-sync"},
                             {"sub", "immutable-subject"},
                             {"iat", now},
                             {"exp", now + 240},
                             {"auth_time", now - 60},
                             {"scope", "surf:sync"},
                             {"account_id", Uuid()},
                             {"device_id", Uuid()}});
    auto jwt = Token(key, header, claims);
    Check(ValidateAccessToken(jwt, config) == claims);
    auto id_header = header;
    id_header["typ"] = "JWT";
    auto id = claims;
    id["aud"] = "surf-native";
    id["nonce"] = "one-use-nonce";
    auto tokens = Json::Obj({{"token_type", "Bearer"},
                             {"expires_in", 240},
                             {"refresh_token", "opaque-rotating-credential"},
                             {"access_token", jwt},
                             {"id_token", Token(key, id_header, id)}});
    Check(ValidateLoginTokens(tokens, config, "one-use-nonce").claims ==
          claims);
    Reject([&] { ValidateLoginTokens(tokens, config, "wrong-nonce"); });
    for (auto [field, value] :
         Json::Object{{"alg", "RS256"},
                      {"typ", "JWT"},
                      {"kid", "unknown"},
                      {"jku", "https://attacker.invalid/keys"},
                      {"crit", Json::Arr({"b64"})}}) {
      auto bad = header;
      bad[field] = value;
      Reject([&] { ValidateAccessToken(Token(key, bad, claims), config); });
    }
    for (auto [field, value] : Json::Object{{"iss", "https://attacker.invalid"},
                                            {"aud", "other-api"},
                                            {"exp", now - 1},
                                            {"iat", now + 10},
                                            {"auth_time", now + 1},
                                            {"nbf", now + 20},
                                            {"sub", ""}}) {
      auto bad = claims;
      bad[field] = value;
      Reject([&] { ValidateAccessToken(Token(key, header, bad), config); });
    }
    auto long_lived = claims;
    long_lived["exp"] = now + 301;
    Reject(
        [&] { ValidateAccessToken(Token(key, header, long_lived), config); });
    Reject([&] { ValidateAccessToken(jwt, config, "wrong-subject"); });
    Reject([&] { ValidateAccessToken(jwt, config, "", Uuid()); });
    Reject([&] { ValidateAccessToken(jwt, config, "", "", Uuid()); });
    auto wrong_subject = id;
    wrong_subject["sub"] = "other";
    auto wrong = tokens;
    wrong["id_token"] = Token(key, id_header, wrong_subject);
    Reject([&] { ValidateLoginTokens(wrong, config, "one-use-nonce"); });
    auto wrong_time = id;
    wrong_time["auth_time"] = now - 30;
    wrong = tokens;
    wrong["id_token"] = Token(key, id_header, wrong_time);
    Reject([&] { ValidateLoginTokens(wrong, config, "one-use-nonce"); });
    auto wrong_aud = id;
    wrong_aud["aud"] = "surf-sync";
    wrong = tokens;
    wrong["id_token"] = Token(key, id_header, wrong_aud);
    Reject([&] { ValidateLoginTokens(wrong, config, "one-use-nonce"); });
    for (auto [field, value] : Json::Object{{"token_type", "bearer"},
                                            {"expires_in", 301},
                                            {"refresh_token", ""}}) {
      wrong = tokens;
      wrong[field] = value;
      Reject([&] { ValidateLoginTokens(wrong, config, "one-use-nonce"); });
    }
    wrong = tokens;
    wrong.erase("id_token");
    Reject([&] { ValidateLoginTokens(wrong, config, "one-use-nonce"); });
    auto extra = tokens;
    extra["provider_extension"] = "ignored";
    Check(ValidateLoginTokens(extra, config, "one-use-nonce").claims == claims);
    auto bad_config = config;
    bad_config["issuer"] = "https://issuer.surf.test";
    Reject([&] { ValidateConfig(bad_config); });
    auto number = Canonical(claims);
    auto at = number.find(std::to_string(now));
    Require(at != std::string::npos, "test_fixture");
    number.replace(at, std::to_string(now).size(), std::to_string(now) + "e0");
    auto body = B64(BytesOf(Canonical(header))) + "." + B64(BytesOf(number));
    auto numeric = body + "." + B64(Sign(key, BytesOf(body)));
    Reject([&] { ValidateAccessToken(numeric, config); });
    std::cout << checks
              << " broker grammar/token checks passed (synthetic keys; no "
                 "broker success claim)\n";
    return 0;
  } catch (const Error &e) {
    std::cerr << e.what() << '\n';
    return 1;
  }
}
