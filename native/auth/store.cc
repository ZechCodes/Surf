#include "store.h"
#include <fcntl.h>
#include <filesystem>
#if !defined(__APPLE__)
#include <libsecret/secret.h>
#endif
#include <memory>
#include <sys/file.h>
#include <sys/stat.h>
#include <unistd.h>
namespace surf::auth {
#if !defined(__APPLE__)
namespace {
const SecretSchema schema = {"org.surf.NativeAccount.v1",
                             SECRET_SCHEMA_NONE,
                             {{"profile", SECRET_SCHEMA_ATTRIBUTE_STRING},
                              {nullptr, SECRET_SCHEMA_ATTRIBUTE_STRING}},
                             0,
                             nullptr,
                             nullptr,
                             nullptr,
                             nullptr,
                             nullptr,
                             nullptr,
                             nullptr};
void GErrorCheck(GError *&e) {
  if (e) {
    g_error_free(e);
    e = nullptr;
    throw Error("secret_store_unavailable");
  }
}
class SecretVault final : public Vault {
public:
  explicit SecretVault(std::string profile) : profile_(std::move(profile)) {
    GError *e = nullptr;
    service_ =
        secret_service_get_sync(SECRET_SERVICE_OPEN_SESSION, nullptr, &e);
    GErrorCheck(e);
    Require(service_, "secret_store_unavailable");
  }
  ~SecretVault() override { g_object_unref(service_); }
  Json Load() override {
    auto *col = Collection();
    g_object_unref(col);
    GError *e = nullptr;
    auto *attrs =
        secret_attributes_build(&schema, "profile", profile_.c_str(), nullptr);
    GList *items = secret_service_search_sync(service_, &schema, attrs,
                                              SECRET_SEARCH_ALL, nullptr, &e);
    g_hash_table_unref(attrs);
    GErrorCheck(e);
    if (!items)
      return Json::Object{};
    Require(g_list_length(items) == 1, "ambiguous_secret_record");
    auto *item = SECRET_ITEM(items->data);
    if (secret_item_get_locked(item)) {
      g_list_free_full(items, g_object_unref);
      throw Error("secret_store_locked");
    }
    bool loaded = secret_item_load_secret_sync(item, nullptr, &e);
    if (e || !loaded) {
      g_list_free_full(items, g_object_unref);
      GErrorCheck(e);
      throw Error("secret_store_unavailable");
    }
    auto *value = secret_item_get_secret(item);
    Require(value, "secret_store_unavailable");
    gsize len = 0;
    const char *data = secret_value_get(value, &len);
    std::string text(data, len);
    secret_value_unref(value);
    g_list_free_full(items, g_object_unref);
    return Parse(text);
  }
  void Save(const Json &value) override {
    auto *col = Collection();
    auto text = Canonical(value);
    Require(text.size() <= 512000, "vault_capacity");
    auto *secret =
        secret_value_new(text.data(), text.size(), "application/json");
    auto *attrs =
        secret_attributes_build(&schema, "profile", profile_.c_str(), nullptr);
    GError *e = nullptr;
    auto *item = secret_item_create_sync(
        col, &schema, attrs, "Surf encrypted history account", secret,
        SECRET_ITEM_CREATE_REPLACE, nullptr, &e);
    secret_value_unref(secret);
    g_hash_table_unref(attrs);
    g_object_unref(col);
    if (item)
      g_object_unref(item);
    GErrorCheck(e);
    Require(item, "secret_store_write_failed");
  }
  void Erase() override {
    auto *col = Collection();
    g_object_unref(col);
    GError *e = nullptr;
    auto *attrs =
        secret_attributes_build(&schema, "profile", profile_.c_str(), nullptr);
    secret_service_clear_sync(service_, &schema, attrs, nullptr, &e);
    g_hash_table_unref(attrs);
    GErrorCheck(e);
  }

private:
  SecretCollection *Collection() {
    GError *e = nullptr;
    auto *col =
        secret_collection_for_alias_sync(service_, SECRET_COLLECTION_DEFAULT,
                                         SECRET_COLLECTION_NONE, nullptr, &e);
    GErrorCheck(e);
    Require(col, "secret_store_missing");
    if (secret_collection_get_locked(col)) {
      g_object_unref(col);
      throw Error("secret_store_locked");
    }
    return col;
  }
  std::string profile_;
  SecretService *service_ = nullptr;
};
} // namespace
std::unique_ptr<Vault> OpenSecretService(const std::string &p) {
  return std::make_unique<SecretVault>(p);
}
#endif // !__APPLE__: the macOS Keychain Vault is in store_mac.cc.
namespace {
// macOS fsync does not reach stable storage; F_FULLFSYNC does.
bool Sync(int fd) {
#if defined(__APPLE__)
  return fcntl(fd, F_FULLFSYNC) == 0;
#else
  return fsync(fd) == 0;
#endif
}
} // namespace
std::string ReadFile(const std::string &path, size_t limit) {
  int fd = open(path.c_str(), O_RDONLY | O_CLOEXEC | O_NOFOLLOW);
  Require(fd >= 0, "configuration_missing");
  std::string s;
  char b[4096];
  ssize_t n;
  while ((n = read(fd, b, sizeof b)) > 0) {
    s.append(b, n);
    if (s.size() > limit) {
      close(fd);
      throw Error("file_too_large");
    }
  }
  close(fd);
  Require(n == 0, "file_read_failed");
  return s;
}
void AtomicPublicFile(const std::string &path, const std::string &s) {
  std::string temp = path + ".tmp";
  int fd = open(temp.c_str(),
                O_WRONLY | O_CREAT | O_TRUNC | O_CLOEXEC | O_NOFOLLOW, 0600);
  Require(fd >= 0, "state_write_failed");
  size_t p = 0;
  while (p < s.size()) {
    auto n = write(fd, s.data() + p, s.size() - p);
    if (n <= 0) {
      close(fd);
      throw Error("state_write_failed");
    }
    p += n;
  }
  bool ok = Sync(fd);
  close(fd);
  Require(ok && rename(temp.c_str(), path.c_str()) == 0, "state_write_failed");
  auto parent = std::filesystem::path(path).parent_path();
  fd = open(parent.c_str(), O_RDONLY | O_DIRECTORY | O_CLOEXEC);
  Require(fd >= 0, "state_write_failed");
  ok = Sync(fd);
  close(fd);
  Require(ok, "state_write_failed");
}
ProfileLock::ProfileLock(const std::string &p) {
  struct stat st{};
  Require(lstat(p.c_str(), &st) == 0 && S_ISDIR(st.st_mode) &&
              st.st_uid == getuid(),
          "invalid_profile");
  fd_ = open((p + "/SurfAuth.lock").c_str(),
             O_RDWR | O_CREAT | O_CLOEXEC | O_NOFOLLOW, 0600);
  Require(fd_ >= 0 && flock(fd_, LOCK_EX | LOCK_NB) == 0, "account_busy");
}
ProfileLock::~ProfileLock() {
  if (fd_ >= 0)
    close(fd_);
}
} // namespace surf::auth
