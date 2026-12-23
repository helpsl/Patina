#include "json.hpp"

#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <stdexcept>

namespace patina::json {

namespace {

class Parser {
 public:
  explicit Parser(const std::string& t) : t_(t) {}
  Value doc() {
    Value v = value();
    ws();
    if (i_ != t_.size()) fail("trailing text");
    return v;
  }

 private:
  const std::string& t_;
  size_t i_ = 0;
  [[noreturn]] void fail(const std::string& m) const { throw std::invalid_argument("JSON at " + std::to_string(i_) + ": " + m); }
  void ws() {
    while (i_ < t_.size() && (t_[i_] == ' ' || t_[i_] == '\n' || t_[i_] == '\r' || t_[i_] == '\t')) ++i_;
  }
  bool lit(const char* w) {
    const size_t n = std::char_traits<char>::length(w);
    if (t_.compare(i_, n, w) == 0) { i_ += n; return true; }
    return false;
  }
  Value value() {
    ws();
    if (i_ >= t_.size()) fail("unexpected end");
    const char c = t_[i_];
    if (c == '{') {
      ++i_;
      Value v = Value::object();
      ws();
      if (i_ < t_.size() && t_[i_] == '}') { ++i_; return v; }
      for (;;) {
        ws();
        if (i_ >= t_.size() || t_[i_] != '"') fail("expected a member name");
        std::string k = str();
        ws();
        if (i_ >= t_.size() || t_[i_] != ':') fail("expected ':'");
        ++i_;
        v.o.emplace_back(std::move(k), value());
        ws();
        if (i_ < t_.size() && t_[i_] == ',') { ++i_; continue; }
        if (i_ < t_.size() && t_[i_] == '}') { ++i_; return v; }
        fail("expected ',' or '}'");
      }
    }
    if (c == '[') {
      ++i_;
      Value v = Value::array();
      ws();
      if (i_ < t_.size() && t_[i_] == ']') { ++i_; return v; }
      for (;;) {
        v.a.push_back(value());
        ws();
        if (i_ < t_.size() && t_[i_] == ',') { ++i_; continue; }
        if (i_ < t_.size() && t_[i_] == ']') { ++i_; return v; }
        fail("expected ',' or ']'");
      }
    }
    if (c == '"') return Value(str());
    if (lit("true")) return Value(true);
    if (lit("false")) return Value(false);
    if (lit("null")) return Value();
    const char* b = t_.c_str() + i_;
    char* e = nullptr;
    const double d = std::strtod(b, &e);
    if (e == b) fail("bad value");
    i_ += static_cast<size_t>(e - b);
    return Value(d);
  }
  std::string str() {
    ++i_;   // the opening quote
    std::string out;
    while (i_ < t_.size() && t_[i_] != '"') {
      char c = t_[i_++];
      if (c == '\\') {
        if (i_ >= t_.size()) fail("bad escape");
        const char e = t_[i_++];
        switch (e) {
          case '"': out += '"'; break;
          case '\\': out += '\\'; break;
          case '/': out += '/'; break;
          case 'b': out += '\b'; break;
          case 'f': out += '\f'; break;
          case 'n': out += '\n'; break;
          case 'r': out += '\r'; break;
          case 't': out += '\t'; break;
          case 'u': {
            if (i_ + 4 > t_.size()) fail("bad \\u escape");
            unsigned cp = static_cast<unsigned>(std::strtoul(t_.substr(i_, 4).c_str(), nullptr, 16));
            i_ += 4;
            if (cp >= 0xD800 && cp < 0xDC00 && i_ + 6 <= t_.size() && t_[i_] == '\\' && t_[i_ + 1] == 'u') {
              const unsigned lo = static_cast<unsigned>(std::strtoul(t_.substr(i_ + 2, 4).c_str(), nullptr, 16));
              cp = 0x10000 + ((cp - 0xD800) << 10) + (lo - 0xDC00);
              i_ += 6;
            }
            // UTF-8
            if (cp < 0x80) out += static_cast<char>(cp);
            else if (cp < 0x800) { out += static_cast<char>(0xC0 | (cp >> 6)); out += static_cast<char>(0x80 | (cp & 0x3F)); }
            else if (cp < 0x10000) {
              out += static_cast<char>(0xE0 | (cp >> 12)); out += static_cast<char>(0x80 | ((cp >> 6) & 0x3F)); out += static_cast<char>(0x80 | (cp & 0x3F));
            } else {
              out += static_cast<char>(0xF0 | (cp >> 18)); out += static_cast<char>(0x80 | ((cp >> 12) & 0x3F));
              out += static_cast<char>(0x80 | ((cp >> 6) & 0x3F)); out += static_cast<char>(0x80 | (cp & 0x3F));
            }
            break;
          }
          default: fail("bad escape");
        }
      } else {
        out += c;
      }
    }
    if (i_ >= t_.size()) fail("unterminated string");
    ++i_;
    return out;
  }
};

void quote(std::string& out, const std::string& s) {
  out += '"';
  for (const char c : s) {
    switch (c) {
      case '"': out += "\\\""; break;
      case '\\': out += "\\\\"; break;
      case '\n': out += "\\n"; break;
      case '\r': out += "\\r"; break;
      case '\t': out += "\\t"; break;
      default:
        if (static_cast<unsigned char>(c) < 0x20) {
          char b[8];
          std::snprintf(b, sizeof b, "\\u%04x", c);
          out += b;
        } else {
          out += c;
        }
    }
  }
  out += '"';
}

bool flat(const Value& v) {   // short arrays of numbers / strings print on one line
  if (v.type != Value::Array || v.a.size() > 8) return false;
  for (const auto& x : v.a)
    if (x.type == Value::Array || x.type == Value::Object) return false;
  return true;
}

void emit(std::string& out, const Value& v, int depth) {
  auto nl = [&](int d) {
    out += '\n';
    out.append(static_cast<size_t>(2 * d), ' ');
  };
  switch (v.type) {
    case Value::Null: out += "null"; break;
    case Value::Bool: out += v.b ? "true" : "false"; break;
    case Value::Number: out += number(v.n); break;
    case Value::String: quote(out, v.s); break;
    case Value::Array:
      if (v.a.empty()) { out += "[]"; break; }
      if (flat(v)) {
        out += '[';
        for (size_t k = 0; k < v.a.size(); ++k) {
          if (k) out += ", ";
          emit(out, v.a[k], depth + 1);
        }
        out += ']';
        break;
      }
      out += '[';
      for (size_t k = 0; k < v.a.size(); ++k) {
        if (k) out += ',';
        nl(depth + 1);
        emit(out, v.a[k], depth + 1);
      }
      nl(depth);
      out += ']';
      break;
    case Value::Object:
      if (v.o.empty()) { out += "{}"; break; }
      out += '{';
      for (size_t k = 0; k < v.o.size(); ++k) {
        if (k) out += ',';
        nl(depth + 1);
        quote(out, v.o[k].first);
        out += ": ";
        emit(out, v.o[k].second, depth + 1);
      }
      nl(depth);
      out += '}';
      break;
  }
}

}  // namespace

std::string number(double v) {
  if (!std::isfinite(v)) throw std::invalid_argument("JSON cannot hold a non-finite number");
  if (v == 0) return std::signbit(v) ? "-0" : "0";
  char b[40];
  for (int p = 1; p <= 17; ++p) {
    std::snprintf(b, sizeof b, "%.*g", p, v);
    if (std::strtod(b, nullptr) == v) return b;
  }
  return b;
}

Value parse(const std::string& text) { return Parser(text).doc(); }

std::string write(const Value& v) {
  std::string out;
  emit(out, v, 0);
  out += '\n';
  return out;
}

}  // namespace patina::json
