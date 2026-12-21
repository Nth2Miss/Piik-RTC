#pragma once
#include <cctype>
#include <cmath>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <map>
#include <string>
#include <string_view>
#include <utility>
#include <variant>
#include <vector>

namespace piik::json {

class Value {
 public:
  using Array = std::vector<Value>;
  using Object = std::map<std::string, Value>;

  enum class Type { Null, Bool, Number, String, Array, Object };

  Value() : data_(std::monostate{}) {}
  Value(std::nullptr_t) : data_(std::monostate{}) {}
  Value(bool b) : data_(b) {}
  Value(int n) : data_(static_cast<double>(n)) {}
  Value(int64_t n) : data_(static_cast<double>(n)) {}
  Value(uint32_t n) : data_(static_cast<double>(n)) {}
  Value(double n) : data_(n) {}
  Value(const char* s) : data_(std::string(s ? s : "")) {}
  Value(std::string s) : data_(std::move(s)) {}
  Value(Array a) : data_(std::move(a)) {}
  Value(Object o) : data_(std::move(o)) {}

  static Value object() { return Value(Object{}); }
  static Value array() { return Value(Array{}); }

  Type type() const { return static_cast<Type>(data_.index()); }
  bool is_null() const { return type() == Type::Null; }
  bool is_bool() const { return type() == Type::Bool; }
  bool is_number() const { return type() == Type::Number; }
  bool is_string() const { return type() == Type::String; }
  bool is_array() const { return type() == Type::Array; }
  bool is_object() const { return type() == Type::Object; }

  bool as_bool(bool fallback = false) const {
    if (auto* p = std::get_if<bool>(&data_)) return *p;
    return fallback;
  }
  double as_number(double fallback = 0.0) const {
    if (auto* p = std::get_if<double>(&data_)) return *p;
    return fallback;
  }
  int64_t as_int64(int64_t fallback = 0) const {
    if (auto* p = std::get_if<double>(&data_)) return static_cast<int64_t>(*p);
    return fallback;
  }
  int as_int(int fallback = 0) const { return static_cast<int>(as_int64(fallback)); }
  const std::string& as_string() const {
    static const std::string empty;
    if (auto* p = std::get_if<std::string>(&data_)) return *p;
    return empty;
  }
  std::string str(std::string fallback = "") const {
    if (auto* p = std::get_if<std::string>(&data_)) return *p;
    return fallback;
  }
  const Array& as_array() const {
    static const Array empty;
    if (auto* p = std::get_if<Array>(&data_)) return *p;
    return empty;
  }
  Array& as_array() {
    if (!is_array()) data_ = Array{};
    return std::get<Array>(data_);
  }
  const Object& as_object() const {
    static const Object empty;
    if (auto* p = std::get_if<Object>(&data_)) return *p;
    return empty;
  }
  Object& as_object() {
    if (!is_object()) data_ = Object{};
    return std::get<Object>(data_);
  }

  bool has(const std::string& key) const {
    auto* o = std::get_if<Object>(&data_);
    return o && o->find(key) != o->end();
  }
  const Value& get(const std::string& key) const {
    static const Value null_value;
    auto* o = std::get_if<Object>(&data_);
    if (!o) return null_value;
    auto it = o->find(key);
    return it == o->end() ? null_value : it->second;
  }
  Value& operator[](const std::string& key) {
    if (!is_object()) data_ = Object{};
    return std::get<Object>(data_)[key];
  }
  const Value& operator[](const std::string& key) const { return get(key); }

  void push(Value v) {
    as_array().push_back(std::move(v));
  }

  std::string dump() const {
    std::string out;
    out.reserve(128);
    write(out);
    return out;
  }

 private:
  static void write_string(std::string& out, const std::string& s) {
    out.push_back('"');
    for (unsigned char c : s) {
      switch (c) {
        case '"': out += "\\\""; break;
        case '\\': out += "\\\\"; break;
        case '\b': out += "\\b"; break;
        case '\f': out += "\\f"; break;
        case '\n': out += "\\n"; break;
        case '\r': out += "\\r"; break;
        case '\t': out += "\\t"; break;
        default:
          if (c < 0x20) {
            char buf[8];
            std::snprintf(buf, sizeof(buf), "\\u%04x", c);
            out += buf;
          } else {
            out.push_back(static_cast<char>(c));
          }
      }
    }
    out.push_back('"');
  }

