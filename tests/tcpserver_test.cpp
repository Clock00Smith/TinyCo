#include <cstdint>

#include "tinyserver/mydriver.hpp"
#include "tinyserver/tcp_connection.hpp"
#include "tinyserver/tcp_listener.hpp"
#include "tinyco/poller.hpp"

#include <arpa/inet.h>
#include <fcntl.h>
#include <poll.h>
#include <sys/mman.h>
#include <sys/resource.h>
#include <sys/socket.h>
#include <sys/wait.h>
#include <unistd.h>

#include <algorithm>
#include <array>
#include <cerrno>
#include <cstddef>
#include <exception>
#include <iostream>
#include <memory>
#include <stdexcept>
#include <string>
#include <system_error>
#include <type_traits>
#include <vector>

extern "C" int __real_listen(int, int);

namespace {

using tinyserver::MyDriver;
using tinyserver::Packet;
using tinyserver::TcpConnection;
using tinyserver::TcpDriver;
using tinyserver::TcpListener;

void Require(bool condition, const char* message) {
  if (!condition) {
    throw std::runtime_error(message);
  }
}

template <class Function>
void RequireRejected(Function function, const char* message) {
  bool rejected = false;
  try {
    rejected = function() < 0;
  } catch (const std::logic_error&) {
    rejected = true;
  } catch (const std::system_error&) {
    rejected = true;
  }
  Require(rejected, message);
}

class Socket {
 public:
  explicit Socket(int fd) : fd_(fd) { Require(fd >= 0, "create test socket"); }
  ~Socket() {
    if (fd_ >= 0) {
      ::close(fd_);
    }
  }
  Socket(const Socket&) = delete;
  Socket& operator=(const Socket&) = delete;
  int Get() const { return fd_; }
  int Release() {
    const int fd = fd_;
    fd_ = -1;
    return fd;
  }

 private:
  int fd_;
};

struct ListenerTracker {
  bool enabled = false;
  std::size_t count = 0;
  std::array<int, 16> descriptors{};
};

ListenerTracker listener_tracker;

struct TrackListeners {
  TrackListeners() {
    Require(!listener_tracker.enabled, "listener tracking must not overlap");
    listener_tracker = ListenerTracker{};
    listener_tracker.enabled = true;
  }
  ~TrackListeners() { listener_tracker.enabled = false; }
};

class InspectableDriver : public MyDriver {
 public:
  InspectableDriver(const std::string& ip, std::uint16_t port, tinyco::Scheduler& scheduler)
      : MyDriver(ip, port, scheduler) {}
  const std::string& Ip() const { return ip_; }
  std::uint16_t Port() const { return port_; }
  std::size_t ConnectionCount() const { return connections_.size(); }
};

class RecordingDriver : public MyDriver {
 public:
  explicit RecordingDriver(bool& destroyed, tinyco::Scheduler& scheduler)
      : MyDriver("127.0.0.1", 0, scheduler), destroyed_(destroyed) {}
  ~RecordingDriver() override { destroyed_ = true; }
  int32_t ParseHead(char* head, int32_t head_len) override {
    parsed.assign(head, head + head_len);
    observed_head_len = head_len;
    return body_len_override;  // 默认 17，用例可以改成超长值测拒绝路径
  }
  int32_t OnMsg(TcpConnection* connection, char* data, int32_t len) override {
    message_connections.push_back(connection);
    messages.emplace_back(data, data + len);
    return 23;
  }
  int ListenerFd() const { return listener_->GetSocketFd(); }
  std::size_t ConnectionCount() const { return connections_.size(); }
  TcpConnection* ConnectionFor(int fd) const { return connections_.at(fd).get(); }
  int FirstConnectionFd() const {
    Require(connections_.size() == 1, "one accepted connection required");
    return static_cast<int>(connections_.begin()->first);
  }
  int64_t AddTask(std::unique_ptr<tinyco::Coroutine> coroutine) {
    // id 在 Add 里分配，只能在移交之后拿到。
    return scheduler_.Add(std::move(coroutine));
  }
  tinyco::Scheduler& Tasks() { return scheduler_; }
  tinyco::Coroutine::State TaskState(int64_t id) const { return scheduler_.Status(id); }
  int32_t CancelTask(int64_t id) { return scheduler_.Cancel(id); }
  std::vector<char> parsed;
  std::vector<std::vector<char>> messages;
  std::vector<TcpConnection*> message_connections;
  int32_t observed_head_len = 0;
  int32_t body_len_override = 17;

