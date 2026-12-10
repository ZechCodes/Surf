// TEST ONLY. This binary is never packaged; credential injection and bridged
// transport are deliberately absent from surf-auth-service.
#include "account.h"
#include <iostream>
using namespace surf::auth;
class Bridge final : public Transport {
  HttpResponse Post(const std::string &p, const std::string &t,
                    const Json &b) override {
    std::cout << Canonical(Json::Obj({{"call", p}, {"token", t}, {"body", b}}))
              << std::endl;
    std::string line;
    Require(bool(std::getline(std::cin, line)), "bridge_disconnected");
    auto r = Parse(line);
    if (r.has("drop"))
      throw Error("network_unavailable");
    return {int(r.at("status").integer()), r.at("body")};
  }
};
int main() {
  try {
    std::string line;
    Require(bool(std::getline(std::cin, line)), "test_input");
    auto init = Parse(line);
    auto vault = OpenSecretService(init.at("profile").str());
    Bridge bridge;
    Account a(*vault, bridge, init.at("config"));
    auto command = init.at("command");
    Json result;
    if (command.at("action").str() == "test_credentials") {
      a.Credentials(command.at("tokens"));
      result = a.Status();
    } else if (command.at("action").str() == "test_device")
      result = Json::Obj({{"device_id", a.Device()}});
    else
      result = a.Dispatch(command);
    std::cout << Canonical(Json::Obj({{"result", result}})) << std::endl;
    return 0;
  } catch (const Error &e) {
    std::cout << Canonical(Json::Obj({{"error", e.what()}})) << std::endl;
    return 1;
  }
}
