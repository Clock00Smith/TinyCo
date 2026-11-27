#include "tinyserver/ws_connection.hpp"

#include <sys/socket.h>

#include <cerrno>
#include <cstddef>
#include <utility>

#include "tinyserver/ws_driver.hpp"
#include "tinyserver/ws_handshake.hpp"

namespace tinyserver {

namespace {

constexpr size_t kMaxHandshakeBytes = 8 * 1024;
// 一条消息最多 64KB，留一帧的余量；再多说明对端在灌数据。
constexpr size_t kMaxBufferedBytes = 2 * kMaxWsPayload;
constexpr int32_t kMaxMessagesPerRecv = 64;

// close code：1002 协议错误、1009 负载过大
const char kCloseProtocolError[2] = {0x03, static_cast<char>(0xEA)};
const char kCloseTooLarge[2] = {0x03, static_cast<char>(0xF1)};

}  // namespace

WsConnection::WsConnection(WsDriver* driver, int fd)
    : TcpConnection(driver, fd), ws_driver_(driver) {}

int32_t WsConnection::Recv() {
  return state_ == State::kHandshake ? RecvHandshake() : RecvFrames();
}

int32_t WsConnection::RecvHandshake() {
  int32_t received = 0;
  char tmp[4096];
  for (;;) {
    const ssize_t n = ::recv(Fd(), tmp, sizeof(tmp), 0);
    if (n > 0) {
      received += static_cast<int32_t>(n);
      in_.append(tmp, static_cast<size_t>(n));
      if (in_.size() > kMaxHandshakeBytes) {
        return 0;  // 头部过长，直接放弃
      }
      continue;
    }
    if (n == 0) {
      return 0;  // 对端还没升级就断了
    }
    if (errno == EINTR) {
      continue;
    }
    if (errno == EAGAIN || errno == EWOULDBLOCK) {
      break;
    }
    return 0;
  }

  const size_t end = in_.find("\r\n\r\n");
  if (end == std::string::npos) {
    return received > 0 ? 1 : -1;  // 头部还没收全
  }

  const std::string request = in_.substr(0, end + 4);
  in_.erase(0, end + 4);

  std::string response;
  if (!BuildHandshakeResponse(request, &response)) {
    TcpConnection::Send(response.data(), static_cast<int32_t>(response.size()));
    return 0;  // 回 400/426 之后让 Update 关连接
  }
  TcpConnection::Send(response.data(), static_cast<int32_t>(response.size()));
  state_ = State::kOpen;
  OnHandshakeDone();

  // 客户端可能把第一帧跟在握手包后面一起发过来。
  return in_.empty() ? 1 : RecvFrames();
}

void WsConnection::OnHandshakeDone() {
  if (ws_driver_ != nullptr) {
    ws_driver_->OnHandshakeDone(static_cast<ConnId>(Fd()));
  }
}

int32_t WsConnection::SendFrame(WsOpcode opcode, const char* data, size_t len) {
  std::string frame;
  EncodeFrame(opcode, data, len, &frame);
  return TcpConnection::Send(frame.data(), static_cast<int32_t>(frame.size()));
}

int32_t WsConnection::Send(const char* data, int32_t len) {
  if (state_ != State::kOpen) {
    return -1;  // 握手没完成，业务包不能发
  }
  return SendFrame(text_mode_ ? WsOpcode::kText : WsOpcode::kBinary, data,
                   static_cast<size_t>(len));
}

int32_t WsConnection::Dispatch(std::string& payload) {
  if (payload.empty()) {
    return -1;
  }
  return ws_driver_->OnWsMessage(this, payload);
}

int32_t WsConnection::RecvFrames() {
  int32_t received = 0;
  char tmp[8192];
  for (;;) {
    const ssize_t n = ::recv(Fd(), tmp, sizeof(tmp), 0);
    if (n > 0) {
      received += static_cast<int32_t>(n);
      in_.append(tmp, static_cast<size_t>(n));
      if (in_.size() > kMaxBufferedBytes) {
        SendFrame(WsOpcode::kClose, kCloseTooLarge, 2);
        return 0;
      }
      continue;
    }
    if (n == 0) {
      return received > 0 ? received : 0;  // EOF
    }
    if (errno == EINTR) {
      continue;
    }
    if (errno == EAGAIN || errno == EWOULDBLOCK) {
      break;
    }
    return 0;
  }

  int32_t messages = 0;
  for (;;) {
    WsFrame frame;
    const int32_t parsed = ParseFrame(&in_, &frame);
    if (parsed == 0) {
      break;  // 还不够一帧
    }
    if (parsed < 0) {
      SendFrame(WsOpcode::kClose, parsed == -2 ? kCloseTooLarge : kCloseProtocolError, 2);
      return 0;
    }

    switch (frame.opcode) {
      case WsOpcode::kPing:
        SendFrame(WsOpcode::kPong, frame.payload.data(), frame.payload.size());
        continue;
      case WsOpcode::kPong:
        continue;
      case WsOpcode::kClose:
        SendFrame(WsOpcode::kClose, frame.payload.data(), frame.payload.size());
        return 0;
      default:
        break;
    }

    if (frame.opcode != WsOpcode::kContinuation) {
      if (fragmenting_) {  // 分片没结束就来了新的数据帧
        SendFrame(WsOpcode::kClose, kCloseProtocolError, 2);
        return 0;
      }
      if (!frame.fin) {
        fragmenting_ = true;
        fragment_ = std::move(frame.payload);
        continue;
      }
      if (Dispatch(frame.payload) < 0) {
        return 0;
      }
      ++messages;
    } else {
      if (!fragmenting_) {
        SendFrame(WsOpcode::kClose, kCloseProtocolError, 2);
        return 0;
      }
      fragment_ += frame.payload;
      if (fragment_.size() > kMaxWsPayload) {
        SendFrame(WsOpcode::kClose, kCloseTooLarge, 2);
        return 0;
      }
      if (frame.fin) {
        fragmenting_ = false;
        const int32_t ret = Dispatch(fragment_);
        fragment_.clear();
        if (ret < 0) {
          return 0;
        }
        ++messages;
      }
    }

    if (messages >= kMaxMessagesPerRecv) {
      break;
    }
  }

  if (received > 0) {
    return received;
  }
  return messages > 0 ? 1 : -1;
}

}  // namespace tinyserver
