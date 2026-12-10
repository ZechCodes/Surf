#include "json.h"
#include <charconv>
#include <cmath>
#include <cstdlib>
#include <limits>
#include <set>

namespace surf::auth {
template <class T> const T &Get(const Json::Value &v) {
  auto p = std::get_if<T>(&v);
  Require(p, "invalid_json_type");
  return *p;
}
bool Json::boolean() const { return Get<bool>(v_); }
int64_t Json::integer() const { return Get<int64_t>(v_); }
const std::string &Json::str() const { return Get<std::string>(v_); }
const Json::Object &Json::object() const { return Get<Object>(v_); }
Json::Object &Json::object() {
  Require(std::holds_alternative<Object>(v_), "invalid_json_type");
  return std::get<Object>(v_);
}
const Json::Array &Json::array() const { return Get<Array>(v_); }
Json::Array &Json::array() {
  Require(std::holds_alternative<Array>(v_), "invalid_json_type");
  return std::get<Array>(v_);
}
bool Json::has(const std::string &k) const { return object().contains(k); }
const Json &Json::at(const std::string &k) const {
  auto i = object().find(k);
  Require(i != object().end(), "missing_field");
  return i->second;
}
namespace {
void Utf8(const std::string &s) {
  for (size_t i = 0; i < s.size();) {
    unsigned c = static_cast<unsigned char>(s[i++]);
    if (c < 128)
      continue;
    int n;
    unsigned cp, min;
    if (c >= 0xc2 && c <= 0xdf) {
      n = 1;
      cp = c & 31;
      min = 128;
    } else if (c >= 0xe0 && c <= 0xef) {
      n = 2;
      cp = c & 15;
      min = 2048;
    } else if (c >= 0xf0 && c <= 0xf4) {
      n = 3;
      cp = c & 7;
      min = 65536;
    } else
      throw Error("invalid_unicode");
    Require(i + n <= s.size(), "invalid_unicode");
    while (n--) {
      unsigned d = static_cast<unsigned char>(s[i++]);
      Require((d & 0xc0) == 0x80, "invalid_unicode");
      cp = (cp << 6) | (d & 63);
    }
    Require(cp >= min && cp <= 0x10ffff && !(cp >= 0xd800 && cp <= 0xdfff),
            "invalid_unicode");
  }
}
void Encode(unsigned c, std::string &s) {
  if (c < 128)
    s += char(c);
  else if (c < 2048) {
    s += char(0xc0 | (c >> 6));
    s += char(0x80 | (c & 63));
  } else if (c < 65536) {
    s += char(0xe0 | (c >> 12));
    s += char(0x80 | ((c >> 6) & 63));
    s += char(0x80 | (c & 63));
  } else {
    s += char(0xf0 | (c >> 18));
    s += char(0x80 | ((c >> 12) & 63));
    s += char(0x80 | ((c >> 6) & 63));
    s += char(0x80 | (c & 63));
  }
}
class Parser {
public:
  explicit Parser(const std::string &s) : s(s) {
    Require(s.size() <= 1048576, "json_too_large");
    Utf8(s);
  }
  Json Run() {
    auto v = Read(0);
    Space();
    Require(p == s.size(), "invalid_json");
    return v;
  }

private:
  const std::string &s;
  size_t p = 0;
  void Space() {
    while (p < s.size() &&
           (s[p] == ' ' || s[p] == '\t' || s[p] == '\r' || s[p] == '\n'))
      ++p;
  }
  bool Eat(char c) {
    Space();
    if (p < s.size() && s[p] == c) {
      ++p;
      return true;
    }
    return false;
  }
  unsigned Hex() {
    unsigned c = 0;
    for (int i = 0; i < 4; ++i) {
      Require(p < s.size(), "invalid_json");
      char h = s[p++];
      unsigned d = h >= '0' && h <= '9'   ? h - '0'
                   : h >= 'a' && h <= 'f' ? h - 'a' + 10
                   : h >= 'A' && h <= 'F' ? h - 'A' + 10
                                          : 16;
      Require(d < 16, "invalid_json");
      c = c * 16 + d;
    }
    return c;
  }
  std::string String() {
    Require(Eat('"'), "invalid_json");
    std::string v;
    while (p < s.size()) {
      unsigned char c = s[p++];
      if (c == '"') {
        Utf8(v);
        return v;
      }
      Require(c >= 32, "invalid_json");
      if (c != '\\') {
        v += char(c);
        continue;
      }
      Require(p < s.size(), "invalid_json");
      switch (s[p++]) {
      case '"':
        v += '"';
        break;
      case '\\':
        v += '\\';
        break;
      case '/':
        v += '/';
        break;
      case 'b':
        v += '\b';
        break;
      case 'f':
        v += '\f';
        break;
      case 'n':
        v += '\n';
        break;
      case 'r':
        v += '\r';
        break;
      case 't':
        v += '\t';
        break;
      case 'u': {
        unsigned u = Hex();
        if (u >= 0xd800 && u <= 0xdbff) {
          Require(p + 2 <= s.size() && s[p] == '\\' && s[p + 1] == 'u',
                  "invalid_unicode");
          p += 2;
          unsigned l = Hex();
          Require(l >= 0xdc00 && l <= 0xdfff, "invalid_unicode");
          u = 0x10000 + ((u - 0xd800) << 10) + (l - 0xdc00);
        } else
          Require(!(u >= 0xdc00 && u <= 0xdfff), "invalid_unicode");
        Encode(u, v);
        break;
      }
      default:
        throw Error("invalid_json");
      }
    }
    throw Error("invalid_json");
  }
  Json Read(int depth) {
    Space();
    Require(depth <= 12 && p < s.size(), "invalid_json");
    char c = s[p];
    if (c == '"')
      return String();
    if (Eat('{')) {
      Json::Object o;
      if (Eat('}'))
        return o;
      do {
        auto k = String();
        for (unsigned char b : k)
          Require(b >= 32 && b < 127, "non_ascii_key");
        Require(Eat(':') && !o.contains(k), "duplicate_or_invalid_key");
        o.emplace(k, Read(depth + 1));
      } while (Eat(','));
      Require(Eat('}'), "invalid_json");
      return o;
    }
    if (Eat('[')) {
      Json::Array a;
      if (Eat(']'))
        return a;
      do {
        a.push_back(Read(depth + 1));
      } while (Eat(','));
      Require(Eat(']'), "invalid_json");
      return a;
    }
    if (s.compare(p, 4, "null") == 0) {
      p += 4;
      return nullptr;
    }
    if (s.compare(p, 4, "true") == 0) {
      p += 4;
      return true;
    }
    if (s.compare(p, 5, "false") == 0) {
      p += 5;
      return false;
    }
    size_t b = p;
    if (s[p] == '-')
      ++p;
    Require(p < s.size(), "invalid_json");
    if (s[p] == '0')
      ++p;
    else {
      Require(s[p] >= '1' && s[p] <= '9', "invalid_json");
      while (p < s.size() && s[p] >= '0' && s[p] <= '9')
        ++p;
    }
    // Only integer spelling is admitted by the native wire encoder. Rejecting
    // exponents/fractions avoids lossy numeric conversion before signatures.
    int64_t n = 0;
    auto r = std::from_chars(s.data() + b, s.data() + p, n);
    Require(r.ec == std::errc() && n >= -9007199254740991LL &&
                n <= 9007199254740991LL,
            "unsafe_number");
    return n;
  }
};
std::string Quote(const std::string &s) {
  Utf8(s);
  std::string out = "\"";
  const char *hex = "0123456789abcdef";
  for (unsigned char c : s) {
    switch (c) {
    case '"':
      out += "\\\"";
      break;
    case '\\':
      out += "\\\\";
      break;
    case '\b':
      out += "\\b";
      break;
    case '\f':
      out += "\\f";
      break;
    case '\n':
      out += "\\n";
      break;
    case '\r':
      out += "\\r";
      break;
    case '\t':
      out += "\\t";
      break;
    default:
      if (c < 32) {
        out += "\\u00";
        out += hex[c >> 4];
        out += hex[c & 15];
      } else
        out += char(c);
    }
  }
  return out + '"';
}
} // namespace
Json Parse(const std::string &s) { return Parser(s).Run(); }
std::string Canonical(const Json &j) {
  const auto &v = j.value();
  if (j.null())
    return "null";
  if (auto p = std::get_if<bool>(&v))
    return *p ? "true" : "false";
  if (auto p = std::get_if<int64_t>(&v)) {
    Require(*p >= -9007199254740991LL && *p <= 9007199254740991LL,
            "unsafe_number");
    return std::to_string(*p);
  }
  if (auto p = std::get_if<std::string>(&v))
    return Quote(*p);
  std::string s;
  bool first = true;
  if (auto p = std::get_if<Json::Object>(&v)) {
    s = "{";
    for (auto &[k, x] : *p) {
      for (unsigned char c : k)
        Require(c >= 32 && c < 127, "non_ascii_key");
      if (!first)
        s += ',';
      first = false;
      s += Quote(k) + ":" + Canonical(x);
    }
    return s + '}';
  }
  s = "[";
  for (auto &x : j.array()) {
    if (!first)
      s += ',';
    first = false;
    s += Canonical(x);
  }
  return s + ']';
}
void Exact(const Json &j, std::initializer_list<const char *> f) {
  Require(j.object().size() == f.size(), "unknown_fields");
  for (auto k : f)
    Require(j.has(k), "missing_field");
}
} // namespace surf::auth
