#include "mini_json.h"

#include <cmath>
#include <cstdlib>

namespace agy {
namespace {

constexpr int kMaxDepth = 64;

void AppendUtf8(std::string& out, uint32_t cp) {
  if (cp <= 0x7F) {
    out.push_back(static_cast<char>(cp));
  } else if (cp <= 0x7FF) {
    out.push_back(static_cast<char>(0xC0 | ((cp >> 6) & 0x1F)));
    out.push_back(static_cast<char>(0x80 | (cp & 0x3F)));
  } else if (cp <= 0xFFFF) {
    out.push_back(static_cast<char>(0xE0 | ((cp >> 12) & 0x0F)));
    out.push_back(static_cast<char>(0x80 | ((cp >> 6) & 0x3F)));
    out.push_back(static_cast<char>(0x80 | (cp & 0x3F)));
  } else if (cp <= 0x10FFFF) {
    out.push_back(static_cast<char>(0xF0 | ((cp >> 18) & 0x07)));
    out.push_back(static_cast<char>(0x80 | ((cp >> 12) & 0x3F)));
    out.push_back(static_cast<char>(0x80 | ((cp >> 6) & 0x3F)));
    out.push_back(static_cast<char>(0x80 | (cp & 0x3F)));
  }
}

class Parser {
 public:
  explicit Parser(const std::string& src) : src_(src), pos_(0) {}

  bool ParseRoot(JsonValue& out) {
    SkipWs();
    if (!ParseValue(out, 0)) return false;
    SkipWs();
    return pos_ == src_.size();
  }

 private:
  void SkipWs() {
    while (pos_ < src_.size()) {
      char c = src_[pos_];
      if (c == ' ' || c == '\t' || c == '\r' || c == '\n') {
        ++pos_;
      } else {
        break;
      }
    }
  }

  bool ParseHex4(uint32_t& out) {
    if (pos_ + 4 > src_.size()) return false;
    uint32_t val = 0;
    for (int i = 0; i < 4; ++i) {
      char c = src_[pos_++];
      val <<= 4;
      if (c >= '0' && c <= '9') val |= static_cast<uint32_t>(c - '0');
      else if (c >= 'a' && c <= 'f') val |= static_cast<uint32_t>(c - 'a' + 10);
      else if (c >= 'A' && c <= 'F') val |= static_cast<uint32_t>(c - 'A' + 10);
      else return false;
    }
    out = val;
    return true;
  }

  bool ParseString(std::string& out) {
    if (pos_ >= src_.size() || src_[pos_] != '"') return false;
    ++pos_;
    out.clear();
    while (pos_ < src_.size()) {
      char c = src_[pos_++];
      if (c == '"') return true;
      if (static_cast<unsigned char>(c) < 0x20) return false;
      if (c != '\\') {
        out.push_back(c);
        continue;
      }
      if (pos_ >= src_.size()) return false;
      char esc = src_[pos_++];
      switch (esc) {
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
          if (!ParseHex4(cp)) return false;
          // Combine UTF-16 surrogate pair into a single Unicode scalar value.
          if (cp >= 0xD800 && cp <= 0xDBFF) {
            if (pos_ + 6 <= src_.size() && src_[pos_] == '\\' && src_[pos_ + 1] == 'u') {
              pos_ += 2;
              uint32_t low = 0;
              if (!ParseHex4(low)) return false;
              if (low >= 0xDC00 && low <= 0xDFFF) {
                cp = 0x10000 + (((cp - 0xD800) << 10) | (low - 0xDC00));
              }
            }
          }
          AppendUtf8(out, cp);
          break;
        }
        default:
          return false;
      }
    }
    return false;
  }

  bool ParseNumber(double& out) {
    const size_t start = pos_;
    if (pos_ < src_.size() && src_[pos_] == '-') ++pos_;
    if (pos_ >= src_.size()) return false;
    if (src_[pos_] == '0') {
      ++pos_;
    } else if (src_[pos_] >= '1' && src_[pos_] <= '9') {
      while (pos_ < src_.size() && src_[pos_] >= '0' && src_[pos_] <= '9') ++pos_;
    } else {
      return false;
    }

    if (pos_ < src_.size() && src_[pos_] == '.') {
      ++pos_;
      if (pos_ >= src_.size() || src_[pos_] < '0' || src_[pos_] > '9') return false;
      while (pos_ < src_.size() && src_[pos_] >= '0' && src_[pos_] <= '9') ++pos_;
    }

    if (pos_ < src_.size() && (src_[pos_] == 'e' || src_[pos_] == 'E')) {
      ++pos_;
      if (pos_ < src_.size() && (src_[pos_] == '+' || src_[pos_] == '-')) ++pos_;
      if (pos_ >= src_.size() || src_[pos_] < '0' || src_[pos_] > '9') return false;
      while (pos_ < src_.size() && src_[pos_] >= '0' && src_[pos_] <= '9') ++pos_;
    }

    std::string token = src_.substr(start, pos_ - start);
    char* endPtr = nullptr;
    double val = std::strtod(token.c_str(), &endPtr);
    if (!endPtr || *endPtr != '\0' || !std::isfinite(val)) return false;
    out = val;
    return true;
  }

