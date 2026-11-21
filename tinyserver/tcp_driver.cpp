#include "tinyserver/tcp_driver.hpp"
#include <arpa/inet.h>
#include <sys/epoll.h>
#include <sys/socket.h>
#include <iostream>
#include <memory>
#include "tinyserver/tcp_connection.hpp"
#include "tinyserver/tcp_listener.hpp"

namespace tinyserver {
TcpDriver::TcpDriver(const std::string &ip, uint16_t port, tinyco::Scheduler &sch)
    : ip_(ip), port_(port), scheduler_(sch) {
  poller_ = std::make_unique<tinyco::Poller>();
  listener_ = std::make_unique<TcpListener>();
  buff_ = new char[1024];
}
TcpDriver::~TcpDriver() { delete[] buff_; }
char *TcpDriver::GetBuff() { return buff_; }
// int32_t TcpDriver::Send(const char *data, int len) { return 0; }
// int32_t TcpDriver::Recv(char *data, int len) { return 0; }
int32_t TcpDriver::Bind() {
  int32_t ret = poller_->Create();
  if (ret < 0) {
    return ret;
  }
  ret = listener_->Bind(ip_, port_);
  if (ret < 0) {
    return ret;
  }
  return 0;
}
int32_t TcpDriver::Listen() {
  int32_t ret = listener_->Listen();
  if (ret < 0) {
    return ret;
  }
  poller_->Add(listener_->GetSocketFd(), EPOLLIN);
  return 0;
}
int32_t TcpDriver::Update() {
  epoll_event events[1024];
  int32_t n = poller_->Poll(events);
  if (n < 0) {
    std::cerr << "bad poll" << std::endl;
    return -1;
  }
  for (int32_t i = 0; i < n; i++) {
    uint64_t conn_id = events[i].data.fd;
    if (conn_id == listener_->GetSocketFd()) {
      int client_fd = 0;
      int32_t ret = listener_->Accept(client_fd);
      if (ret < 0) {
        std::cerr << "bad accept" << std::endl;
        continue;
      }
      auto conn = std::make_shared<TcpConnection>(this, client_fd);
      connections_[client_fd] = conn;
      poller_->Add(client_fd, EPOLLIN);
      continue;
    } else {
      auto it = connections_.find(conn_id);
      if (it == connections_.end()) {
        std::cerr << "bad conn_id" << std::endl;
        continue;
      }
      auto conn = it->second;
      // 可写就先试着把wbuff的写出去
      if(events[i].events & EPOLLOUT) {
        int32_t remain = conn->TrySendAll();
        if (remain == 0) {
          poller_->Mod(conn_id, EPOLLIN);
        }
      }
      // 然后看可读的
      if (events[i].events & EPOLLIN) {
        int32_t len = conn->Recv();
        if (len < 0) {
          if (conn->ErrNo()) {
            poller_->Del(conn_id);
            conn->Close();
            connections_.erase(conn_id);
            std::cerr << "bad recv" << std::endl;
          } else {
          }
          continue;
        } else if (len == 0) {
          poller_->Del(conn_id);
          conn->Close();
          connections_.erase(conn_id);
          continue;
        }
      }
      // 好像还得看err?
    }
  }
  return n;
}
}  // namespace tinyserver