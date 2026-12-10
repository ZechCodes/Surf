// Test-only broker interoperability validator. No transport or key store.
#include "transport.h"
#include <iostream>
using namespace surf::auth;
int main(){std::string line;while(std::getline(std::cin,line)){try{
 Require(line.size()<=1048576,"request_too_large");auto input=Parse(line);
 ValidateConfig(input.at("config"));
 if(input.has("tokens"))ValidateLoginTokens(input.at("tokens"),input.at("config"),input.at("nonce").str());
 else ValidateAccessToken(input.at("access_token").str(),input.at("config"),input.has("subject")?input.at("subject").str():"",input.has("account_id")?input.at("account_id").str():"",input.has("device_id")?input.at("device_id").str():"");
 std::cout<<"{\"ok\":true}\n";
 }catch(const Error&e){std::cout<<Canonical(Json::Obj({{"ok",false},{"error",e.what()}}))<<'\n';}}
}
