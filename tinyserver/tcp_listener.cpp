#include "tinyserver/tcp_listener.hpp"
#include <arpa/inet.h>
#include <sys/socket.h>
#include <netinet/tcp.h>
#include <unistd.h>

namespace tinyserver {
TcpListener::TcpListener() {}
TcpListener::~TcpListener() { ::close(socket_fd_); }
int32_t TcpListener::Bind(const std::string& ip, uint16_t port) {
  struct sockaddr_in addr;
  addr.sin_family = AF_INET;
  addr.sin_addr.s_addr = inet_addr(ip.c_str());
  addr.sin_port = htons(port);
  int ret = inet_pton(AF_INET, ip.c_str(), &addr.sin_addr);
  if (ret <= 0) {
    return -1;
  }
  int listen_fd = socket(AF_INET, SOCK_STREAM | SOCK_CLOEXEC, 0);
  if (listen_fd < 0) {
    return listen_fd;
  }
  int reuse_addr_ = 1;
  setsockopt(listen_fd, SOL_SOCKET, SO_REUSEADDR, &reuse_addr_, sizeof(reuse_addr_));

  int32_t res = bind(listen_fd, (struct sockaddr*)&addr, sizeof(addr));
  if (res < 0) {
    close(listen_fd);
    return res;
  }
  socket_fd_ = listen_fd;
  return 0;
}
int32_t TcpListener::Listen() {
  int32_t res = listen(socket_fd_, 1024);
  if (res < 0) {
    return res;
  }
  return 0;
}
int32_t TcpListener::Accept(int& client_fd) {
  struct sockaddr_in addr;
  socklen_t addr_len = sizeof(addr);
  int32_t conn_fd = accept4(socket_fd_, (struct sockaddr*)&addr, &addr_len, SOCK_CLOEXEC|SOCK_NONBLOCK);
  if (conn_fd < 0) {
    return -1;
  }
  // 忘了这玩意
  int nodelay = 1;
  setsockopt(conn_fd, IPPROTO_TCP, TCP_NODELAY, &nodelay, sizeof(nodelay));

  client_fd = conn_fd;
  return 0;
}

int TcpListener::GetSocketFd() const { return socket_fd_; }
}  // namespace tinyserver