  void write(std::string& out) const {
    switch (type()) {
      case Type::Null: out += "null"; break;
      case Type::Bool: out += std::get<bool>(data_) ? "true" : "false"; break;
      case Type::Number: {
        double d = std::get<double>(data_);
        if (!std::isfinite(d)) {
          out += "null";
        } else if (std::floor(d) == d && std::fabs(d) < 9007199254740992.0) {
          out += std::to_string(static_cast<int64_t>(d));
        } else {
          char buf[64];
          std::snprintf(buf, sizeof(buf), "%.15g", d);
          out += buf;
        }
        break;
      }
      case Type::String: write_string(out, std::get<std::string>(data_)); break;
      case Type::Array: {
        out.push_back('[');
        const auto& a = std::get<Array>(data_);
        for (size_t i = 0; i < a.size(); ++i) {
          if (i) out.push_back(',');
          a[i].write(out);
        }
        out.push_back(']');
        break;
      }
      case Type::Object: {
        out.push_back('{');
        const auto& o = std::get<Object>(data_);
        bool first = true;
        for (const auto& [k, v] : o) {
          if (!first) out.push_back(',');
          first = false;
          write_string(out, k);
          out.push_back(':');
          v.write(out);
        }
        out.push_back('}');
        break;
      }
    }
  }

  std::variant<std::monostate, bool, double, std::string, Array, Object> data_;
};

class Parser {
 public:
  explicit Parser(std::string_view input) : s_(input) {}

  bool parse(Value& out) {
    skip_ws();
    if (!parse_value(out, 0)) return false;
    skip_ws();
    return pos_ == s_.size();
  }

