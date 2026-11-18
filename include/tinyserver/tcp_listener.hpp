#pragma once

#include <netinet/in.h>
#include <sys/socket.h>

#include <string>
namespace tinyserver {
class TcpListener {
 public:
  TcpListener();
  TcpListener(const TcpListener&) = delete;
  TcpListener& operator=(const TcpListener&) = delete;
  ~TcpListener();

  int32_t Bind(const std::string& ip, uint16_t port);
  int32_t Listen();
  int32_t Accept(int &client_fd);
  int GetSocketFd() const;

 private:
  int socket_fd_{-1};

};
}