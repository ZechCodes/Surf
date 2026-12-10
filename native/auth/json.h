#pragma once
#include <cstdint>
#include <map>
#include <stdexcept>
#include <string>
#include <variant>
#include <vector>

namespace surf::auth {
// Error codes are fixed strings. Never include input or library diagnostics.
struct Error : std::runtime_error {
  using std::runtime_error::runtime_error;
};
inline void Require(bool ok, const char *code) {
  if (!ok)
    throw Error(code);
}
class Json {
public:
  using Object = std::map<std::string, Json>;
  using Array = std::vector<Json>;
  using Value =
      std::variant<std::nullptr_t, bool, int64_t, std::string, Object, Array>;
  Json() : v_(nullptr) {}
  Json(std::nullptr_t) : v_(nullptr) {}
  Json(bool v) : v_(v) {}
  Json(int v) : v_(int64_t(v)) {}
  Json(int64_t v) : v_(v) {}
  Json(const char *v) : v_(std::string(v)) {}
  Json(std::string v) : v_(std::move(v)) {}
  Json(Object v) : v_(std::move(v)) {}
  Json(Array v) : v_(std::move(v)) {}
  static Json Obj(std::initializer_list<Object::value_type> v) {
    return Object(v);
  }
  static Json Arr(std::initializer_list<Json> v) { return Array(v); }
  bool null() const { return std::holds_alternative<std::nullptr_t>(v_); }
  bool boolean() const;
  int64_t integer() const;
  const std::string &str() const;
  Object &object();
  const Object &object() const;
  Array &array();
  const Array &array() const;
  bool has(const std::string &k) const;
  const Json &at(const std::string &k) const;
  Json &operator[](const std::string &k) { return object()[k]; }
  void erase(const std::string &k) { object().erase(k); }
  const Value &value() const { return v_; }
  bool operator==(const Json &) const = default;

private:
  Value v_;
};
// RFC8785 constrained domain: safe integer numbers and ASCII object keys.
// Unicode string values are validated, including decoded surrogate pairs.
Json Parse(const std::string &text);
std::string Canonical(const Json &value);
void Exact(const Json &, std::initializer_list<const char *> fields);
} // namespace surf::auth