 private:
  bool& destroyed_;
};

void ConfigurationPresult() {
  const std::uint16_t ports[] = {0, 8080, 65535};
  for (const auto port : ports) {
    tinyco::Scheduler scheduler_task;
    InspectableDriver driver("127.0.0.1", port, scheduler_task);
    Require(driver.Ip() == "127.0.0.1" && driver.Port() == port, "driver constructor preserves address and full port range");
    Require(driver.ConnectionCount() == 0, "new driver has no accepted connections");
  }
}

void DriverInterfacesAndDestruction() {
  Require(std::is_abstract<TcpDriver>::value, "base driver requires protocol callbacks");
  Require(!std::is_abstract<MyDriver>::value, "MyDriver implements required protocol callbacks");
  Require(std::has_virtual_destructor<TcpDriver>::value, "driver base needs a virtual destructor");
  bool destroyed = false;
  {
    tinyco::Scheduler scheduler_task;
    std::unique_ptr<TcpDriver> driver(new RecordingDriver(destroyed, scheduler_task));
  }
  Require(destroyed, "base-owned driver must execute derived destructor");
}

void VirtualCallbackArguments() {
  bool destroyed = false;
  tinyco::Scheduler scheduler_task;
  RecordingDriver driver(destroyed, scheduler_task);
  TcpDriver& base = driver;
  std::array<char, 5> bytes = {{'A', '\0', 'B', '\0', 'C'}};
  TcpConnection connection(&driver, -1);
  Require(base.ParseHead(bytes.data(), 3) == 17, "ParseHead dispatch preserves return value");
  Require(driver.parsed == std::vector<char>(bytes.begin(), bytes.begin() + 3) &&
              driver.observed_head_len == 3,
          "ParseHead dispatch preserves the available header length");
  Require(base.OnMsg(&connection, bytes.data(), bytes.size()) == 23,
          "OnMessage dispatch preserves return value");
  Require(driver.messages.size() == 1 && driver.messages[0] == std::vector<char>(bytes.begin(), bytes.end()) &&
              driver.message_connections[0] == &connection,
          "callback receives source connection and binary bytes including embedded zeroes");
}

void ConnectionOwnershipNotCopyable() {
  Require(!std::is_copy_constructible<TcpConnection>::value &&
              !std::is_copy_assignable<TcpConnection>::value,
          "connection owning a socket must not duplicate fd ownership by copying");
}

void ListenerOwnershipNotCopyable() {
  Require(!std::is_copy_constructible<TcpListener>::value &&
              !std::is_copy_assignable<TcpListener>::value,
          "listener owning a socket must not duplicate fd ownership by copying");
}

void BindRejectsInvalidAddress() {
  tinyco::Scheduler scheduler_driver;
  MyDriver driver("not-an-ip-address", 0, scheduler_driver);
  RequireRejected([&] { return driver.Bind(); }, "Bind must reject an invalid IPv4 address");
}

void BindRejectsOccupiedPort() {
  Socket occupied(::socket(AF_INET, SOCK_STREAM | SOCK_CLOEXEC, 0));
  sockaddr_in address{};
  address.sin_family = AF_INET;
  address.sin_addr.s_addr = htonl(INADDR_LOOPBACK);
  Require(::bind(occupied.Get(), reinterpret_cast<sockaddr*>(&address), sizeof(address)) == 0,
          "reserve an ephemeral loopback port");
  Require(::listen(occupied.Get(), 1) == 0, "start competing listener");
  socklen_t length = sizeof(address);
  Require(::getsockname(occupied.Get(), reinterpret_cast<sockaddr*>(&address), &length) == 0,
          "query occupied port");
  tinyco::Scheduler scheduler_driver;
  MyDriver driver("127.0.0.1", ntohs(address.sin_port), scheduler_driver);
  RequireRejected([&] { return driver.Bind(); }, "Bind must report an already occupied port");
}

void BindAndListenReleaseSocket() {
  TrackListeners tracking;
  {
    tinyco::Scheduler scheduler_driver;
    MyDriver driver("127.0.0.1", 0, scheduler_driver);
    Require(driver.Bind() >= 0, "Bind should succeed on an ephemeral loopback port");
    Require(listener_tracker.count == 0, "Bind alone must not start listening");
    Require(driver.Listen() >= 0, "Listen should start the bound socket");
    Require(listener_tracker.count == 1, "successful Listen must start exactly one listening socket");
    const int fd = listener_tracker.descriptors[0];
    sockaddr_in address{};
    socklen_t length = sizeof(address);
    Require(::getsockname(fd, reinterpret_cast<sockaddr*>(&address), &length) == 0 &&
                address.sin_family == AF_INET && address.sin_addr.s_addr == htonl(INADDR_LOOPBACK) &&
                ntohs(address.sin_port) != 0,
            "listener must bind to requested loopback address and receive an actual ephemeral port");
    Socket client(::socket(AF_INET, SOCK_STREAM | SOCK_CLOEXEC, 0));
    Require(::connect(client.Get(), reinterpret_cast<sockaddr*>(&address), sizeof(address)) == 0,
            "created listener accepts a TCP handshake");
  }
  errno = 0;
  Require(::fcntl(listener_tracker.descriptors[0], F_GETFD) == -1 && errno == EBADF,
          "driver destruction releases the listener socket");
}

std::array<int, 2> CreateSocketPair() {
  std::array<int, 2> sockets{};
  Require(::socketpair(AF_UNIX, SOCK_STREAM | SOCK_NONBLOCK | SOCK_CLOEXEC, 0, sockets.data()) == 0,
          "create nonblocking test socket pair");
  return sockets;
}

sockaddr_in ListenerAddress(int fd) {
  sockaddr_in address{};
  socklen_t size = sizeof(address);
  Require(::getsockname(fd, reinterpret_cast<sockaddr*>(&address), &size) == 0 &&
              address.sin_family == AF_INET && ntohs(address.sin_port) != 0,
          "query bound loopback listener address");
  return address;
}

void WaitReadable(int fd) {
  pollfd event{};
  event.fd = fd;
  event.events = POLLIN;
  int count;
  do {
    count = ::poll(&event, 1, 1000);
  } while (count < 0 && errno == EINTR);
  Require(count == 1 && (event.revents & POLLIN), "test socket becomes readable before driver polling");
}

void StartDriver(RecordingDriver& driver) {
  Require(driver.Bind() == 0 && driver.Listen() == 0, "bind and listen on an ephemeral port");
}

void ConnectClient(int fd, const sockaddr_in& address) {
  Require(::connect(fd, reinterpret_cast<const sockaddr*>(&address), sizeof(address)) == 0,
          "connect local TCP client");
}

void PollBeforeCreateRejected() {
  tinyco::Poller poller;
  std::array<epoll_event, 1024> events{};
  Require(poller.Poll(events.data()) < 0, "Poll before Create must report an error");
}

void PollEmptyReturnsZero() {
  tinyco::Poller poller;
  Require(poller.Create() == 0, "create empty poller");
  std::array<epoll_event, 1024> events{};
  Require(poller.Poll(events.data()) == 0, "nonblocking Poll returns zero when nothing is ready");
}

void PollReadableFdAndDelete() {
  const auto pair = CreateSocketPair();
  Socket receiver(pair[0]);
  Socket sender(pair[1]);
  tinyco::Poller poller;
  Require(poller.Create() == 0, "create readable poller");
  poller.Add(receiver.Get(), EPOLLIN);
  const char byte = 'x';
  Require(::send(sender.Get(), &byte, 1, MSG_NOSIGNAL) == 1, "make registered socket readable");
  std::array<epoll_event, 1024> events{};
  for (int round = 0; round < 2; ++round) {
    Require(poller.Poll(events.data()) == 1, "Poll returns the real count, and LT reports unread data again");
    Require(events[0].data.fd == receiver.Get() && (events[0].events & EPOLLIN),
            "Poll preserves the fd and readable flag registered by Add");
  }
  poller.Del(receiver.Get());
  Require(poller.Poll(events.data()) == 0, "Del prevents further reports for still-readable socket");
}

void ConnectionRecvReportsBytes() {
  bool destroyed = false;
  tinyco::Scheduler scheduler_task;
  RecordingDriver driver(destroyed, scheduler_task);
  const auto pair = CreateSocketPair();
  Socket receiver(pair[0]);
  Socket sender(pair[1]);
  TcpConnection connection(&driver, receiver.Release());
  // 分帧之后必须凑齐一整帧：32 字节头 + RecordingDriver 要求的 17 字节 body。
  const std::array<char, 32> head = {{'H'}};
  const std::array<char, 17> body = {{'A', '\0', 'B', static_cast<char>(0xff), 'C'}};
  Require(::send(sender.Get(), head.data(), head.size(), MSG_NOSIGNAL) ==
              static_cast<ssize_t>(head.size()), "send frame header");
  Require(::send(sender.Get(), body.data(), body.size(), MSG_NOSIGNAL) ==
              static_cast<ssize_t>(body.size()), "send frame body");
  const int count = connection.Recv();
  Require(count > 0, "successful Recv returns the consumed byte count, not zero/EOF");
  Require(driver.parsed == std::vector<char>(head.begin(), head.end()),
          "Recv hands exactly one header to ParseHead");
  // 回调拿到的是整帧：头 + body 连续存放，业务自己按需拆。
  std::vector<char> expected_frame(head.begin(), head.end());
  expected_frame.insert(expected_frame.end(), body.begin(), body.end());
  Require(driver.messages.size() == 1 && driver.messages[0] == expected_frame &&
              driver.message_connections[0] == &connection,
          "Recv forwards the whole frame (head + body) with the correct source connection");
}

void ConnectionRecvWouldBlock() {
  bool destroyed = false;
  tinyco::Scheduler scheduler_task;
  RecordingDriver driver(destroyed, scheduler_task);
  const auto pair = CreateSocketPair();
  Socket receiver(pair[0]);
  Socket sender(pair[1]);
  TcpConnection connection(&driver, receiver.Release());
  errno = 0;
  const int count = connection.Recv();
  const int error = errno;
  Require(count < 0 && (error == EAGAIN || error == EWOULDBLOCK),
          "empty nonblocking socket reports would-block, not EOF");
  Require(driver.messages.empty(), "would-block must not invoke the business callback");
}

void ConnectionRecvEofHasNoMessage() {
  bool destroyed = false;
  tinyco::Scheduler scheduler_task;
  RecordingDriver driver(destroyed, scheduler_task);
  const auto pair = CreateSocketPair();
  Socket receiver(pair[0]);
  Socket sender(pair[1]);
  TcpConnection connection(&driver, receiver.Release());
  Require(::shutdown(sender.Get(), SHUT_WR) == 0, "half-close test sender");
  Require(connection.Recv() == 0, "Recv reports EOF with zero");
  Require(driver.messages.empty(), "EOF must not be dispatched as an empty business message");
}

void ConnectionRecvPartialHeadIsBuffered() {
  bool destroyed = false;
  tinyco::Scheduler scheduler_task;
  RecordingDriver driver(destroyed, scheduler_task);
  const auto pair = CreateSocketPair();
  Socket receiver(pair[0]);
  Socket sender(pair[1]);
  TcpConnection connection(&driver, receiver.Release());

  const std::array<char, 32> head = {{'H'}};
  // 先只发半个头：不能解析、也不能派发，但必须把字节留住。
  Require(::send(sender.Get(), head.data(), 16, MSG_NOSIGNAL) == 16, "send half of the frame header");
  connection.Recv();
  Require(driver.messages.empty(), "a partial header must not reach business");
  Require(driver.parsed.empty(), "ParseHead must not run before the header is complete");

  // 补齐剩下的半个头 + 整个 body：这一轮应该正好派发一帧。
  Require(::send(sender.Get(), head.data() + 16, 16, MSG_NOSIGNAL) == 16, "send rest of the frame header");
  const std::array<char, 17> body = {{'A', '\0', 'B', 'C'}};
  Require(::send(sender.Get(), body.data(), body.size(), MSG_NOSIGNAL) ==
              static_cast<ssize_t>(body.size()), "send frame body");
  const int count = connection.Recv();
  Require(count > 0, "completing a buffered frame reports progress");
  std::vector<char> frame(head.begin(), head.end());
  frame.insert(frame.end(), body.begin(), body.end());
  Require(driver.messages.size() == 1 && driver.messages[0] == frame,
          "the buffered half header is joined with the rest and dispatched once");
}

void ConnectionRecvSplitBody() {
  bool destroyed = false;
  tinyco::Scheduler scheduler_task;
  RecordingDriver driver(destroyed, scheduler_task);
  const auto pair = CreateSocketPair();
  Socket receiver(pair[0]);
  Socket sender(pair[1]);
  TcpConnection connection(&driver, receiver.Release());

  const std::array<char, 32> head = {{'H'}};
  const std::array<char, 17> body = {{'A', '\0', 'B', 'C'}};
  Require(::send(sender.Get(), head.data(), head.size(), MSG_NOSIGNAL) ==
              static_cast<ssize_t>(head.size()), "send frame header");
  Require(::send(sender.Get(), body.data(), 8, MSG_NOSIGNAL) == 8, "send half of the body");
  connection.Recv();
  Require(driver.messages.empty(), "a half body must not be dispatched");

  Require(::send(sender.Get(), body.data() + 8, body.size() - 8, MSG_NOSIGNAL) ==
              static_cast<ssize_t>(body.size() - 8), "send rest of the body");
  connection.Recv();
  std::vector<char> frame(head.begin(), head.end());
  frame.insert(frame.end(), body.begin(), body.end());
  Require(driver.messages.size() == 1 && driver.messages[0] == frame,
          "the body is only dispatched once it is complete");
}

void DriverUpdateDispatchesTwoFrames() {
  bool destroyed = false;
  tinyco::Scheduler scheduler_task;
  RecordingDriver driver(destroyed, scheduler_task);
  StartDriver(driver);
  Socket client(::socket(AF_INET, SOCK_STREAM | SOCK_CLOEXEC, 0));
  ConnectClient(client.Get(), ListenerAddress(driver.ListenerFd()));
  WaitReadable(driver.ListenerFd());
  Require(driver.Update() >= 0 && driver.ConnectionCount() == 1, "accept client before sending frames");
  const int accepted = driver.FirstConnectionFd();

  const std::array<char, 32> head = {{'H'}};
  const std::array<char, 17> body = {{'A', '\0', 'B', 'C'}};
  std::vector<char> two_frames;
  for (int frame = 0; frame < 2; ++frame) {
    two_frames.insert(two_frames.end(), head.begin(), head.end());
    two_frames.insert(two_frames.end(), body.begin(), body.end());
  }
  Require(::send(client.Get(), two_frames.data(), two_frames.size(), MSG_NOSIGNAL) ==
              static_cast<ssize_t>(two_frames.size()), "send two frames back to back");
  WaitReadable(accepted);
  Require(driver.Update() >= 0, "process one readable event carrying two frames");
  Require(driver.messages.size() == 2, "a single readable event must dispatch both complete frames");
  std::vector<char> one_frame(head.begin(), head.end());
  one_frame.insert(one_frame.end(), body.begin(), body.end());
  Require(driver.messages[0] == one_frame && driver.messages[1] == one_frame,
          "each frame is dispatched with its own bytes");
}

void ConnectionRecvRejectsOversizedBody() {
  bool destroyed = false;
  tinyco::Scheduler scheduler_task;
  RecordingDriver driver(destroyed, scheduler_task);
  // 头的 data_len 指向一个超过连接缓冲长度的 body：必须拒绝，而不是照着它读。
  driver.body_len_override = 70000;
  const auto pair = CreateSocketPair();
  Socket receiver(pair[0]);
  Socket sender(pair[1]);
  TcpConnection connection(&driver, receiver.Release());

  const std::array<char, 32> head = {{'H'}};
  Require(::send(sender.Get(), head.data(), head.size(), MSG_NOSIGNAL) ==
              static_cast<ssize_t>(head.size()), "send oversized body header");
  const int count = connection.Recv();
  Require(count < 0, "an oversized body length must be rejected instead of read into the buffer");
  Require(driver.messages.empty(), "an oversized frame must not reach business");
}

void ConnectionSendWritesImmediately() {
  bool destroyed = false;
  tinyco::Scheduler scheduler_task;
  RecordingDriver driver(destroyed, scheduler_task);
  const auto pair = CreateSocketPair();
  Socket receiver(pair[0]);
  Socket sender(pair[1]);
  TcpConnection connection(&driver, receiver.Release());

  std::array<char, 5> payload = {{'h', 'e', 'l', 'l', 'o'}};
  Require(connection.Send(payload.data(), static_cast<int32_t>(payload.size())) == 0,
          "a payload that fits the socket buffer is reported as fully sent");
  std::array<char, 5> got{};
  Require(::recv(sender.Get(), got.data(), got.size(), 0) == static_cast<ssize_t>(got.size()) &&
              got == payload,
          "the peer receives the payload immediately");
}

void ConnectionTrySendAllWithoutBacklog() {
  bool destroyed = false;
  tinyco::Scheduler scheduler_task;
  RecordingDriver driver(destroyed, scheduler_task);
  const auto pair = CreateSocketPair();
  Socket receiver(pair[0]);
  Socket sender(pair[1]);
  TcpConnection connection(&driver, receiver.Release());

  Require(connection.TrySendAll() == 0,
          "flushing with nothing buffered reports zero remaining bytes, not an error");
}

// 把 socket 里当前可读的字节全部读走；遇到 EAGAIN 就停下。
int32_t DrainAvailable(int fd, std::string* out) {
  std::array<char, 8192> chunk{};
  for (;;) {
    const ssize_t n = ::recv(fd, chunk.data(), chunk.size(), 0);
    if (n > 0) {
      out->append(chunk.data(), static_cast<std::size_t>(n));
      continue;
    }
    if (n < 0 && (errno == EAGAIN || errno == EWOULDBLOCK)) {
      return 0;
    }
    return -1;
  }
}

void ConnectionSendBuffersAndDeliversUnderBackpressure() {
  bool destroyed = false;
  tinyco::Scheduler scheduler_task;
  RecordingDriver driver(destroyed, scheduler_task);
  const auto pair = CreateSocketPair();
  Socket receiver(pair[0]);
  Socket sender(pair[1]);
  TcpConnection connection(&driver, receiver.Release());

  // 把发送缓冲压小，保证 32KB 一定写不完、必然走写缓冲路径。
  const int small_buffer = 4096;
  Require(::setsockopt(sender.Get(), SOL_SOCKET, SO_SNDBUF, &small_buffer, sizeof(small_buffer)) == 0,
          "shrink the send buffer to force a partial write");
  std::string payload(32 * 1024, '\0');
  for (std::size_t i = 0; i < payload.size(); ++i) {
    payload[i] = static_cast<char>('a' + (i % 26));
  }

  int32_t remain = connection.Send(&payload[0], static_cast<int32_t>(payload.size()));
  Require(remain >= 0, "a partial write must not be reported as an error");

  std::string received;
  received.reserve(payload.size());
  int guard = 0;
  while (received.size() < payload.size() && guard++ < 200000) {
    Require(DrainAvailable(sender.Get(), &received) == 0, "draining must not fail");
    if (remain > 0) {
      remain = connection.TrySendAll();
      Require(remain >= 0, "flushing must not fail while the peer drains the socket");
    }
  }
  Require(received.size() == payload.size() && received == payload,
          "every buffered byte arrives in order once the peer drains the socket");
}

void ConnectionDestructionClosesFd() {
  bool destroyed = false;
  tinyco::Scheduler scheduler_task;
  RecordingDriver driver(destroyed, scheduler_task);
  const auto pair = CreateSocketPair();
  Socket receiver(pair[0]);
  Socket sender(pair[1]);
  const int fd = receiver.Get();
  {
    TcpConnection connection(&driver, receiver.Release());
  }
  errno = 0;
  Require(::fcntl(fd, F_GETFD) == -1 && errno == EBADF, "connection destruction closes its accepted fd");
}

void ConnectionCloseDoesNotCloseReusedFd() {
  bool destroyed = false;
  tinyco::Scheduler scheduler_task;
  RecordingDriver driver(destroyed, scheduler_task);
  const auto pair = CreateSocketPair();
  Socket receiver(pair[0]);
  Socket sender(pair[1]);
  const int fd = receiver.Get();
  TcpConnection connection(&driver, receiver.Release());
  Require(connection.Close() == 0, "first Close succeeds");
  errno = 0;
  Require(::fcntl(fd, F_GETFD) == -1 && errno == EBADF, "first Close releases the socket");
  const int replacement = ::open("/dev/null", O_RDONLY | O_CLOEXEC);
  Require(replacement >= 0, "open replacement descriptor");
  if (replacement != fd) {
    const int result = ::dup2(replacement, fd);
    ::close(replacement);
    Require(result == fd, "reuse the closed descriptor number");
  }
  Socket reused(fd);
  Require(connection.Close() == 0, "repeated Close is idempotent");
  Require(::fcntl(reused.Get(), F_GETFD) >= 0, "repeated Close must not close a reused unrelated descriptor");
}

void DriverAcceptRegistersConnection() {
  bool destroyed = false;
  tinyco::Scheduler scheduler_task;
  RecordingDriver driver(destroyed, scheduler_task);
  StartDriver(driver);
  Socket client(::socket(AF_INET, SOCK_STREAM | SOCK_CLOEXEC, 0));
  ConnectClient(client.Get(), ListenerAddress(driver.ListenerFd()));
  WaitReadable(driver.ListenerFd());
  Require(driver.Update() >= 0 && driver.ConnectionCount() == 1, "Update accepts and manages one connection");
  const int accepted = driver.FirstConnectionFd();
  Require(::fcntl(accepted, F_GETFD) >= 0 && driver.ConnectionFor(accepted) != nullptr,
          "accepted fd is transferred into the connection registry");
  Require(driver.messages.empty(), "accept alone does not invoke OnMessage");
}

void DriverSocketsAreNonblocking() {
  bool destroyed = false;
  tinyco::Scheduler scheduler_task;
  RecordingDriver driver(destroyed, scheduler_task);
  StartDriver(driver);
  Socket client(::socket(AF_INET, SOCK_STREAM | SOCK_CLOEXEC, 0));
  ConnectClient(client.Get(), ListenerAddress(driver.ListenerFd()));
  WaitReadable(driver.ListenerFd());
  Require(driver.Update() >= 0 && driver.ConnectionCount() == 1, "accept client before checking socket flags");
  const int fds[] = {driver.ListenerFd(), driver.FirstConnectionFd()};
  for (const int fd : fds) {
    const int status = ::fcntl(fd, F_GETFL);
    const int flags = ::fcntl(fd, F_GETFD);
    Require(status >= 0 && (status & O_NONBLOCK), "listener and accepted sockets must be nonblocking");
    Require(flags >= 0 && (flags & FD_CLOEXEC), "listener and accepted sockets must be close-on-exec");
  }
}

void DriverDataKeepsConnectionOpen() {
  bool destroyed = false;
  tinyco::Scheduler scheduler_task;
  RecordingDriver driver(destroyed, scheduler_task);
  StartDriver(driver);
  Socket client(::socket(AF_INET, SOCK_STREAM | SOCK_CLOEXEC, 0));
  ConnectClient(client.Get(), ListenerAddress(driver.ListenerFd()));
  WaitReadable(driver.ListenerFd());
  Require(driver.Update() >= 0 && driver.ConnectionCount() == 1, "accept client before receiving data");
  const int accepted = driver.FirstConnectionFd();
  TcpConnection* connection = driver.ConnectionFor(accepted);
  // 分帧之后必须发完整帧：32 字节头 + RecordingDriver 要求的 17 字节 body。
  const std::array<char, 32> head = {{'H'}};
  const std::array<char, 17> body = {{'A', '\0', 'B', 'C'}};
  std::vector<char> frame(head.begin(), head.end());
  frame.insert(frame.end(), body.begin(), body.end());
  for (int round = 0; round < 2; ++round) {
    Require(::send(client.Get(), head.data(), head.size(), MSG_NOSIGNAL) ==
                static_cast<ssize_t>(head.size()), "send frame header");
    Require(::send(client.Get(), body.data(), body.size(), MSG_NOSIGNAL) ==
                static_cast<ssize_t>(body.size()), "send frame body");
    WaitReadable(accepted);
    Require(driver.Update() >= 0, "process readable connection event");
    Require(driver.ConnectionCount() == 1 && ::fcntl(accepted, F_GETFD) >= 0,
            "a complete frame must not be mistaken for EOF or close the connection");
    Require(driver.messages.size() == static_cast<std::size_t>(round + 1) &&
                driver.messages.back() == frame &&
                driver.message_connections.back() == connection,
            "each frame reaches business exactly once with its connection");
  }
}

void DriverEofRemovesConnection() {
  bool destroyed = false;
  tinyco::Scheduler scheduler_task;
  RecordingDriver driver(destroyed, scheduler_task);
  StartDriver(driver);
  Socket client(::socket(AF_INET, SOCK_STREAM | SOCK_CLOEXEC, 0));
  ConnectClient(client.Get(), ListenerAddress(driver.ListenerFd()));
  WaitReadable(driver.ListenerFd());
  Require(driver.Update() >= 0 && driver.ConnectionCount() == 1, "accept client before EOF");
  const int accepted = driver.FirstConnectionFd();
  Require(::shutdown(client.Get(), SHUT_WR) == 0, "client half-close");
  WaitReadable(accepted);
  Require(driver.Update() >= 0 && driver.ConnectionCount() == 0, "EOF removes the connection registration");
  errno = 0;
  Require(::fcntl(accepted, F_GETFD) == -1 && errno == EBADF, "EOF closes the accepted fd");
  Require(driver.messages.empty(), "driver must not dispatch EOF as business data");
  Require(driver.Update() >= 0 && driver.ConnectionCount() == 0,
          "subsequent Update ignores events from the removed connection");
}

void DriverUpdateDoesNotDriveScheduler() {
  bool destroyed = false;
  tinyco::Scheduler scheduler_task;
  RecordingDriver driver(destroyed, scheduler_task);
  StartDriver(driver);
  int progress = 0;
  const int64_t task = driver.AddTask(tinyco::Coroutine::Create([&] {
    ++progress;
    tinyco::Coroutine::Yield();
    ++progress;
  }));
  // Update 只做 I/O：它自己不会推进任何协程，调度必须由调用方驱动。
  const int first = driver.Update();
  const bool untouched = progress == 0 && driver.TaskState(task) == tinyco::Coroutine::State::Ready;
  const int32_t ran_once = driver.Tasks().RunOnce();
  const bool yielded_once = progress == 1 && driver.TaskState(task) == tinyco::Coroutine::State::Suspended;
  const int second = driver.Update();
  const int32_t ran_twice = driver.Tasks().RunOnce();
  const bool completed = progress == 2 && driver.TaskState(task) == tinyco::Coroutine::State::Finished;
  if (!completed) {
    driver.CancelTask(task);
  }
  Require(first >= 0 && second >= 0 && ran_once > 0 && ran_twice > 0 && untouched && yielded_once && completed,
          "Update must not drive the scheduler; one RunOnce advances exactly one ready batch");
}

void PacketDefaultValues() {
  Packet packet;
  Require(packet.head.svrtype == 0 && packet.head.svrid == 0 && packet.head.msgid == 0 &&
              packet.head.data_len == 0 && packet.head.uid == 0 && packet.head.seq == 0 &&
              packet.head.version == 0 && packet.head.result == 0,
          "all eight packet header fields default to zero");
  Require(packet.payload == nullptr && packet.payload_len == 0,
          "new packet has no payload view (fields must be initialized)");
}

void PacketBinaryPayload() {
  const std::array<char, 6> bytes = {{'A', '\0', 'B', static_cast<char>(0xff), '\0', 'C'}};
  Packet packet;
  packet.payload = bytes.data();
  packet.payload_len = static_cast<std::int32_t>(bytes.size());
  packet.head.data_len = packet.payload_len;
  Require(packet.head.data_len == 6 && packet.payload_len == 6,
          "data_len counts payload bytes, including embedded zeroes");
  Require(std::equal(bytes.begin(), bytes.end(), packet.payload),
          "payload view preserves arbitrary binary bytes without copying");
}

void PacketCopiesView() {
  std::array<char, 3> bytes = {{'A', '\0', 'B'}};
  Packet original;
  original.head.msgid = 17;
  original.head.data_len = 3;
  original.head.result = 23;
  original.payload = bytes.data();
  original.payload_len = 3;

  // Packet 现在是一个视图：拷贝的是头和指针，不是 payload 字节。
  Packet copied = original;
  copied.head.msgid = 19;
  Require(original.head.msgid == 17, "copying a packet keeps the header independent");
  Require(copied.payload == bytes.data() && copied.payload_len == 3,
          "copying a packet shares the same payload view");

  Packet assigned;
  assigned = original;
  Require(assigned.head.result == 23 && assigned.payload == bytes.data() && assigned.payload_len == 3,
          "assignment copies header fields and the payload view");
}

using PacketHeaderBytes = std::array<unsigned char, 32>;

PacketHeaderBytes MakePacketHeader(std::uint32_t body_length) {
  PacketHeaderBytes header{};
  header[12] = static_cast<unsigned char>(body_length >> 24);
  header[13] = static_cast<unsigned char>(body_length >> 16);
  header[14] = static_cast<unsigned char>(body_length >> 8);
  header[15] = static_cast<unsigned char>(body_length);
  return header;
}

class HeaderBoundary {
 public:
  HeaderBoundary() {
    const long page_size = ::sysconf(_SC_PAGESIZE);
    Require(page_size >= 32, "query page size for truncated header checks");
    page_size_ = static_cast<std::size_t>(page_size);
    mapping_ = ::mmap(nullptr, page_size_ * 2, PROT_READ | PROT_WRITE,
                      MAP_PRIVATE | MAP_ANONYMOUS, -1, 0);
    Require(mapping_ != MAP_FAILED, "allocate bounded packet header buffer");
    boundary_ = static_cast<char*>(mapping_) + page_size_;
    if (::mprotect(boundary_, page_size_, PROT_NONE) != 0) {
      ::munmap(mapping_, page_size_ * 2);
      throw std::runtime_error("protect unread packet header bytes");
    }
  }
  ~HeaderBoundary() { ::munmap(mapping_, page_size_ * 2); }
  HeaderBoundary(const HeaderBoundary&) = delete;
  HeaderBoundary& operator=(const HeaderBoundary&) = delete;
  char* PlacePrefix(const PacketHeaderBytes& header, std::size_t available) {
    Require(available <= header.size(), "packet prefix length within header");
    char* start = boundary_ - available;
    std::copy(header.begin(), header.begin() + available, start);
    return start;
  }