  bool ParseArray(JsonValue& out, int depth) {
    if (depth >= kMaxDepth) return false;
    ++pos_;  // '['
    out.type = JsonType::Array;
    out.arrVal.clear();
    SkipWs();
    if (pos_ < src_.size() && src_[pos_] == ']') {
      ++pos_;
      return true;
    }
    while (pos_ < src_.size()) {
      JsonValue elem;
      if (!ParseValue(elem, depth + 1)) return false;
      out.arrVal.push_back(std::move(elem));
      SkipWs();
      if (pos_ >= src_.size()) return false;
      if (src_[pos_] == ']') {
        ++pos_;
        return true;
      }
      if (src_[pos_] != ',') return false;
      ++pos_;
      SkipWs();
    }
    return false;
  }

  bool ParseObject(JsonValue& out, int depth) {
    if (depth >= kMaxDepth) return false;
    ++pos_;  // '{'
    out.type = JsonType::Object;
    out.objVal.clear();
    SkipWs();
    if (pos_ < src_.size() && src_[pos_] == '}') {
      ++pos_;
      return true;
    }
    while (pos_ < src_.size()) {
      std::string key;
      if (!ParseString(key)) return false;
      SkipWs();
      if (pos_ >= src_.size() || src_[pos_] != ':') return false;
      ++pos_;
      SkipWs();
      JsonValue val;
      if (!ParseValue(val, depth + 1)) return false;
      out.objVal[std::move(key)] = std::move(val);
      SkipWs();
      if (pos_ >= src_.size()) return false;
      if (src_[pos_] == '}') {
        ++pos_;
        return true;
      }
      if (src_[pos_] != ',') return false;
      ++pos_;
      SkipWs();
    }
    return false;
  }

  bool ParseValue(JsonValue& out, int depth) {
    SkipWs();
    if (pos_ >= src_.size()) return false;
    char c = src_[pos_];
    if (c == '{') return ParseObject(out, depth);
    if (c == '[') return ParseArray(out, depth);
    if (c == '"') {
      out.type = JsonType::String;
      return ParseString(out.strVal);
    }
    if (c == 't' && src_.compare(pos_, 4, "true") == 0) {
      pos_ += 4;
      out.type = JsonType::Bool;
      out.boolVal = true;
      return true;
    }
    if (c == 'f' && src_.compare(pos_, 5, "false") == 0) {
      pos_ += 5;
      out.type = JsonType::Bool;
      out.boolVal = false;
      return true;
    }
    if (c == 'n' && src_.compare(pos_, 4, "null") == 0) {
      pos_ += 4;
      out.type = JsonType::Null;
      return true;
    }
    if (c == '-' || (c >= '0' && c <= '9')) {
      out.type = JsonType::Number;
      return ParseNumber(out.numVal);
    }
    return false;
  }

  const std::string& src_;
  size_t pos_;
};

}  // namespace

const JsonValue* JsonValue::Get(const std::string& key) const {
  if (type != JsonType::Object) return nullptr;
  auto it = objVal.find(key);
  return (it != objVal.end()) ? &it->second : nullptr;
}

std::string JsonValue::GetString(const std::string& key, const std::string& fallback) const {
  const JsonValue* v = Get(key);
  return (v && v->isString()) ? v->strVal : fallback;
}

double JsonValue::GetNumber(const std::string& key, double fallback) const {
  const JsonValue* v = Get(key);
  return (v && v->isNumber()) ? v->numVal : fallback;
}

int JsonValue::GetInt(const std::string& key, int fallback) const {
  const JsonValue* v = Get(key);
  return (v && v->isNumber()) ? static_cast<int>(std::lround(v->numVal)) : fallback;
}

bool JsonValue::GetBool(const std::string& key, bool fallback) const {
  const JsonValue* v = Get(key);
  return (v && v->isBool()) ? v->boolVal : fallback;
}

bool ParseJson(const std::string& text, JsonValue& out) {
  out = JsonValue{};
  Parser p(text);
  return p.ParseRoot(out);
}

}  // namespace agy
