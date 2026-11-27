#include "tinyserver/tcp_connection.hpp"
#include <sys/socket.h>
#include <unistd.h>
#include <iostream>
#include <cstring>
namespace tinyserver {
static constexpr int32_t MAX_BUFFER_SIZE = 65536;
TcpConnection::TcpConnection(TcpDriver* driver, int fd) : driver_(driver), fd_(fd) {
  buff_ = new char[65536];
  wbuff_ = new char[65536];
}
TcpConnection::~TcpConnection() {
  delete[] buff_;
  delete[] wbuff_;
  ::close(fd_);
}
int32_t TcpConnection::Connect(const std::string& ip, uint16_t port) { return 0; }
int32_t TcpConnection::Recv() {
  char* buff = buff_;
  int32_t recv_len = 0;
  int32_t res = 0;
  int32_t frames = 0;
  for (;;) {
    if (frames >= MAX_FRAMES_PER_RECV) {
      break;
    }
    if (body_len_ < 0) {
      res = ::recv(fd_, buff + cur_buff_len_, driver_->HeadLen() - cur_buff_len_, 0);
      // 完整的头
      if (res > 0) {
        recv_len += res;
        cur_buff_len_ += res;
        if (cur_buff_len_ == driver_->HeadLen()) {
          body_len_ = driver_->ParseHead(buff, cur_buff_len_);
          if (body_len_ > MAX_BUFFER_SIZE - driver_->HeadLen()) {
            err_no_ = 1;
            return -1;
          }
          if (body_len_ == 0) {
            driver_->OnMsg(this, buff, cur_buff_len_);
            cur_buff_len_ = 0;
            body_len_ = -1;
            ++frames;
          }
        }
      } else if (res == 0) {
        if (cur_buff_len_ != 0) {
          err_no_ = -1;
          return -1;
        }
        return 0;
      } else {
        if (errno == EINTR) {
          continue;
        }
        if (errno == EAGAIN || errno == EWOULDBLOCK) {
          return recv_len > 0 ? recv_len : -1;
        }
        err_no_ = -1;
        return -1;
      }
    }
    if (body_len_ > 0) {
      res = ::recv(fd_, buff + cur_buff_len_, body_len_ + driver_->HeadLen() - cur_buff_len_, 0);
      // 完整的body
      if (res > 0) {
        recv_len += res;
        cur_buff_len_ += res;
        if (cur_buff_len_ == body_len_ + driver_->HeadLen()) {
          driver_->OnMsg(this, buff, driver_->HeadLen() + body_len_);
          cur_buff_len_ = 0;
          body_len_ = -1;
          ++frames;
        }
      } else if (res == 0) {
        // 读到一个不完整的就eof了
        if (recv_len != 0) {
          err_no_ = -1;
          return -1;
        }
        return 0;
      } else {
        if (errno == EINTR) {
          continue;
        }
        if (errno == EAGAIN || errno == EWOULDBLOCK) {
          return recv_len > 0 ? recv_len : -1;
        }
        err_no_ = -1;
        return -1;
      }
    }
  }
  // 只因到量而退出循环：已经收过至少一帧，recv_len 一定 > 0，
  // 返回正值让 Update 知道这不是 EOF。
  return recv_len;
}

// 返回还没发的数量
int32_t TcpConnection::Send(const char* data, int32_t len) {
  if (wbuff_len_ != 0) {
    if (wbuff_len_ + len > MAX_BUFFER_SIZE) {
      return -1;
    }
    ::memcpy(wbuff_ + wbuff_len_, data, len);
    wbuff_len_ += len;
    return wbuff_len_;
  }
  int32_t send = ::send(fd_, data, len, MSG_NOSIGNAL | MSG_DONTWAIT);
  if (send > 0) {
    if (len == send) {
      return 0;
    } else {
      if (wbuff_len_ + len - send > MAX_BUFFER_SIZE) {
        return -1;
      }
      ::memcpy(wbuff_ + wbuff_len_, data + send, len - send);
      wbuff_len_ += (len - send);
      // 感觉好丑，先凑合吧
      driver_->Poller()->Mod(fd_, EPOLLOUT | EPOLLIN);
      return wbuff_len_;
    }
  } else {
    if (errno == EAGAIN) {
      if (wbuff_len_ + len > MAX_BUFFER_SIZE) {
        return -1;
      }
      ::memcpy(wbuff_ + wbuff_len_, data, len);
      wbuff_len_ += len;
      driver_->Poller()->Mod(fd_, EPOLLOUT | EPOLLIN);
      return wbuff_len_;
    }
    return send;
  }
}

int32_t TcpConnection::TrySendAll() {
  if (wbuff_len_ == 0) {
    return 0;
  }
  int32_t send = ::send(fd_, wbuff_, wbuff_len_, MSG_NOSIGNAL | MSG_DONTWAIT);
  if (send > 0) {
    if (send == wbuff_len_) {
      return 0;
    } else {
      wbuff_len_ -= send;
      ::memcpy(wbuff_, wbuff_ + send, wbuff_len_);
      return wbuff_len_;
    }
  } else {
    if (errno == EAGAIN) {
      return wbuff_len_;
    }
    return -1;
  }
}

int32_t TcpConnection::Close() {
  ::close(fd_);
  fd_ = -1;
  return 0;
}
}  // namespace tinyserver