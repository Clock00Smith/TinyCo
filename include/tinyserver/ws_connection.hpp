#pragma once
#include <cstdint>
#include <string>

#include "tinyserver/tcp_connection.hpp"
#include "tinyserver/ws_codec.hpp"

namespace tinyserver {

class WsDriver;

// WebSocket 连接。
//
// - 先做 HTTP 升级（同一端口上只跑 WS）；
// - 之后按 WS 帧收，binary/text 帧的负载是一段 JSON 信封，交给 WsDriver::OnWsMessage；
// - Send 时自动套一层 WS 帧头（JsonMsgContext 只管生成 JSON 文本）。
class WsConnection : public TcpConnection {
 public:
  WsConnection(WsDriver* driver, int fd);

  // plain 模式（JSON 文本帧）还是 binary 模式（gzip/加密）。
  // 默认 text：客户端 plain 模式认 text 帧，binary 会被当成二进制。
  void SetTextMode(bool on) { text_mode_ = on; }
  bool TextMode() const { return text_mode_; }

  int32_t Recv() override;
  int32_t Send(const char* data, int32_t len) override;

 private:
  enum class State { kHandshake, kOpen };

  int32_t RecvHandshake();
  int32_t RecvFrames();
  int32_t SendFrame(WsOpcode opcode, const char* data, size_t len);
  int32_t Dispatch(std::string& payload);
  void OnHandshakeDone();

  WsDriver* ws_driver_;
  State state_{State::kHandshake};
  std::string in_;        // 已收到、还没被解析掉的字节
  std::string fragment_;  // 分片累积
  bool fragmenting_{false};
  bool text_mode_{true};
};

}  // namespace tinyserver
