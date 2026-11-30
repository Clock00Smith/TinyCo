#pragma once
#include <cstddef>
#include <cstdint>
#include <string>

namespace tinyserver {

enum class WsOpcode : uint8_t {
  kContinuation = 0x0,
  kText = 0x1,
  kBinary = 0x2,
  kClose = 0x8,
  kPing = 0x9,
  kPong = 0xA,
};

struct WsFrame {
  bool fin{true};
  WsOpcode opcode{WsOpcode::kBinary};
  std::string payload;
};

// 一条 WS 消息的上限。比 TcpConnection 的 64KB 写缓冲略小，留出帧头空间。
constexpr size_t kMaxWsPayload = 64 * 1024;

// 从 buf 里切一帧：
//   1  切出一帧，已从 buf 消费
//   0  还不够一帧，buf 不动
//  -1  协议错误（未 mask、控制帧超长/分片、分片序列错乱）
//  -2  负载超限
int32_t ParseFrame(std::string* buf, WsFrame* frame);

// 服务端发出的帧不带 mask。out 会被整体覆盖。
void EncodeFrame(WsOpcode opcode, const char* data, size_t len, std::string* out);

}  // namespace tinyserver
