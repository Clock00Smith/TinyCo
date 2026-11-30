#include "tinyserver/json_envelope.hpp"

#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <string>

namespace tinyserver {

namespace {

constexpr int kMaxDepth = 32;

struct Cursor {
  const std::string& text;
  size_t pos{0};
};

void SkipWs(Cursor& cursor) {
  while (cursor.pos < cursor.text.size()) {
    const char ch = cursor.text[cursor.pos];
    if (ch == ' ' || ch == '\t' || ch == '\n' || ch == '\r') {
      ++cursor.pos;
      continue;
    }
    break;
  }
}

bool Consume(Cursor& cursor, char expected) {
  if (cursor.pos < cursor.text.size() && cursor.text[cursor.pos] == expected) {
    ++cursor.pos;
    return true;
  }
  return false;
}

bool ParseString(Cursor& cursor, std::string* out) {
  if (!Consume(cursor, '"')) {
    return false;
  }
  out->clear();
  while (cursor.pos < cursor.text.size()) {
    const char ch = cursor.text[cursor.pos++];
    if (ch == '"') {
      return true;
    }
    if (ch != '\\') {
      out->push_back(ch);
      continue;
    }
    if (cursor.pos >= cursor.text.size()) {
      return false;
    }
    const char esc = cursor.text[cursor.pos++];
    switch (esc) {
      case '"': out->push_back('"'); break;
      case '\\': out->push_back('\\'); break;
      case '/': out->push_back('/'); break;
      case 'b': out->push_back('\b'); break;
      case 'f': out->push_back('\f'); break;
      case 'n': out->push_back('\n'); break;
      case 'r': out->push_back('\r'); break;
      case 't': out->push_back('\t'); break;
      case 'u': {
        if (cursor.pos + 4 > cursor.text.size()) {
          return false;
        }
        // 路由/字段名都是 ASCII；\u 转义原样保留，够用且不引入代理对处理。
        out->append("\\u");
        out->append(cursor.text, cursor.pos, 4);
        cursor.pos += 4;
        break;
      }
      default:
        return false;
    }
  }
  return false;
}

bool ParseNumber(Cursor& cursor, int64_t* out) {
  const size_t begin = cursor.pos;
  if (cursor.pos < cursor.text.size() &&
      (cursor.text[cursor.pos] == '-' || cursor.text[cursor.pos] == '+')) {
    ++cursor.pos;
  }
  const size_t digits_begin = cursor.pos;
  while (cursor.pos < cursor.text.size() && cursor.text[cursor.pos] >= '0' &&
         cursor.text[cursor.pos] <= '9') {
    ++cursor.pos;
  }
  if (cursor.pos == digits_begin) {
    return false;
  }

  bool is_integer = true;
  if (cursor.pos < cursor.text.size() && cursor.text[cursor.pos] == '.') {
    is_integer = false;
    ++cursor.pos;
    while (cursor.pos < cursor.text.size() && cursor.text[cursor.pos] >= '0' &&
           cursor.text[cursor.pos] <= '9') {
      ++cursor.pos;
    }
  }
  if (cursor.pos < cursor.text.size() &&
      (cursor.text[cursor.pos] == 'e' || cursor.text[cursor.pos] == 'E')) {
    is_integer = false;
    ++cursor.pos;
    if (cursor.pos < cursor.text.size() &&
        (cursor.text[cursor.pos] == '+' || cursor.text[cursor.pos] == '-')) {
      ++cursor.pos;
    }
    while (cursor.pos < cursor.text.size() && cursor.text[cursor.pos] >= '0' &&
           cursor.text[cursor.pos] <= '9') {
      ++cursor.pos;
    }
  }

  *out = is_integer ? std::strtoll(cursor.text.c_str() + begin, nullptr, 10) : 0;
  return true;
}

bool SkipLiteral(Cursor& cursor, const char* literal) {
  const size_t len = std::strlen(literal);
  if (cursor.text.compare(cursor.pos, len, literal) == 0) {
    cursor.pos += len;
    return true;
  }
  return false;
}

bool SkipValue(Cursor& cursor, int depth) {
  if (depth > kMaxDepth) {
    return false;
  }
  SkipWs(cursor);
  if (cursor.pos >= cursor.text.size()) {
    return false;
  }

  const char ch = cursor.text[cursor.pos];
  if (ch == '"') {
    std::string ignored;
    return ParseString(cursor, &ignored);
  }
  if (ch == '{') {
    ++cursor.pos;
    SkipWs(cursor);
    if (Consume(cursor, '}')) {
      return true;
    }
    for (;;) {
      SkipWs(cursor);
      std::string key;
      if (!ParseString(cursor, &key)) {
        return false;
      }
      SkipWs(cursor);
      if (!Consume(cursor, ':')) {
        return false;
      }
      if (!SkipValue(cursor, depth + 1)) {
        return false;
      }
      SkipWs(cursor);
      if (Consume(cursor, ',')) {
        continue;
      }
      return Consume(cursor, '}');
    }
  }
  if (ch == '[') {
    ++cursor.pos;
    SkipWs(cursor);
    if (Consume(cursor, ']')) {
      return true;
    }
    for (;;) {
      if (!SkipValue(cursor, depth + 1)) {
        return false;
      }
      SkipWs(cursor);
      if (Consume(cursor, ',')) {
        continue;
      }
      return Consume(cursor, ']');
    }
  }
  if (ch == 't') {
    return SkipLiteral(cursor, "true");
  }
  if (ch == 'f') {
    return SkipLiteral(cursor, "false");
  }
  if (ch == 'n') {
    return SkipLiteral(cursor, "null");
  }

  int64_t number = 0;
  return ParseNumber(cursor, &number);
}

void AppendEscaped(const std::string& text, std::string* out) {
  out->push_back('"');
  for (const char ch : text) {
    switch (ch) {
      case '"': out->append("\\\""); break;
      case '\\': out->append("\\\\"); break;
      case '\n': out->append("\\n"); break;
      case '\r': out->append("\\r"); break;
      case '\t': out->append("\\t"); break;
      default:
        if (static_cast<unsigned char>(ch) < 0x20) {
          char buf[7];
          std::snprintf(buf, sizeof(buf), "\\u%04x", static_cast<unsigned char>(ch));
          out->append(buf);
        } else {
          out->push_back(ch);
        }
    }
  }
  out->push_back('"');
}

}  // namespace

bool ParseJsonEnvelope(const std::string& text, JsonEnvelope* out) {
  *out = JsonEnvelope{};
  Cursor cursor{text, 0};

  SkipWs(cursor);
  if (!Consume(cursor, '{')) {
    return false;
  }
  SkipWs(cursor);
  if (Consume(cursor, '}')) {
    SkipWs(cursor);
    return cursor.pos == text.size();
  }

  for (;;) {
    SkipWs(cursor);
    std::string key;
    if (!ParseString(cursor, &key)) {
      return false;
    }
    SkipWs(cursor);
    if (!Consume(cursor, ':')) {
      return false;
    }
    SkipWs(cursor);

    const size_t value_begin = cursor.pos;
    if (key == "cmd") {
      int64_t value = 0;
      if (!ParseNumber(cursor, &value) || out->has_cmd) {
        return false;
      }
      out->has_cmd = true;
      out->cmd = static_cast<int32_t>(value);
    } else if (key == "seq") {
      int64_t value = 0;
      if (!ParseNumber(cursor, &value) || out->has_seq) {
        return false;
      }
      out->has_seq = true;
      out->seq = static_cast<int32_t>(value);
    } else if (key == "uid") {
      int64_t value = 0;
      if (!ParseNumber(cursor, &value) || out->has_uid) {
        return false;
      }
      out->has_uid = true;
      out->uid = value;
    } else if (key == "name" || key == "path") {
      // 两种写法等价；重复或空都当非法。
      if (!out->name.empty()) {
        return false;
      }
      if (!ParseString(cursor, &out->name) || out->name.empty()) {
        return false;
      }
    } else if (key == "msg" || key == "data") {
      if (!SkipValue(cursor, 0) || out->has_data) {
        return false;
      }
      out->has_data = true;
      out->data.assign(text, value_begin, cursor.pos - value_begin);
    } else {
      if (!SkipValue(cursor, 0)) {
        return false;
      }
    }

    SkipWs(cursor);
    if (Consume(cursor, ',')) {
      continue;
    }
    if (Consume(cursor, '}')) {
      break;
    }
    return false;
  }

  SkipWs(cursor);
  return cursor.pos == text.size();
}

std::string BuildJsonReply(const std::string& name, int32_t cmd, int32_t seq, int32_t code,
                           const char* data, int32_t len) {
  std::string out;
  out.reserve(64 + (len > 0 ? static_cast<size_t>(len) : 0));
  out += '{';
  if (!name.empty()) {
    out += "\"name\":";
    AppendEscaped(name, &out);
  } else {
    out += "\"cmd\":";
    out += std::to_string(cmd);
  }
  out += ",\"seq\":";
  out += std::to_string(seq);
  out += ",\"code\":";
  out += std::to_string(code);
  out += ",\"msg\":";
  if (len > 0) {
    out.append(data, static_cast<size_t>(len));
  } else {
    out += "null";
  }
  out += '}';
  return out;
}

}  // namespace tinyserver
