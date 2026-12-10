#include "transport.h"
#include "crypto.h"
#include <arpa/inet.h>
#include <chrono>
#include <curl/curl.h>
#include <fcntl.h>
#include <memory>
#include <poll.h>
#include <set>
#include <sstream>
#include <sys/socket.h>
#include <sys/wait.h>
#include <unistd.h>
namespace surf::auth {
int64_t NowMs() {
  return std::chrono::duration_cast<std::chrono::milliseconds>(
             std::chrono::system_clock::now().time_since_epoch())
      .count();
}
namespace {
// macOS has no SOCK_CLOEXEC/accept4/MSG_NOSIGNAL; set the equivalents by fcntl
// and SO_NOSIGPIPE. The helper is single-threaded, so there is no fork race.
int Cloexec(int fd) {
  if (fd >= 0 && fcntl(fd, F_SETFD, FD_CLOEXEC) != 0) {
    close(fd);
    return -1;
  }
  return fd;
}
int NoSigpipe(int fd) {
#if defined(__APPLE__)
  int one = 1;
  if (fd >= 0 && setsockopt(fd, SOL_SOCKET, SO_NOSIGPIPE, &one, sizeof one)) {
    close(fd);
    return -1;
  }
#endif
  return fd;
}
#if defined(__APPLE__)
constexpr int kNoSignal = 0;
constexpr char kOpener[] = "/usr/bin/open";
#else
constexpr int kNoSignal = MSG_NOSIGNAL;
constexpr char kOpener[] = "/usr/bin/xdg-open";
#endif
struct Curl {
  CURL *p = curl_easy_init();
  ~Curl() { curl_easy_cleanup(p); }
};
std::string Encode(const std::string &s) {
  Curl c;
  Require(c.p, "network_unavailable");
  char *p = curl_easy_escape(c.p, s.data(), int(s.size()));
  Require(p, "network_unavailable");
  std::string out(p);
  curl_free(p);
  return out;
}
std::string Decode(const std::string &s) {
  Curl c;
  int n = 0;
  char *p = curl_easy_unescape(c.p, s.data(), int(s.size()), &n);
  Require(p, "invalid_redirect");
  std::string out(p, n);
  curl_free(p);
  Require(out.find('\0') == std::string::npos, "invalid_redirect");
  return out;
}
std::string Form(const Json &j) {
  std::string out;
  for (auto &[k, v] : j.object()) {
    if (!out.empty())
      out += '&';
    out += Encode(k) + "=" + Encode(v.str());
  }
  return out;
}
void Https(const std::string &url) {
  Require(url.starts_with("https://") && url.size() < 2048 &&
              url.find_first_of("\r\n\t #?") == std::string::npos,
          "invalid_endpoint");
  auto end = url.find('/', 8);
  auto host = url.substr(8, end == std::string::npos ? end : end - 8);
  Require(!host.empty() && host.find('@') == std::string::npos &&
              host.find(':') == std::string::npos && host != "localhost" &&
              host != "127.0.0.1" && !host.ends_with(".test") &&
              !host.ends_with(".invalid") && !host.ends_with(".example"),
          "broker_not_configured");
}
size_t Receive(char *p, size_t a, size_t b, void *ctx) {
  auto &s = *static_cast<std::string *>(ctx);
  if (a * b > 1048576 - s.size())
    return 0;
  s.append(p, a * b);
  return a * b;
}
HttpResponse Request(const std::string &url, const std::string &token,
                     const std::string &body, bool form) {
  Https(url);
  Require(token.find_first_of("\r\n") == std::string::npos &&
              token.size() < 16384,
          "invalid_token");
  Curl c;
  Require(c.p, "network_unavailable");
  std::string response;
  curl_slist *headers = nullptr;
  headers = curl_slist_append(
      headers, form ? "Content-Type: application/x-www-form-urlencoded"
                    : "Content-Type: application/json");
  if (!token.empty())
    headers =
        curl_slist_append(headers, ("Authorization: Bearer " + token).c_str());
  curl_easy_setopt(c.p, CURLOPT_URL, url.c_str());
  curl_easy_setopt(c.p, CURLOPT_HTTPHEADER, headers);
  curl_easy_setopt(c.p, CURLOPT_POST, 1L);
  curl_easy_setopt(c.p, CURLOPT_POSTFIELDS, body.data());
  curl_easy_setopt(c.p, CURLOPT_POSTFIELDSIZE, long(body.size()));
  curl_easy_setopt(c.p, CURLOPT_WRITEFUNCTION, Receive);
  curl_easy_setopt(c.p, CURLOPT_WRITEDATA, &response);
  curl_easy_setopt(c.p, CURLOPT_TIMEOUT, 30L);
  curl_easy_setopt(c.p, CURLOPT_CONNECTTIMEOUT, 10L);
  curl_easy_setopt(c.p, CURLOPT_FOLLOWLOCATION, 0L);
  curl_easy_setopt(c.p, CURLOPT_PROTOCOLS_STR, "https");
  curl_easy_setopt(c.p, CURLOPT_SSL_VERIFYPEER, 1L);
  curl_easy_setopt(c.p, CURLOPT_SSL_VERIFYHOST, 2L);
  curl_easy_setopt(c.p, CURLOPT_NOSIGNAL, 1L);
  auto code = curl_easy_perform(c.p);
  long status = 0;
  curl_easy_getinfo(c.p, CURLINFO_RESPONSE_CODE, &status);
  curl_slist_free_all(headers);
  Require(code == CURLE_OK, "network_unavailable");
  return {int(status), response.empty() ? Json::Obj({}) : Parse(response)};
}
Json Jwt(const std::string &jwt, const Json &config, const std::string &type,
         const std::string &audience) {
  Require(jwt.size() < 16384, "invalid_token");
  auto p = jwt.find('.'), q = p == std::string::npos ? p : jwt.find('.', p + 1);
  Require(p != std::string::npos && q != std::string::npos &&
              jwt.find('.', q + 1) == std::string::npos,
          "invalid_token");
  auto h = Parse(Text(Unb64(jwt.substr(0, p))));
  Exact(h, {"alg", "typ", "kid"});
  Require(h.at("alg").str() == "EdDSA" && h.at("typ").str() == type,
          "invalid_token");
  auto kid = h.at("kid").str();
  Require(!kid.empty() && !kid.starts_with("local-"), "invalid_token");
  std::string pub;
  for (auto &k : config.at("pinned_jwks").at("keys").array()) {
    Require(!k.has("d") && k.at("kty").str() == "OKP" &&
                k.at("crv").str() == "Ed25519",
            "invalid_jwks");
    if (k.at("kid").str() == kid) {
      Require(pub.empty(), "invalid_jwks");
      pub = k.at("x").str();
    }
  }
  Require(!pub.empty() && Verify(Unb64(pub, 32), BytesOf(jwt.substr(0, q)),
                                 Unb64(jwt.substr(q + 1), 64)),
          "invalid_token");
  auto c = Parse(Text(Unb64(jwt.substr(p + 1, q - p - 1))));
  auto now = NowMs() / 1000;
  Require(c.at("iss").str() == config.at("issuer").str() &&
              c.at("aud").str() == audience && c.at("iat").integer() <= now &&
              c.at("exp").integer() > now &&
              c.at("exp").integer() > c.at("iat").integer() &&
              c.at("exp").integer() - c.at("iat").integer() <= 300 &&
              c.at("auth_time").integer() > 0 &&
              c.at("auth_time").integer() <= c.at("iat").integer() &&
              !c.at("sub").str().empty() && c.at("sub").str().size() <= 256,
          "invalid_token");
  if (c.has("nbf"))
    Require(c.at("nbf").integer() <= now, "invalid_token");
  return c;
}
Json TokenResponse(HttpResponse r) {
  Require(r.status == 200, "reauthentication_required");
  Require(r.body.at("token_type").str() == "Bearer" &&
              r.body.at("expires_in").integer() > 0 &&
              r.body.at("expires_in").integer() <= 300 &&
              !r.body.at("access_token").str().empty() &&
              !r.body.at("refresh_token").str().empty(),
          "invalid_token_response");
  return r.body;
}
} // namespace
CurlTransport::CurlTransport(std::string base) : base_(std::move(base)) {
  Https(base_);
  while (base_.ends_with('/'))
    base_.pop_back();
}
HttpResponse CurlTransport::Post(const std::string &path,
                                 const std::string &token, const Json &body) {
  Require(path.starts_with("/v1/") &&
              path.find_first_of("?#\r\n") == std::string::npos,
          "invalid_route");
  return Request(base_ + path, token, Canonical(body), false);
}
void ValidateConfig(const Json &c) {
  for (auto f : {"issuer", "authorization_endpoint", "token_endpoint",
                 "revocation_endpoint", "api_base_url"})
    Https(c.at(f).str());
  Require(!c.at("client_id").str().empty() && !c.at("audience").str().empty(),
          "broker_not_configured");
  const auto &keys = c.at("pinned_jwks").at("keys").array();
  Require(!keys.empty() && keys.size() <= 8, "invalid_jwks");
  std::set<std::string> seen;
  for (auto &k : keys) {
    Require(k.at("kty").str() == "OKP" && k.at("crv").str() == "Ed25519" &&
                !k.has("d") && seen.insert(k.at("kid").str()).second &&
                !k.at("kid").str().starts_with("local-"),
            "invalid_jwks");
    Unb64(k.at("x").str(), 32);
  }
}
Json ValidateAccessToken(const std::string &jwt, const Json &c,
                         const std::string &subject, const std::string &account,
                         const std::string &device) {
  auto claims = Jwt(jwt, c, "at+jwt", c.at("audience").str());
  Require(subject.empty() || claims.at("sub").str() == subject,
          "wrong_account");
  Require(account.empty() || claims.at("account_id").str() == account,
          "wrong_account");
  Require(device.empty() || claims.at("device_id").str() == device,
          "wrong_device");
  return claims;
}
LoginResult Login(const Json &c, const std::string &device,
                  const std::string &scope) {
  ValidateConfig(c);
  int sock = Cloexec(socket(AF_INET, SOCK_STREAM, 0));
  Require(sock >= 0, "loopback_unavailable");
  struct Close {
    int fd;
    ~Close() { close(fd); }
  } guard{sock};
  sockaddr_in a{};
  a.sin_family = AF_INET;
  a.sin_addr.s_addr = htonl(INADDR_LOOPBACK);
  Require(bind(sock, reinterpret_cast<sockaddr *>(&a), sizeof a) == 0 &&
              listen(sock, 4) == 0,
          "loopback_unavailable");
  socklen_t len = sizeof a;
  Require(getsockname(sock, reinterpret_cast<sockaddr *>(&a), &len) == 0,
          "loopback_unavailable");
  auto port = ntohs(a.sin_port);
  std::string redirect = "http://127.0.0.1:" + std::to_string(port) +
                         "/oauth/callback",
              state = B64(Random(32)), nonce = B64(Random(32)),
              verifier = B64(Random(32));
  auto params = Json::Obj({{"response_type", "code"},
                           {"client_id", c.at("client_id")},
                           {"redirect_uri", redirect},
                           {"scope", "openid offline_access " + scope},
                           {"audience", c.at("audience")},
                           {"code_challenge", B64(Hash(BytesOf(verifier)))},
                           {"code_challenge_method", "S256"},
                           {"state", state},
                           {"nonce", nonce},
                           {"max_age", "0"},
                           {"surf_device_id", device}});
  auto url = c.at("authorization_endpoint").str() + "?" + Form(params);
  pid_t pid = fork();
  Require(pid >= 0, "browser_launch_failed");
  if (pid == 0) {
    int fd = open("/dev/null", O_RDWR);
    if (fd >= 0) {
      dup2(fd, 0);
      dup2(fd, 1);
      dup2(fd, 2);
    }
    execl(kOpener, kOpener, url.c_str(),
          static_cast<char *>(nullptr));
    _exit(127);
  }
  int status = 0;
  waitpid(pid, &status, 0);
  Require(WIFEXITED(status) && WEXITSTATUS(status) == 0,
          "browser_launch_failed");
  pollfd f{sock, POLLIN, 0};
  Require(poll(&f, 1, 180000) == 1, "login_timed_out");
  int client = NoSigpipe(Cloexec(accept(sock, nullptr, nullptr)));
  Require(client >= 0, "invalid_redirect");
  Close cg{client};
  timeval timeout{3, 0};
  setsockopt(client, SOL_SOCKET, SO_RCVTIMEO, &timeout, sizeof timeout);
  char data[2048];
  std::string request;
  while (request.find("\r\n\r\n") == std::string::npos) {
    auto n = recv(client, data, sizeof(data), 0);
    Require(n > 0 && request.size() + n <= 8192, "invalid_redirect");
    request.append(data, n);
  }
  auto e = request.find(" HTTP/1.");
  Require(request.starts_with("GET /oauth/callback?") &&
              e != std::string::npos &&
              request.find("\r\nHost: 127.0.0.1:" + std::to_string(port) +
                           "\r\n") != std::string::npos,
          "invalid_redirect");
  auto query = request.substr(20, e - 20);
  Json::Object q;
  size_t start = 0;
  while (start <= query.size()) {
    auto end = query.find('&', start);
    auto item =
        query.substr(start, end == std::string::npos ? end : end - start);
    auto eq = item.find('=');
    Require(eq != std::string::npos, "invalid_redirect");
    auto key = Decode(item.substr(0, eq));
    Require(!q.contains(key), "invalid_redirect");
    q.emplace(key, Decode(item.substr(eq + 1)));
    if (end == std::string::npos)
      break;
    start = end + 1;
  }
  auto result = Json(q);
  Require(result.at("state").str() == state &&
              result.at("iss").str() == c.at("issuer").str() &&
              !result.has("error"),
          "invalid_redirect");
  auto code = result.at("code").str();
  Require(!code.empty(), "invalid_redirect");
  const std::string reply =
      "HTTP/1.1 200 OK\r\nContent-Type: text/plain\r\nCache-Control: "
      "no-store\r\nConnection: close\r\n\r\nReturn to Surf to continue.\n";
  send(client, reply.data(), reply.size(), kNoSignal);
  auto tokens = TokenResponse(
      Request(c.at("token_endpoint").str(), "",
              Form(Json::Obj({{"grant_type", "authorization_code"},
                              {"client_id", c.at("client_id")},
                              {"code", code},
                              {"redirect_uri", redirect},
                              {"code_verifier", verifier}})),
              true));
  return ValidateLoginTokens(tokens, c, nonce);
}
LoginResult ValidateLoginTokens(const Json &t, const Json &c,
                                const std::string &nonce) {
  auto tokens = TokenResponse({200, t});
  auto id = Jwt(tokens.at("id_token").str(), c, "JWT", c.at("client_id").str());
  Require(id.at("nonce").str() == nonce, "invalid_nonce");
  auto claims = ValidateAccessToken(tokens.at("access_token").str(), c,
                                    id.at("sub").str());
  Require(claims.at("auth_time") == id.at("auth_time"),
          "authentication_time_mismatch");
  return {tokens, claims};
}
Json Refresh(const Json &c, const std::string &r) {
  ValidateConfig(c);
  auto tokens =
      TokenResponse(Request(c.at("token_endpoint").str(), "",
                            Form(Json::Obj({{"grant_type", "refresh_token"},
                                            {"client_id", c.at("client_id")},
                                            {"refresh_token", r}})),
                            true));
  Require(tokens.at("refresh_token").str() != r, "refresh_not_rotated");
  return tokens;
}
void RevokeCredential(const Json &c, const std::string &r) {
  ValidateConfig(c);
  auto result = Request(c.at("revocation_endpoint").str(), "",
                        Form(Json::Obj({{"client_id", c.at("client_id")},
                                        {"token", r},
                                        {"token_type_hint", "refresh_token"}})),
                        true);
  Require(result.status == 200, "remote_revocation_unconfirmed");
}
} // namespace surf::auth
