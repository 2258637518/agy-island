#pragma once

#include <cstdint>
#include <map>
#include <string>
#include <vector>

namespace agy {

enum class JsonType {
  Null = 0,
  Bool,
  Number,
  String,
  Array,
  Object,
};

struct JsonValue {
  JsonType type = JsonType::Null;
  bool boolVal = false;
  double numVal = 0.0;
  std::string strVal;
  std::vector<JsonValue> arrVal;
  std::map<std::string, JsonValue> objVal;

  bool isNull() const { return type == JsonType::Null; }
  bool isBool() const { return type == JsonType::Bool; }
  bool isNumber() const { return type == JsonType::Number; }
  bool isString() const { return type == JsonType::String; }
  bool isArray() const { return type == JsonType::Array; }
  bool isObject() const { return type == JsonType::Object; }

  const JsonValue* Get(const std::string& key) const;
  std::string GetString(const std::string& key, const std::string& fallback = "") const;
  double GetNumber(const std::string& key, double fallback = 0.0) const;
  int GetInt(const std::string& key, int fallback = 0) const;
  bool GetBool(const std::string& key, bool fallback = false) const;
};

bool ParseJson(const std::string& text, JsonValue& out);

}  // namespace agy
