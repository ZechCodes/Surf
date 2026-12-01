// Copyright 2026 Surf. SPDX-License-Identifier: BSD-3-Clause
// Small strict JSON value for the sync client. Portable C++20, no platform or
// browser dependencies. Canonical() emits RFC 8785 for the constrained wire
// domain the sync protocol uses (ASCII keys, safe integers, strings).
#ifndef SURF_NATIVE_SYNC_JSON_H_
#define SURF_NATIVE_SYNC_JSON_H_

#include <cstdint>
#include <initializer_list>
#include <map>
#include <stdexcept>
#include <string>
#include <variant>
#include <vector>

namespace surf::sync {

// Error messages are fixed codes. They never carry input text or secrets.
struct Error : std::runtime_error {
  using std::runtime_error::runtime_error;
};

class Json {
 public:
  using Object = std::map<std::string, Json>;
  using Array = std::vector<Json>;
  using Value = std::variant<std::nullptr_t,
                             bool,
                             int64_t,
                             double,
                             std::string,
                             Object,
                             Array>;
  Json() : v_(nullptr) {}
  Json(std::nullptr_t) : v_(nullptr) {}
  Json(bool v) : v_(v) {}
  Json(int v) : v_(int64_t{v}) {}
  Json(int64_t v) : v_(v) {}
  Json(double v) : v_(v) {}
  Json(const char* v) : v_(std::string(v)) {}
  Json(std::string v) : v_(std::move(v)) {}
  Json(Object v) : v_(std::move(v)) {}
  Json(Array v) : v_(std::move(v)) {}
  static Json Obj(std::initializer_list<Object::value_type> v) {
    return Object(v);
  }
  static Json Arr(std::initializer_list<Json> v) { return Array(v); }

  bool is_null() const { return std::holds_alternative<std::nullptr_t>(v_); }
  bool is_bool() const { return std::holds_alternative<bool>(v_); }
  bool is_int() const { return std::holds_alternative<int64_t>(v_); }
  bool is_string() const { return std::holds_alternative<std::string>(v_); }
  bool is_object() const { return std::holds_alternative<Object>(v_); }
  bool is_array() const { return std::holds_alternative<Array>(v_); }

  bool boolean() const;
  int64_t integer() const;
  const std::string& str() const;
  const Object& object() const;
  Object& object();
  const Array& array() const;
  Array& array();

  bool has(const std::string& key) const;
  const Json& at(const std::string& key) const;
  Json& operator[](const std::string& key) { return object()[key]; }
  bool operator==(const Json&) const = default;

 private:
  Value v_;
};

// Strict parser: rejects duplicate keys, invalid UTF-8, lone surrogates,
// trailing data and nesting deeper than 32.
Json Parse(const std::string& text);
// RFC 8785 canonical form. Refuses non-integral numbers (never on the wire).
std::string Canonical(const Json& value);

}  // namespace surf::sync

#endif  // SURF_NATIVE_SYNC_JSON_H_
