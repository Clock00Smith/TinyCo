#include "tinyserver/ws_codec.hpp"

#include <cstring>

namespace tinyserver {

namespace {

bool IsControl(WsOpcode opcode) {
  return opcode == WsOpcode::kClose || opcode == WsOpcode::kPing || opcode == WsOpcode::kPong;
}

bool IsKnown(WsOpcode opcode) {
  switch (opcode) {
    case WsOpcode::kContinuation:
    case WsOpcode::kText:
    case WsOpcode::kBinary:
    case WsOpcode::kClose:
    case WsOpcode::kPing:
    case WsOpcode::kPong:
      return true;
  }
  return false;
}

}  // namespace

int32_t ParseFrame(std::string* buf, WsFrame* frame) {
  const size_t size = buf->size();
  if (size < 2) {
    return 0;
  }

  const uint8_t first = static_cast<uint8_t>((*buf)[0]);
  const uint8_t second = static_cast<uint8_t>((*buf)[1]);
  const bool fin = (first & 0x80) != 0;
  const WsOpcode opcode = static_cast<WsOpcode>(first & 0x0F);
  const bool masked = (second & 0x80) != 0;

  if (!IsKnown(opcode)) {
    return -1;
  }

  uint64_t payload_len = second & 0x7F;
  size_t pos = 2;
  if (payload_len == 126) {
    if (size < pos + 2) {
      return 0;
    }
    payload_len = (static_cast<uint64_t>(static_cast<uint8_t>((*buf)[pos])) << 8) |
                  static_cast<uint8_t>((*buf)[pos + 1]);
    pos += 2;
  } else if (payload_len == 127) {
    if (size < pos + 8) {
      return 0;
    }
    payload_len = 0;
    for (int i = 0; i < 8; ++i) {
      payload_len = (payload_len << 8) | static_cast<uint8_t>((*buf)[pos + i]);
    }
    pos += 8;
  }

  // 控制帧不能分片，且负载 <= 125。
  if (IsControl(opcode) && (!fin || payload_len > 125)) {
    return -1;
  }
  // 客户端发来的数据帧必须带 mask（RFC 6455 5.1）。
  if (!masked) {
    return -1;
  }
  if (payload_len > kMaxWsPayload) {
    return -2;
  }
  if (size < pos + 4 + payload_len) {
    return 0;
  }

  unsigned char mask[4];
  std::memcpy(mask, buf->data() + pos, 4);
  pos += 4;

  frame->fin = fin;
  frame->opcode = opcode;
  frame->payload.assign(buf->data() + pos, static_cast<size_t>(payload_len));
  for (size_t i = 0; i < frame->payload.size(); ++i) {
    frame->payload[i] = static_cast<char>(frame->payload[i] ^ mask[i & 3]);
  }

  buf->erase(0, pos + static_cast<size_t>(payload_len));
  return 1;
}

void EncodeFrame(WsOpcode opcode, const char* data, size_t len, std::string* out) {
  out->clear();
  out->push_back(static_cast<char>(0x80 | static_cast<uint8_t>(opcode)));
  if (len < 126) {
    out->push_back(static_cast<char>(len));
  } else if (len <= 0xFFFF) {
    out->push_back(static_cast<char>(126));
    out->push_back(static_cast<char>((len >> 8) & 0xFF));
    out->push_back(static_cast<char>(len & 0xFF));
  } else {
    out->push_back(static_cast<char>(127));
    for (int i = 7; i >= 0; --i) {
      out->push_back(static_cast<char>((len >> (8 * i)) & 0xFF));
    }
  }
  if (len > 0) {
    out->append(data, len);
  }
}

}  // namespace tinyserver
