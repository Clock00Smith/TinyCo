#pragma once
#include "tinyco/poller.hpp"
namespace tinyserver {
class TcpPoller : public tinyco::Poller {
 public:
  TcpPoller();
  ~TcpPoller();

  int Add(int fd, int events);
  int Del(int fd);
  int Mod(int fd, int events);
  int Poll(int timeout);

 private:
  int epoll_fd_;
};
}  // namespace tinyserver