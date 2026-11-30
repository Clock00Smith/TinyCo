#include "tinyco/poller.hpp"
#include <fcntl.h>

namespace tinyco {
Poller::Poller() : epfd_(-1), maxevents_(1024), timeout_(0) {}
Poller::~Poller() {}
void Poller::Add(int fd, int events) {
    int flags = fcntl(fd, F_GETFL, 0);
    fcntl(fd, F_SETFL, flags | O_NONBLOCK);
    epoll_event event{};
    event.events = events;
    event.data.fd = fd;
    epoll_ctl(epfd_, EPOLL_CTL_ADD, fd, &event);
}
void Poller::Del(int fd) {
    epoll_ctl(epfd_, EPOLL_CTL_DEL, fd, nullptr);
}
void Poller::Mod(int fd, int events) {
     epoll_event event{};
    event.events = events;
    event.data.fd = fd;
    epoll_ctl(epfd_, EPOLL_CTL_MOD, fd, &event);
}
int32_t Poller::Create() {
    epfd_ = epoll_create1(EPOLL_CLOEXEC);
    if (epfd_ < 0) {
        return -1;
    }
    return 0;
}
int Poller::Poll(epoll_event *events) {
  if (epfd_ < 0) {
    return -1;
  }
  return epoll_wait(epfd_, events, maxevents_, timeout_);
}
}  // namespace tinyco