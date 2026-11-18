#include "tinyserver/tcp_connection.hpp"
#include <sys/socket.h>
#include <unistd.h>
#include <iostream>
namespace tinyserver {
TcpConnection::TcpConnection(TcpDriver* driver, int fd) : driver_(driver), fd_(fd) {}
TcpConnection::~TcpConnection() {
    ::close(fd_);
}
int32_t TcpConnection::Connect(const std::string& ip, uint16_t port) { return 0; }
int32_t TcpConnection::Recv() {
  char* buff = driver_->GetBuff();
  int recv_len = ::recv(fd_, buff, 1024, 0);
  if (recv_len < 0) {
    return recv_len;
  } else if (recv_len == 0) {
    return 0;
  }
  driver_->OnMsg(this, buff, recv_len);
  return recv_len;
}
int32_t TcpConnection::Send() { return 0; }
int32_t TcpConnection::Close() {
  ::close(fd_);
  fd_ = -1;
  return 0;
}
}  // namespace tinyserver