 private:
  void skip_ws() {
    while (pos_ < s_.size() && (s_[pos_] == ' ' || s_[pos_] == '\t' || s_[pos_] == '\r' || s_[pos_] == '\n')) ++pos_;
  }
  bool match(std::string_view lit) {
    if (s_.substr(pos_, lit.size()) == lit) {
      pos_ += lit.size();
      return true;
    }
    return false;
  }
  static void append_utf8(std::string& out, uint32_t cp) {
    if (cp <= 0x7F) {
      out.push_back(static_cast<char>(cp));
    } else if (cp <= 0x7FF) {
      out.push_back(static_cast<char>(0xC0 | (cp >> 6)));
      out.push_back(static_cast<char>(0x80 | (cp & 0x3F)));
    } else if (cp <= 0xFFFF) {
      out.push_back(static_cast<char>(0xE0 | (cp >> 12)));
      out.push_back(static_cast<char>(0x80 | ((cp >> 6) & 0x3F)));
      out.push_back(static_cast<char>(0x80 | (cp & 0x3F)));
    } else if (cp <= 0x10FFFF) {
      out.push_back(static_cast<char>(0xF0 | (cp >> 18)));
      out.push_back(static_cast<char>(0x80 | ((cp >> 12) & 0x3F)));
      out.push_back(static_cast<char>(0x80 | ((cp >> 6) & 0x3F)));
      out.push_back(static_cast<char>(0x80 | (cp & 0x3F)));
    }
  }
  bool parse_hex4(uint32_t& out) {
    if (pos_ + 4 > s_.size()) return false;
    out = 0;
    for (int i = 0; i < 4; ++i) {
      char c = s_[pos_++];
      out <<= 4;
      if (c >= '0' && c <= '9') out |= static_cast<uint32_t>(c - '0');
      else if (c >= 'a' && c <= 'f') out |= static_cast<uint32_t>(c - 'a' + 10);
      else if (c >= 'A' && c <= 'F') out |= static_cast<uint32_t>(c - 'A' + 10);
      else return false;
    }
    return true;
  }
  bool parse_string(std::string& out) {
    if (pos_ >= s_.size() || s_[pos_] != '"') return false;
    ++pos_;
    out.clear();
    while (pos_ < s_.size()) {
      char c = s_[pos_++];
      if (c == '"') return true;
      if (c == '\\') {
        if (pos_ >= s_.size()) return false;
        char e = s_[pos_++];
        switch (e) {
          case '"': out.push_back('"'); break;
          case '\\': out.push_back('\\'); break;
          case '/': out.push_back('/'); break;
          case 'b': out.push_back('\b'); break;
          case 'f': out.push_back('\f'); break;
          case 'n': out.push_back('\n'); break;
          case 'r': out.push_back('\r'); break;
          case 't': out.push_back('\t'); break;
          case 'u': {
            uint32_t cp = 0;
            if (!parse_hex4(cp)) return false;
            if (cp >= 0xD800 && cp <= 0xDBFF) {
              if (pos_ + 2 <= s_.size() && s_[pos_] == '\\' && s_[pos_ + 1] == 'u') {
                pos_ += 2;
                uint32_t low = 0;
                if (!parse_hex4(low)) return false;
                if (low >= 0xDC00 && low <= 0xDFFF) {
                  cp = 0x10000 + (((cp - 0xD800) << 10) | (low - 0xDC00));
                }
              }
            }
            append_utf8(out, cp);
            break;
          }
          default: return false;
        }
      } else {
        out.push_back(c);
      }
    }
    return false;
  }
  bool parse_number(Value& out) {
    size_t start = pos_;
    if (pos_ < s_.size() && s_[pos_] == '-') ++pos_;
    if (pos_ >= s_.size()) return false;
    if (s_[pos_] == '0') ++pos_;
    else if (std::isdigit(static_cast<unsigned char>(s_[pos_]))) {
      while (pos_ < s_.size() && std::isdigit(static_cast<unsigned char>(s_[pos_]))) ++pos_;
    } else return false;
    if (pos_ < s_.size() && s_[pos_] == '.') {
      ++pos_;
      if (pos_ >= s_.size() || !std::isdigit(static_cast<unsigned char>(s_[pos_]))) return false;
      while (pos_ < s_.size() && std::isdigit(static_cast<unsigned char>(s_[pos_]))) ++pos_;
    }
    if (pos_ < s_.size() && (s_[pos_] == 'e' || s_[pos_] == 'E')) {
      ++pos_;
      if (pos_ < s_.size() && (s_[pos_] == '+' || s_[pos_] == '-')) ++pos_;
      if (pos_ >= s_.size() || !std::isdigit(static_cast<unsigned char>(s_[pos_]))) return false;
      while (pos_ < s_.size() && std::isdigit(static_cast<unsigned char>(s_[pos_]))) ++pos_;
    }
    std::string token(s_.substr(start, pos_ - start));
    char* end = nullptr;
    double val = std::strtod(token.c_str(), &end);
    if (end != token.c_str() + token.size()) return false;
    out = Value(val);
    return true;
  }
  bool parse_value(Value& out, int depth) {
    if (depth > 64 || pos_ >= s_.size()) return false;
    char c = s_[pos_];
    if (c == 'n') {
      if (!match("null")) return false;
      out = Value(nullptr);
      return true;
    }
    if (c == 't') {
      if (!match("true")) return false;
      out = Value(true);
      return true;
    }
    if (c == 'f') {
      if (!match("false")) return false;
      out = Value(false);
      return true;
    }
    if (c == '"') {
      std::string s;
      if (!parse_string(s)) return false;
      out = Value(std::move(s));
      return true;
    }
    if (c == '[') {
      ++pos_;
      skip_ws();
      Value arr = Value::array();
      if (pos_ < s_.size() && s_[pos_] == ']') { ++pos_; out = std::move(arr); return true; }
      while (true) {
        skip_ws();
        Value item;
        if (!parse_value(item, depth + 1)) return false;
        arr.push(std::move(item));
        skip_ws();
        if (pos_ < s_.size() && s_[pos_] == ',') { ++pos_; continue; }
        if (pos_ < s_.size() && s_[pos_] == ']') { ++pos_; out = std::move(arr); return true; }
        return false;
      }
    }
    if (c == '{') {
      ++pos_;
      skip_ws();
      Value obj = Value::object();
      if (pos_ < s_.size() && s_[pos_] == '}') { ++pos_; out = std::move(obj); return true; }
      while (true) {
        skip_ws();
        std::string key;
        if (!parse_string(key)) return false;
        skip_ws();
        if (pos_ >= s_.size() || s_[pos_] != ':') return false;
        ++pos_;
        skip_ws();
        Value val;
        if (!parse_value(val, depth + 1)) return false;
        obj[key] = std::move(val);
        skip_ws();
        if (pos_ < s_.size() && s_[pos_] == ',') { ++pos_; continue; }
        if (pos_ < s_.size() && s_[pos_] == '}') { ++pos_; out = std::move(obj); return true; }
        return false;
      }
    }
    return parse_number(out);
  }

  std::string_view s_;
  size_t pos_ = 0;
};

inline bool parse(std::string_view input, Value& out) {
  Parser p(input);
  return p.parse(out);
}

inline Value parse_or_null(std::string_view input) {
  Value v;
  return parse(input, v) ? v : Value(nullptr);
}

}  // namespace piik::json
