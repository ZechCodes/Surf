#include "account.h"
#include <filesystem>
#include <iostream>
#include <memory>
#if defined(__linux__)
#include <sys/prctl.h>
#endif
#include <sys/resource.h>
#include <sys/stat.h>
#include <unistd.h>
using namespace surf::auth;
namespace {
class NoNetwork final : public Transport {
  HttpResponse Post(const std::string &, const std::string &,
                    const Json &) override {
    throw Error("broker_not_configured");
  }
};
Json Run(const std::string &profile, const Json &r) {
  auto action = r.at("action").str();
  ProfileLock lock(profile);
  auto stop = profile + "/SurfAuth.disabled";
  if (action == "disable" || action == "sign_out")
    AtomicPublicFile(stop, action);
  Json config = Json::Obj({});
  bool configured = false;
  try {
    config = Parse(ReadFile(profile + "/SurfAuthConfig.json", 65536));
    ValidateConfig(config);
    configured = true;
  } catch (const Error &) {
  }
  if (action == "status" && !configured)
    return Json::Obj({{"status", "local_only"},
                      {"message", "History stays on this device. A compatible "
                                  "Surf sign-in broker is not configured."},
                      {"error", "broker_not_configured"},
                      {"consent", false},
                      {"authenticated", false},
                      {"keys_ready", false}});
  if (std::filesystem::exists(stop) && action != "enable" &&
      action != "disable" && action != "sign_out" && action != "status" &&
      action != "open_history")
    throw Error("sync_disabled");
  auto vault = OpenSecretService(
      B64(Hash(BytesOf(std::filesystem::canonical(profile).string()))));
  std::unique_ptr<Transport> transport =
      configured ? std::unique_ptr<Transport>(
                       new CurlTransport(config.at("api_base_url").str()))
                 : std::unique_ptr<Transport>(new NoNetwork());
  Account account(*vault, *transport, config);
  if (std::filesystem::exists(stop) && action != "sign_out") {
    auto reason = ReadFile(stop, 32);
    account.Dispatch(
        Json::Obj({{"action", reason == "sign_out" ? "sign_out" : "disable"}}));
  }
  if (action == "enable") {
    Require(configured, "broker_not_configured");
    auto result = account.Dispatch(r);
    std::filesystem::remove(stop);
    return result;
  }
  if (action == "sign_in") {
    Require(configured, "broker_not_configured");
    auto status = account.Status();
    Require(status.at("consent").boolean(), "consent_required");
    auto scope = status.has("binding") ? "surf:enroll surf:sync"
                                       : "surf:bootstrap surf:enroll";
    auto login = Login(config, account.Device(), scope);
    account.Credentials(login.tokens);
    return account.Status();
  }
  if (action == "sign_out") {
    // Marker is durable before reading the key store. Remote revocation never
    // delays the local fence. A locked store retains a pending cleanup marker.
    auto saved = vault->Load();
    std::string refresh;
    if (saved.has("tokens"))
      refresh = saved.at("tokens").at("refresh_token").str();
    auto result = account.Dispatch(r);
    result["remote_revocation"] = "not_attempted";
    if (!refresh.empty() && configured) {
      try {
        RevokeCredential(config, refresh);
        result["remote_revocation"] = "confirmed";
      } catch (const Error &) {
        result["remote_revocation"] = "unconfirmed";
      }
    }
    return result;
  }
  return account.Dispatch(r);
}
} // namespace
int main(int argc, char **argv) {
  rlimit core{0, 0};
  setrlimit(RLIMIT_CORE, &core);
#if defined(__linux__)
  prctl(PR_SET_DUMPABLE, 0);
#endif
  umask(0077);
  try {
    Require(argc == 3 && std::string(argv[1]) == "--profile" &&
                std::filesystem::path(argv[2]).is_absolute(),
            "invalid_invocation");
    std::string input;
    char chunk[4096];
    while (std::cin.read(chunk, sizeof chunk) || std::cin.gcount()) {
      input.append(chunk, std::cin.gcount());
      Require(input.size() <= 1048576, "request_too_large");
    }
    auto result = Run(argv[2], Parse(input));
    auto output = Canonical(
        Json::Obj({{"protocol", 1}, {"ok", true}, {"result", result}}));
    Require(output.size() <= 1048576, "response_too_large");
    std::cout << output << '\n';
    return 0;
  } catch (const Error &e) {
    std::cout << Canonical(Json::Obj(
                     {{"protocol", 1},
                      {"ok", false},
                      {"error", e.what()},
                      {"message", "History remains on this device. Account "
                                  "action could not complete."}}))
              << '\n';
    return 1;
  } catch (...) {
    std::cout << "{\"protocol\":1,\"ok\":false,\"error\":\"internal_error\"}\n";
    return 1;
  }
}
