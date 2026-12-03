// Copyright 2026 Surf. SPDX-License-Identifier: BSD-3-Clause
#include "native/sync/json.h"

#include <charconv>
#include <cmath>
#include <cstdlib>

namespace surf::sync {
namespace {

constexpr int kMaxDepth = 32;
constexpr int64_t kMaxSafe = 9007199254740991LL;

class Parser {
 public:
  explicit Parser(const std::string& text) : s_(text) {}
  Json Document() {
    Json value = Value(0);
    Space();
    if (i_ != s_.size())
      throw Error("invalid_json");
    return value;
  }

 private:
  const std::string& s_;
  size_t i_ = 0;

  void Space() {
    while (i_ < s_.size() &&
           (s_[i_] == ' ' || s_[i_] == '\t' || s_[i_] == '\n' ||
            s_[i_] == '\r'))
      ++i_;
  }
  char Peek() {
    Space();
    if (i_ >= s_.size())
      throw Error("invalid_json");
    return s_[i_];
  }
  void Expect(const char* word) {
    for (const char* p = word; *p; ++p, ++i_)
      if (i_ >= s_.size() || s_[i_] != *p)
        throw Error("invalid_json");
  }
  Json Value(int depth) {
    if (depth > kMaxDepth)
      throw Error("invalid_json");
    switch (Peek()) {
      case '{':
        return ObjectValue(depth);
      case '[':
        return ArrayValue(depth);
      case '"':
        return String();
      case 't':
        Expect("true");
        return true;
      case 'f':
        Expect("false");
        return false;
      case 'n':
        Expect("null");
        return nullptr;
      default:
        return Number();
    }
  }
  Json ObjectValue(int depth) {
    ++i_;
    Json::Object out;
    if (Peek() == '}') {
      ++i_;
      return out;
    }
    for (;;) {
      if (Peek() != '"')
        throw Error("invalid_json");
      std::string key = String();
      if (Peek() != ':')
        throw Error("invalid_json");
      ++i_;
      if (!out.emplace(std::move(key), Value(depth + 1)).second)
        throw Error("duplicate_key");
      const char c = Peek();
      ++i_;
      if (c == '}')
        return out;
      if (c != ',')
        throw Error("invalid_json");
    }
  }
  Json ArrayValue(int depth) {
    ++i_;
    Json::Array out;
    if (Peek() == ']') {
      ++i_;
      return out;
    }
    for (;;) {
      out.push_back(Value(depth + 1));
      const char c = Peek();
      ++i_;
      if (c == ']')
        return out;
      if (c != ',')
        throw Error("invalid_json");
    }
  }
  unsigned Hex4() {
    if (i_ + 4 > s_.size())
      throw Error("invalid_json");
    unsigned v = 0;
    for (int k = 0; k < 4; ++k) {
      const char c = s_[i_++];
      v <<= 4;
      if (c >= '0' && c <= '9')
        v |= unsigned(c - '0');
      else if (c >= 'a' && c <= 'f')
        v |= unsigned(c - 'a' + 10);
      else if (c >= 'A' && c <= 'F')
        v |= unsigned(c - 'A' + 10);
      else
        throw Error("invalid_json");
    }
    return v;
  }
  static void Utf8(unsigned cp, std::string* out) {
    if (cp < 0x80) {
      out->push_back(char(cp));
    } else if (cp < 0x800) {
      out->push_back(char(0xC0 | (cp >> 6)));
      out->push_back(char(0x80 | (cp & 0x3F)));
    } else if (cp < 0x10000) {
      out->push_back(char(0xE0 | (cp >> 12)));
      out->push_back(char(0x80 | ((cp >> 6) & 0x3F)));
      out->push_back(char(0x80 | (cp & 0x3F)));
    } else {
      out->push_back(char(0xF0 | (cp >> 18)));
      out->push_back(char(0x80 | ((cp >> 12) & 0x3F)));
      out->push_back(char(0x80 | ((cp >> 6) & 0x3F)));
      out->push_back(char(0x80 | (cp & 0x3F)));
    }
  }
  // Validates one raw UTF-8 sequence starting at i_ and copies it.
  void RawUtf8(std::string* out) {
    const auto b = static_cast<unsigned char>(s_[i_]);
    int n;
    unsigned cp, min;
    if (b < 0x80) {
      out->push_back(char(b));
      ++i_;
      return;
    } else if ((b & 0xE0) == 0xC0) {
      n = 1, cp = b & 0x1F, min = 0x80;
    } else if ((b & 0xF0) == 0xE0) {
      n = 2, cp = b & 0x0F, min = 0x800;
    } else if ((b & 0xF8) == 0xF0) {
      n = 3, cp = b & 0x07, min = 0x10000;
    } else {
      throw Error("invalid_utf8");
    }
    if (i_ + n >= s_.size())
      throw Error("invalid_utf8");
    for (int k = 1; k <= n; ++k) {
      const auto c = static_cast<unsigned char>(s_[i_ + k]);
      if ((c & 0xC0) != 0x80)
        throw Error("invalid_utf8");
      cp = (cp << 6) | (c & 0x3F);
    }
    if (cp < min || cp > 0x10FFFF || (cp >= 0xD800 && cp <= 0xDFFF))
      throw Error("invalid_utf8");
    out->append(s_, i_, n + 1);
    i_ += n + 1;
  }
  std::string String() {
    ++i_;  // opening quote
    std::string out;
    for (;;) {
      if (i_ >= s_.size())
        throw Error("invalid_json");
      const auto c = static_cast<unsigned char>(s_[i_]);
      if (c == '"') {
        ++i_;
        return out;
      }
      if (c < 0x20)
        throw Error("invalid_json");
      if (c != '\\') {
        RawUtf8(&out);
        continue;
      }
      if (++i_ >= s_.size())
        throw Error("invalid_json");
      const char e = s_[i_++];
      switch (e) {
        case '"':
          out.push_back('"');
          break;
        case '\\':
          out.push_back('\\');
          break;
        case '/':
          out.push_back('/');
          break;
        case 'b':
          out.push_back('\b');
          break;
        case 'f':
          out.push_back('\f');
          break;
        case 'n':
          out.push_back('\n');
          break;
        case 'r':
          out.push_back('\r');
          break;
        case 't':
          out.push_back('\t');
          break;
        case 'u': {
          unsigned cp = Hex4();
          if (cp >= 0xDC00 && cp <= 0xDFFF)
            throw Error("invalid_utf8");
          if (cp >= 0xD800 && cp <= 0xDBFF) {
            if (i_ + 2 > s_.size() || s_[i_] != '\\' || s_[i_ + 1] != 'u')
              throw Error("invalid_utf8");
            i_ += 2;
            const unsigned low = Hex4();
            if (low < 0xDC00 || low > 0xDFFF)
              throw Error("invalid_utf8");
            cp = 0x10000 + ((cp - 0xD800) << 10) + (low - 0xDC00);
          }
          Utf8(cp, &out);
          break;
        }
        default:
          throw Error("invalid_json");
      }
    }
  }
  Json Number() {
    const size_t start = i_;
    if (i_ < s_.size() && s_[i_] == '-')
      ++i_;
    if (i_ >= s_.size() || s_[i_] < '0' || s_[i_] > '9')
      throw Error("invalid_json");
    if (s_[i_] == '0' && i_ + 1 < s_.size() && s_[i_ + 1] >= '0' &&
        s_[i_ + 1] <= '9')
      throw Error("invalid_json");
    while (i_ < s_.size() && s_[i_] >= '0' && s_[i_] <= '9')
      ++i_;
    bool integral = true;
    if (i_ < s_.size() && s_[i_] == '.') {
      integral = false;
      ++i_;
      if (i_ >= s_.size() || s_[i_] < '0' || s_[i_] > '9')
        throw Error("invalid_json");
      while (i_ < s_.size() && s_[i_] >= '0' && s_[i_] <= '9')
        ++i_;
    }
    if (i_ < s_.size() && (s_[i_] == 'e' || s_[i_] == 'E')) {
      integral = false;
      ++i_;
      if (i_ < s_.size() && (s_[i_] == '+' || s_[i_] == '-'))
        ++i_;
      if (i_ >= s_.size() || s_[i_] < '0' || s_[i_] > '9')
        throw Error("invalid_json");
      while (i_ < s_.size() && s_[i_] >= '0' && s_[i_] <= '9')
        ++i_;
    }
    const std::string text = s_.substr(start, i_ - start);
    if (integral) {
      int64_t v = 0;
      auto [end, err] =
          std::from_chars(text.data(), text.data() + text.size(), v);
      if (err == std::errc() && end == text.data() + text.size() &&
          v >= -kMaxSafe && v <= kMaxSafe)
        return v;
    }
    const double d = std::strtod(text.c_str(), nullptr);
    if (!std::isfinite(d))
      throw Error("invalid_json");
    return d;
  }
};

void Escape(const std::string& s, std::string* out) {
  static const char kHex[] = "0123456789abcdef";
  out->push_back('"');
  for (const char ch : s) {
    const auto c = static_cast<unsigned char>(ch);
    switch (c) {
      case '"':
        out->append("\\\"");
        break;
      case '\\':
        out->append("\\\\");
        break;
      case '\b':
        out->append("\\b");
        break;
      case '\f':
        out->append("\\f");
        break;
      case '\n':
        out->append("\\n");
        break;
      case '\r':
        out->append("\\r");
        break;
      case '\t':
        out->append("\\t");
        break;
      default:
        if (c < 0x20) {
          out->append("\\u00");
          out->push_back(kHex[c >> 4]);
          out->push_back(kHex[c & 0xF]);
        } else {
          out->push_back(ch);
        }
    }
  }
  out->push_back('"');
}

void Write(const Json& v, std::string* out) {
  if (v.is_null()) {
    out->append("null");
  } else if (v.is_bool()) {
    out->append(v.boolean() ? "true" : "false");
  } else if (v.is_int()) {
    const int64_t n = v.integer();
    if (n > kMaxSafe || n < -kMaxSafe)
      throw Error("unsafe_integer");
    out->append(std::to_string(n));
  } else if (v.is_string()) {
    Escape(v.str(), out);
  } else if (v.is_array()) {
    out->push_back('[');
    bool first = true;
    for (const auto& item : v.array()) {
      if (!first)
        out->push_back(',');
      first = false;
      Write(item, out);
    }
    out->push_back(']');
  } else if (v.is_object()) {
    out->push_back('{');
    bool first = true;
    // std::map orders by bytes; identical to UTF-16 order for ASCII keys.
    for (const auto& [key, item] : v.object()) {
      for (const char c : key)
        if (static_cast<unsigned char>(c) >= 0x80)
          throw Error("non_ascii_key");
      if (!first)
        out->push_back(',');
      first = false;
      Escape(key, out);
      out->push_back(':');
      Write(item, out);
    }
    out->push_back('}');
  } else {
    throw Error("non_integral_number");
  }
}

}  // namespace

bool Json::boolean() const {
  if (!is_bool())
    throw Error("json_type");
  return std::get<bool>(v_);
}
int64_t Json::integer() const {
  if (!is_int())
    throw Error("json_type");
  return std::get<int64_t>(v_);
}
const std::string& Json::str() const {
  if (!is_string())
    throw Error("json_type");
  return std::get<std::string>(v_);
}
const Json::Object& Json::object() const {
  if (!is_object())
    throw Error("json_type");
  return std::get<Object>(v_);
}
Json::Object& Json::object() {
  if (is_null())
    v_ = Object{};
  if (!is_object())
    throw Error("json_type");
  return std::get<Object>(v_);
}
const Json::Array& Json::array() const {
  if (!is_array())
    throw Error("json_type");
  return std::get<Array>(v_);
}
Json::Array& Json::array() {
  if (!is_array())
    throw Error("json_type");
  return std::get<Array>(v_);
}
bool Json::has(const std::string& key) const {
  return is_object() && object().count(key) != 0;
}
const Json& Json::at(const std::string& key) const {
  const auto& o = object();
  auto it = o.find(key);
  if (it == o.end())
    throw Error("json_missing");
  return it->second;
}

Json Parse(const std::string& text) {
  return Parser(text).Document();
}
std::string Canonical(const Json& value) {
  std::string out;
  Write(value, &out);
  return out;
}

}  // namespace surf::sync
