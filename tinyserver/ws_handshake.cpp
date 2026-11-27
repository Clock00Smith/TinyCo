#include "tinyserver/ws_handshake.hpp"

#include <openssl/evp.h>

#include <cstring>
#include <string>

namespace tinyserver {

namespace {

constexpr char kGuid[] = "258EAFA5-E914-47DA-95CA-C5AB0DC85B11";
constexpr size_t kGuidLen = sizeof(kGuid) - 1;

std::string ToLower(std::string text) {
  for (char& ch : text) {
    if (ch >= 'A' && ch <= 'Z') {
      ch = static_cast<char>(ch - 'A' + 'a');
    }
  }
  return text;
}

std::string Trim(const std::string& text) {
  size_t begin = 0;
  size_t end = text.size();
  while (begin < end && (text[begin] == ' ' || text[begin] == '\t')) {
    ++begin;
  }
  while (end > begin && (text[end - 1] == ' ' || text[end - 1] == '\t' || text[end - 1] == '\r')) {
    --end;
  }
  return text.substr(begin, end - begin);
}

// 在请求头里找某个字段（大小写不敏感），返回去掉首尾空白后的值。
std::string FindHeader(const std::string& request, const std::string& name) {
  const std::string lower = ToLower(request);
  const std::string key = ToLower(name) + ":";
  size_t pos = lower.find("\r\n" + key);
  if (pos == std::string::npos) {
    return std::string();
  }
  pos += 2 + key.size();
  const size_t end = request.find("\r\n", pos);
  if (end == std::string::npos) {
    return std::string();
  }
  return Trim(request.substr(pos, end - pos));
}

std::string BadRequest(int status, const char* reason, const char* body) {
  std::string out = "HTTP/1.1 " + std::to_string(status) + " " + reason + "\r\n";
  out += "Content-Type: text/plain; charset=utf-8\r\n";
  out += "Content-Length: " + std::to_string(std::strlen(body)) + "\r\n";
  out += "Connection: close\r\n\r\n";
  out += body;
  return out;
}

std::string ComputeAccept(const std::string& key) {
  std::string source;
  source.reserve(key.size() + kGuidLen);
  source.append(key);
  source.append(kGuid, kGuidLen);

  unsigned char digest[EVP_MAX_MD_SIZE];
  unsigned int digest_len = 0;
  if (EVP_Digest(source.data(), source.size(), digest, &digest_len, EVP_sha1(), nullptr) != 1) {
    return std::string();
  }

  // 20 字节 digest 编码后是 28 个字符，留点余量。
  char encoded[EVP_ENCODE_LENGTH(EVP_MAX_MD_SIZE) + 1] = {0};
  const int written = EVP_EncodeBlock(reinterpret_cast<unsigned char*>(encoded), digest,
                                      static_cast<int>(digest_len));
  if (written <= 0) {
    return std::string();
  }
  return std::string(encoded, static_cast<size_t>(written));
}

}  // namespace

bool BuildHandshakeResponse(const std::string& request, std::string* response) {
  const size_t line_end = request.find("\r\n");
  if (line_end == std::string::npos || request.compare(0, 4, "GET ") != 0) {
    *response = BadRequest(400, "Bad Request", "websocket upgrade requires GET\n");
    return false;
  }

  const std::string upgrade = ToLower(FindHeader(request, "Upgrade"));
  if (upgrade.find("websocket") == std::string::npos) {
    *response = BadRequest(400, "Bad Request", "missing Upgrade: websocket\n");
    return false;
  }

  const std::string key = FindHeader(request, "Sec-WebSocket-Key");
  if (key.empty()) {
    *response = BadRequest(400, "Bad Request", "missing Sec-WebSocket-Key\n");
    return false;
  }

  const std::string version = FindHeader(request, "Sec-WebSocket-Version");
  if (!version.empty() && version != "13") {
    *response = BadRequest(426, "Upgrade Required", "only Sec-WebSocket-Version: 13\n");
    return false;
  }

  const std::string accept = ComputeAccept(key);
  if (accept.empty()) {
    *response = BadRequest(500, "Internal Server Error", "sha1/base64 failed\n");
    return false;
  }

  *response = "HTTP/1.1 101 Switching Protocols\r\n";
  *response += "Upgrade: websocket\r\n";
  *response += "Connection: Upgrade\r\n";
  *response += "Sec-WebSocket-Accept: " + accept + "\r\n\r\n";
  return true;
}

}  // namespace tinyserver