 private:
  void* mapping_ = nullptr;
  std::size_t page_size_ = 0;
  char* boundary_ = nullptr;
};

void ParsePacketEmptyBody() {
  tinyco::Scheduler scheduler_driver;
  MyDriver driver("127.0.0.1", 0, scheduler_driver);
  auto header = MakePacketHeader(0);
  Require(driver.ParseHead(reinterpret_cast<char*>(header.data()), header.size()) == 0,
          "eight-field header with empty body asks for zero body bytes");
}

void ParsePacketNetworkLength() {
  tinyco::Scheduler scheduler_driver;
  MyDriver driver("127.0.0.1", 0, scheduler_driver);
  PacketHeaderBytes fixture = {{
      0, 0, 0, 0, 0, 0, 0, 0,
      0, 0, 0, 0, 0, 0, 1, 2,
      0, 0, 0, 0, 0, 0, 0, 0,
      0, 0, 0, 0, 0, 0, 0, 0}};
  Require(driver.ParseHead(reinterpret_cast<char*>(fixture.data()), fixture.size()) == 258,
          "network-order data_len 0x00000102 at offset 12 yields 258 body bytes");
  const std::uint32_t lengths[] = {1, 255, 256, 1024};
  for (const auto length : lengths) {
    auto header = MakePacketHeader(length);
    Require(driver.ParseHead(reinterpret_cast<char*>(header.data()), header.size()) ==
                static_cast<std::int32_t>(length),
            "ParseHead converts multi-byte body lengths from network order");
  }
}

void ParsePacketTruncatedHeader() {
  tinyco::Scheduler scheduler_driver;
  MyDriver driver("127.0.0.1", 0, scheduler_driver);
  HeaderBoundary boundary;
  auto header = MakePacketHeader(3);
  for (std::size_t available = 0; available < header.size(); ++available) {
    char* prefix = boundary.PlacePrefix(header, available);
    Require(driver.ParseHead(prefix, static_cast<std::int32_t>(available)) < 0,
            "an incomplete header must be rejected without reading beyond available bytes");
  }
  char* complete = boundary.PlacePrefix(header, header.size());
  Require(driver.ParseHead(complete, header.size()) == 3,
          "the result field is part of the required 32-byte header");
}

void ParsePacketBodyNotRequiredForHeader() {
  tinyco::Scheduler scheduler_driver;
  MyDriver driver("127.0.0.1", 0, scheduler_driver);
  auto header = MakePacketHeader(3);
  for (std::int32_t available_body = 0; available_body <= 3; ++available_body) {
    Require(driver.ParseHead(reinterpret_cast<char*>(header.data()), header.size()) == 3,
            "complete header yields the body length even when its body is not fully received");
  }
}

void ParsePacketUnalignedInput() {
  tinyco::Scheduler scheduler_driver;
  MyDriver driver("127.0.0.1", 0, scheduler_driver);
  auto header = MakePacketHeader(3);
  alignas(8) std::array<char, 33> bytes{};
  std::copy(header.begin(), header.end(), bytes.begin() + 1);
  Require(reinterpret_cast<std::uintptr_t>(bytes.data() + 1) % alignof(std::int32_t) != 0,
          "test header is deliberately not integer-aligned");
  Require(driver.ParseHead(bytes.data() + 1, header.size()) == 3,
          "header parsing accepts non-aligned byte buffers");
}

void ParsePacketDoesNotModifyInput() {
  tinyco::Scheduler scheduler_driver;
  MyDriver driver("127.0.0.1", 0, scheduler_driver);
  auto header = MakePacketHeader(3);
  const auto original = header;
  for (int round = 0; round < 2; ++round) {
    Require(driver.ParseHead(reinterpret_cast<char*>(header.data()), header.size()) == 3,
            "repeated parsing produces the same body length");
    Require(header == original, "parsing must not convert network fields in place");
  }
}

void ParsePacketRejectsNegativeLength() {
  tinyco::Scheduler scheduler_driver;
  MyDriver driver("127.0.0.1", 0, scheduler_driver);
  const std::uint32_t invalid[] = {0xffffffffu, 0x80000000u};
  for (const auto length : invalid) {
    auto header = MakePacketHeader(length);
    RequireRejected([&] {
      return driver.ParseHead(reinterpret_cast<char*>(header.data()), header.size());
    }, "negative signed data_len must be rejected instead of accepted or treated as a partial header");
  }
}

void ParsePacketRejectsFrameLengthOverflow() {
  tinyco::Scheduler scheduler_driver;
  MyDriver driver("127.0.0.1", 0, scheduler_driver);
  const std::uint32_t invalid[] = {0x7fffffffu, 0x7fffffe0u};
  for (const auto length : invalid) {
    auto header = MakePacketHeader(length);
    RequireRejected([&] {
      return driver.ParseHead(reinterpret_cast<char*>(header.data()), header.size());
    }, "32 + data_len must not overflow the signed frame-length return type");
  }
}

void ParsePacketRejectsInvalidArguments() {
  tinyco::Scheduler scheduler_driver;
  MyDriver driver("127.0.0.1", 0, scheduler_driver);
  auto header = MakePacketHeader(0);
  RequireRejected([&] { return driver.ParseHead(static_cast<char*>(nullptr), 32); },
                  "null buffer with non-empty header length must be rejected");
  RequireRejected([&] {
    return driver.ParseHead(reinterpret_cast<char*>(header.data()), -1);
  }, "negative available header length must be rejected");
}

void RunIsolated(void (*test)()) {
  std::cout.flush();
  std::cerr.flush();
  const pid_t child = ::fork();
  Require(child >= 0, "fork TCP test child");
  if (child == 0) {
    const struct rlimit no_core = {0, 0};
    if (::setrlimit(RLIMIT_CORE, &no_core) != 0) {
      ::_exit(2);
    }
    ::alarm(3);
    try {
      test();
    } catch (const std::exception& error) {
      std::cerr << "[ CHILD FAIL ] " << error.what() << std::endl;
      ::_exit(1);
    } catch (...) {
      std::cerr << "[ CHILD FAIL ] unknown exception" << std::endl;
      ::_exit(1);
    }
    ::_exit(0);
  }
  int status = 0;
  pid_t waited;
  do {
    waited = ::waitpid(child, &status, 0);
  } while (waited == -1 && errno == EINTR);
  Require(waited == child, "wait for TCP test child");
  if (WIFSIGNALED(status)) {
    throw std::runtime_error("TCP test terminated by signal " + std::to_string(WTERMSIG(status)));
  }
  Require(WIFEXITED(status) && WEXITSTATUS(status) == 0, "TCP test failed in child");
}

}  // namespace

