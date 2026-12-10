#pragma once
#include "json.h"
#include <functional>
namespace surf::auth {
int64_t NowMs();
struct HttpResponse {
  int status;
  Json body;
};
class Transport {
public:
  virtual ~Transport() = default;
  virtual HttpResponse Post(const std::string &path, const std::string &token,
                            const Json &body) = 0;
};
class CurlTransport final : public Transport {
public:
  explicit CurlTransport(std::string base);
  HttpResponse Post(const std::string &, const std::string &,
                    const Json &) override;

private:
  std::string base_;
};
void ValidateConfig(const Json &);
Json ValidateAccessToken(const std::string &jwt, const Json &config,
                         const std::string &subject = {},
                         const std::string &account = {},
                         const std::string &device = {});
struct LoginResult {
  Json tokens;
  Json claims;
};
LoginResult ValidateLoginTokens(const Json &tokens, const Json &config,
                                const std::string &nonce);
LoginResult Login(const Json &config, const std::string &device,
                  const std::string &scope);
Json Refresh(const Json &config, const std::string &refresh);
void RevokeCredential(const Json &config, const std::string &refresh);
} // namespace surf::auth
