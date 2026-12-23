#pragma once
// A small JSON value, parser and writer (no dependencies). Objects keep their
// members in order. Numbers are written as the shortest text that parses back
// to the same double.

#include <string>
#include <utility>
#include <vector>

namespace patina::json {

struct Value {
  enum Type { Null, Bool, Number, String, Array, Object } type = Null;
  bool b = false;
  double n = 0;
  std::string s;
  std::vector<Value> a;
  std::vector<std::pair<std::string, Value>> o;

  Value() = default;
  Value(bool v) : type(Bool), b(v) {}
  Value(double v) : type(Number), n(v) {}
  Value(int v) : type(Number), n(v) {}
  Value(const char* v) : type(String), s(v) {}
  Value(std::string v) : type(String), s(std::move(v)) {}
  static Value array() { Value v; v.type = Array; return v; }
  static Value object() { Value v; v.type = Object; return v; }

  // objects
  Value& set(const std::string& k, Value v) { o.emplace_back(k, std::move(v)); return o.back().second; }
  const Value* get(const std::string& k) const {
    for (const auto& [key, v] : o)
      if (key == k) return &v;
    return nullptr;
  }
  // arrays
  Value& push(Value v) { a.push_back(std::move(v)); return a.back(); }
};

Value parse(const std::string& text);   // throws std::invalid_argument with the offset
std::string write(const Value& v);       // indented
std::string number(double v);            // shortest round-trip text

}  // namespace patina::json