extern "C" int __wrap_listen(int fd, int backlog) {
  const int result = __real_listen(fd, backlog);
  if (listener_tracker.enabled && result == 0) {
    if (listener_tracker.count < listener_tracker.descriptors.size()) {
      listener_tracker.descriptors[listener_tracker.count] = fd;
    }
    ++listener_tracker.count;
  }
  return result;
}

int main() {
  struct Test {
    const char* name;
    void (*run)();
  };
  const Test tests[] = {
      {"configuration presult", ConfigurationPresult},
      {"driver interfaces and destruction", DriverInterfacesAndDestruction},
      {"virtual callback arguments", VirtualCallbackArguments},
      {"connection ownership not copyable", ConnectionOwnershipNotCopyable},
      {"listener ownership not copyable", ListenerOwnershipNotCopyable},
      {"Bind rejects invalid address", BindRejectsInvalidAddress},
      {"Bind rejects occupied port", BindRejectsOccupiedPort},
      {"Bind and Listen release socket", BindAndListenReleaseSocket},
      {"Poll before Create rejected", PollBeforeCreateRejected},
      {"empty Poll returns zero", PollEmptyReturnsZero},
      {"Poll readable fd and delete", PollReadableFdAndDelete},
      {"connection Recv reports bytes", ConnectionRecvReportsBytes},
      {"connection Recv would block", ConnectionRecvWouldBlock},
      {"connection EOF has no message", ConnectionRecvEofHasNoMessage},
      {"connection partial head is buffered", ConnectionRecvPartialHeadIsBuffered},
      {"connection split body waits", ConnectionRecvSplitBody},
      {"connection rejects oversized body", ConnectionRecvRejectsOversizedBody},
      {"connection send writes immediately", ConnectionSendWritesImmediately},
      {"connection flush without backlog", ConnectionTrySendAllWithoutBacklog},
      {"connection send buffers and delivers", ConnectionSendBuffersAndDeliversUnderBackpressure},
      {"connection destruction closes fd", ConnectionDestructionClosesFd},
      {"connection Close preserves reused fd", ConnectionCloseDoesNotCloseReusedFd},
      {"driver accept registers connection", DriverAcceptRegistersConnection},
      {"driver sockets are nonblocking", DriverSocketsAreNonblocking},
      {"driver data keeps connection open", DriverDataKeepsConnectionOpen},
      {"driver dispatches two frames", DriverUpdateDispatchesTwoFrames},
      {"driver EOF removes connection", DriverEofRemovesConnection},
      {"driver Update does not drive scheduler", DriverUpdateDoesNotDriveScheduler},
      {"packet default values", PacketDefaultValues},
      {"packet binary payload", PacketBinaryPayload},
      {"packet copy is a view", PacketCopiesView},
      {"packet empty body", ParsePacketEmptyBody},
      {"packet network length", ParsePacketNetworkLength},
      {"packet truncated header", ParsePacketTruncatedHeader},
      {"packet body not required for header", ParsePacketBodyNotRequiredForHeader},
      {"packet unaligned input", ParsePacketUnalignedInput},
      {"packet input unchanged", ParsePacketDoesNotModifyInput},
      {"packet rejects negative length", ParsePacketRejectsNegativeLength},
      {"packet rejects frame length overflow", ParsePacketRejectsFrameLengthOverflow},
      {"packet rejects invalid arguments", ParsePacketRejectsInvalidArguments},
  };
  std::size_t passed = 0;
  for (const Test& test : tests) {
    std::cout << "[ RUN ] " << test.name << std::endl;
    try {
      RunIsolated(test.run);
    } catch (const std::exception& error) {
      std::cerr << "[ FAIL ] " << test.name << ": " << error.what() << '\n';
      continue;
    }
    ++passed;
    std::cout << "[ OK ] " << test.name << '\n';
  }
  const std::size_t total = sizeof(tests) / sizeof(tests[0]);
  std::cout << passed << '/' << total << " cases passed.\n";
  return passed == total ? 0 : 1;
}
