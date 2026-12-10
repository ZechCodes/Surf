#pragma once
#include "json.h"
#include <memory>
#include <string>
namespace surf::auth {
class Vault {
public:
  virtual ~Vault() = default;
  virtual Json Load() = 0;
  virtual void Save(const Json &) = 0;
  virtual void Erase() = 0;
};
// The only production Vault. Never uses password-lookup unlock flags or creates
// an unencrypted collection. An existing unlocked default collection is
// required.
std::unique_ptr<Vault> OpenSecretService(const std::string &profile_id);
std::string ReadFile(const std::string &path, size_t limit = 1048576);
void AtomicPublicFile(const std::string &path, const std::string &contents);
class ProfileLock {
public:
  explicit ProfileLock(const std::string &profile);
  ~ProfileLock();

private:
  int fd_ = -1;
};
} // namespace surf::auth
