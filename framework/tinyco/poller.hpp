#pragma once
#include <sys/epoll.h>
namespace tinyco {
class Poller {
 public:
  Poller();
  virtual ~Poller();
  int Create();
  void Add(int fd, int events);
  void Mod(int fd, int events);
  void Del(int fd);
  int Poll(epoll_event *events);

 private:
  int epfd_;
  int maxevents_;
  int timeout_;
};
}  // namespace tinyco