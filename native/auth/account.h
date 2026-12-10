#pragma once
#include "crypto.h"
#include "store.h"
#include "transport.h"
namespace surf::auth {
// One instance per serialized helper request. Vault writes precede any
// externally visible mutation or returned ciphertext. Transport has no key
// access.
class Account {
public:
  Account(Vault &vault, Transport &transport, Json config);
  Json Status() const;
  void Credentials(
      const Json &tokens); // verified broker response, never claims alone
  Json Dispatch(const Json &request);
  std::string Device();

private:
  Vault &vault_;
  Transport &transport_;
  Json config_, s_;
  void Save();
  void Fence();
  void Candidate();
  void Authorized(const std::string &scope, bool fresh = false);
  Json Call(const std::string &path, const Json &body);
  Json Binding() const;
  Json Snapshot() const;
  Json Keyring() const;
  Json Lifecycle(const std::string &path, const Json &payload);
  Json RetryLifecycle();
  Json Bootstrap();
  Json ConfigureRecovery();
  Json ConfirmRecovery(const std::string &);
  Json Handshake(bool accept_same = true);
  void CheckBinding(const Json &) const;
  Json BeginPair(const Json &);
  Json ApprovePair(const Json &);
  Json FinishPair(const Json &);
  Json BeginRecovery(const std::string &);
  Json ContinueRecovery();
  Json Revoke(const std::string &);
  Json Rotate();
  Json Seal(const Json &);
  Json Open(const Json &);
  Json Sync(const std::string &action, const Json &);
  Json TrustReconnect(const Json &);
  std::string Bundle(const Json &ring, int64_t version,
                     const Bytes &secret) const;
  Json Unbundle(const std::string &, int64_t version, int64_t key_version,
                const Bytes &secret) const;
  void InstallSnapshot(const Json &);
  Json Challenge(const std::string &path);
};
} // namespace surf::auth
