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
  InspectableDriver(const std::string& ip, std::uint16_t port) : MyDriver(ip, port) {}
  const std::string& Ip() const { return ip_; }
  std::uint16_t Port() const { return port_; }
  std::size_t ConnectionCount() const { return connections_.size(); }
};

class RecordingDriver : public MyDriver {
 public:
  explicit RecordingDriver(bool& destroyed) : MyDriver("127.0.0.1", 0), destroyed_(destroyed) {}
  ~RecordingDriver() override { destroyed_ = true; }
  int32_t ParseHead(const char* head, int32_t head_len, int32_t data_len) override {
    parsed.assign(head, head + head_len);
    observed_data_len = data_len;
    return 17;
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
  void AddTask(tinyco::Coroutine& coroutine) { scheduler_->Add(coroutine); }
  std::vector<char> parsed;
  std::vector<std::vector<char>> messages;
  std::vector<TcpConnection*> message_connections;
  int32_t observed_data_len = 0;

 private:
  bool& destroyed_;
};

void ConfigurationPreserved() {
  const std::uint16_t ports[] = {0, 8080, 65535};
  for (const auto port : ports) {
    InspectableDriver driver("127.0.0.1", port);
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
    std::unique_ptr<TcpDriver> driver(new RecordingDriver(destroyed));
  }
  Require(destroyed, "base-owned driver must execute derived destructor");
}

void VirtualCallbackArguments() {
  bool destroyed = false;
  RecordingDriver driver(destroyed);
  TcpDriver& base = driver;
  std::array<char, 5> bytes = {{'A', '\0', 'B', '\0', 'C'}};
  TcpConnection connection(&driver, -1);
  Require(base.ParseHead(bytes.data(), 3, 19) == 17, "ParseHead dispatch preserves return value");
  Require(driver.parsed == std::vector<char>(bytes.begin(), bytes.begin() + 3) &&
              driver.observed_data_len == 19,
          "ParseHead dispatch preserves explicit header and data lengths");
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
  MyDriver driver("not-an-ip-address", 0);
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
  MyDriver driver("127.0.0.1", ntohs(address.sin_port));
  RequireRejected([&] { return driver.Bind(); }, "Bind must report an already occupied port");
}

void BindAndListenReleaseSocket() {
  TrackListeners tracking;
  {
    MyDriver driver("127.0.0.1", 0);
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
  RecordingDriver driver(destroyed);
  const auto pair = CreateSocketPair();
  Socket receiver(pair[0]);
  Socket sender(pair[1]);
  TcpConnection connection(&driver, receiver.Release());
  const std::array<char, 5> payload = {{'A', '\0', 'B', static_cast<char>(0xff), 'C'}};
  Require(::send(sender.Get(), payload.data(), payload.size(), MSG_NOSIGNAL) ==
              static_cast<ssize_t>(payload.size()), "send binary test payload");
  const int count = connection.Recv();
  Require(count == static_cast<int>(payload.size()), "successful Recv returns byte count, not zero/EOF");
  Require(driver.messages.size() == 1 &&
              driver.messages[0] == std::vector<char>(payload.begin(), payload.end()) &&
              driver.message_connections[0] == &connection,
          "Recv forwards binary payload once with the correct source connection");
}

void ConnectionRecvWouldBlock() {
  bool destroyed = false;
  RecordingDriver driver(destroyed);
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
  RecordingDriver driver(destroyed);
  const auto pair = CreateSocketPair();
  Socket receiver(pair[0]);
  Socket sender(pair[1]);
  TcpConnection connection(&driver, receiver.Release());
  Require(::shutdown(sender.Get(), SHUT_WR) == 0, "half-close test sender");
  Require(connection.Recv() == 0, "Recv reports EOF with zero");
  Require(driver.messages.empty(), "EOF must not be dispatched as an empty business message");
}

void ConnectionDestructionClosesFd() {
  bool destroyed = false;
  RecordingDriver driver(destroyed);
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
  RecordingDriver driver(destroyed);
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
  RecordingDriver driver(destroyed);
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
  RecordingDriver driver(destroyed);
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
  RecordingDriver driver(destroyed);
  StartDriver(driver);
  Socket client(::socket(AF_INET, SOCK_STREAM | SOCK_CLOEXEC, 0));
  ConnectClient(client.Get(), ListenerAddress(driver.ListenerFd()));
  WaitReadable(driver.ListenerFd());
  Require(driver.Update() >= 0 && driver.ConnectionCount() == 1, "accept client before receiving data");
  const int accepted = driver.FirstConnectionFd();
  TcpConnection* connection = driver.ConnectionFor(accepted);
  const std::array<char, 4> bytes = {{'A', '\0', 'B', 'C'}};
  for (int round = 0; round < 2; ++round) {
    Require(::send(client.Get(), bytes.data(), bytes.size(), MSG_NOSIGNAL) ==
                static_cast<ssize_t>(bytes.size()), "send client payload");
    WaitReadable(accepted);
    Require(driver.Update() >= 0, "process readable connection event");
    Require(driver.ConnectionCount() == 1 && ::fcntl(accepted, F_GETFD) >= 0,
            "a positive read must not be mistaken for EOF or close the connection");
    Require(driver.messages.size() == static_cast<std::size_t>(round + 1) &&
                driver.messages.back() == std::vector<char>(bytes.begin(), bytes.end()) &&
                driver.message_connections.back() == connection,
            "each read reaches business exactly once with its connection");
  }
}

void DriverEofRemovesConnection() {
  bool destroyed = false;
  RecordingDriver driver(destroyed);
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

void DriverUpdateRunsOneReadyBatch() {
  bool destroyed = false;
  RecordingDriver driver(destroyed);
  StartDriver(driver);
  int progress = 0;
  tinyco::Coroutine coroutine([&] {
    ++progress;
    tinyco::Coroutine::Yield();
    ++progress;
  });
  driver.AddTask(coroutine);
  const int first = driver.Update();
  const bool yielded_once = progress == 1 && coroutine.GetState() == tinyco::Coroutine::State::Suspended;
  const int second = driver.Update();
  const bool completed = progress == 2 && coroutine.HasFinished();
  if (!coroutine.HasFinished()) {
    coroutine.Cancel();
  }
  Require(first >= 0 && second >= 0 && yielded_once && completed,
          "each Update runs one ready batch, even when epoll has no events");
}

void PacketDefaultValues() {
  Packet packet;
  Require(packet.head.svrtype == 0 && packet.head.svrid == 0 && packet.head.msgid == 0 &&
              packet.head.data_len == 0 && packet.head.uid == 0 && packet.head.seq == 0 &&
              packet.head.version == 0 && packet.head.reserved == 0,
          "all eight packet header fields default to zero");
  Require(packet.body.payload.empty(), "new packet has an empty payload");
}

void PacketBinaryPayload() {
  Packet packet;
  const std::array<char, 6> bytes = {{'A', '\0', 'B', static_cast<char>(0xff), '\0', 'C'}};
  packet.body.payload.assign(bytes.data(), bytes.size());
  packet.head.data_len = static_cast<std::int32_t>(packet.body.payload.size());
  Require(packet.head.data_len == 6 && packet.body.payload.size() == bytes.size(),
          "data_len counts payload bytes, including embedded zeroes");
  Require(std::equal(bytes.begin(), bytes.end(), packet.body.payload.begin()),
          "packet string preserves arbitrary binary payload bytes");
}

void PacketCopiesOwnPayload() {
  Packet original;
  original.head.msgid = 17;
  original.head.data_len = 3;
  original.head.reserved = 23;
  original.body.payload.assign("A\0B", 3);
  Packet copied = original;
  copied.body.payload[0] = 'X';
  copied.head.msgid = 19;
  Require(original.head.msgid == 17 && original.body.payload == std::string("A\0B", 3),
          "copying a packet creates an independent header and payload");
  Packet assigned;
  assigned = original;
  assigned.body.payload.clear();
  Require(original.body.payload.size() == 3 && assigned.head.reserved == 23,
          "packet assignment copies all fields without aliasing payload storage");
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
  const char* PlacePrefix(const PacketHeaderBytes& header, std::size_t available) {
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
  MyDriver driver("127.0.0.1", 0);
  const auto header = MakePacketHeader(0);
  Require(driver.ParseHead(reinterpret_cast<const char*>(header.data()), header.size(), 0) == 32,
          "eight-field header with empty body is a complete 32-byte frame");
}

void ParsePacketNetworkLength() {
  MyDriver driver("127.0.0.1", 0);
  const PacketHeaderBytes fixture = {{
      0, 0, 0, 0, 0, 0, 0, 0,
      0, 0, 0, 0, 0, 0, 1, 2,
      0, 0, 0, 0, 0, 0, 0, 0,
      0, 0, 0, 0, 0, 0, 0, 0}};
  Require(driver.ParseHead(reinterpret_cast<const char*>(fixture.data()), fixture.size(), 0) == 290,
          "network-order data_len 0x00000102 at offset 12 produces frame length 32 + 258");
  const std::uint32_t lengths[] = {1, 255, 256, 1024};
  for (const auto length : lengths) {
    const auto header = MakePacketHeader(length);
    Require(driver.ParseHead(reinterpret_cast<const char*>(header.data()), header.size(), 0) ==
                static_cast<std::int32_t>(32 + length),
            "ParseHead converts multi-byte body lengths from network order");
  }
}

void ParsePacketTruncatedHeader() {
  MyDriver driver("127.0.0.1", 0);
  HeaderBoundary boundary;
  const auto header = MakePacketHeader(3);
  for (std::size_t available = 0; available < header.size(); ++available) {
    const char* prefix = boundary.PlacePrefix(header, available);
    Require(driver.ParseHead(prefix, static_cast<std::int32_t>(available), 0) == 0,
            "every incomplete header must wait without reading beyond available bytes");
  }
  const char* complete = boundary.PlacePrefix(header, header.size());
  Require(driver.ParseHead(complete, header.size(), 0) == 35,
          "the reserved field is part of the required 32-byte header");
}

void ParsePacketBodyNotRequiredForHeader() {
  MyDriver driver("127.0.0.1", 0);
  const auto header = MakePacketHeader(3);
  for (std::int32_t available_body = 0; available_body <= 3; ++available_body) {
    Require(driver.ParseHead(reinterpret_cast<const char*>(header.data()), header.size(), available_body) == 35,
            "complete header returns expected frame length even when its body is not fully received");
  }
}

void ParsePacketUnalignedInput() {
  MyDriver driver("127.0.0.1", 0);
  const auto header = MakePacketHeader(3);
  alignas(8) std::array<char, 33> bytes{};
  std::copy(header.begin(), header.end(), bytes.begin() + 1);
  Require(reinterpret_cast<std::uintptr_t>(bytes.data() + 1) % alignof(std::int32_t) != 0,
          "test header is deliberately not integer-aligned");
  Require(driver.ParseHead(bytes.data() + 1, header.size(), 0) == 35,
          "header parsing accepts non-aligned byte buffers");
}

void ParsePacketDoesNotModifyInput() {
  MyDriver driver("127.0.0.1", 0);
  auto header = MakePacketHeader(3);
  const auto original = header;
  for (int round = 0; round < 2; ++round) {
    Require(driver.ParseHead(reinterpret_cast<const char*>(header.data()), header.size(), 0) == 35,
            "repeated parsing produces the same frame length");
    Require(header == original, "parsing must not convert network fields in place");
  }
}

void ParsePacketRejectsNegativeLength() {
  MyDriver driver("127.0.0.1", 0);
  const std::uint32_t invalid[] = {0xffffffffu, 0x80000000u};
  for (const auto length : invalid) {
    const auto header = MakePacketHeader(length);
    RequireRejected([&] {
      return driver.ParseHead(reinterpret_cast<const char*>(header.data()), header.size(), 0);
    }, "negative signed data_len must be rejected instead of accepted or treated as a partial header");
  }
}

void ParsePacketRejectsFrameLengthOverflow() {
  MyDriver driver("127.0.0.1", 0);
  const std::uint32_t invalid[] = {0x7fffffffu, 0x7fffffe0u};
  for (const auto length : invalid) {
    const auto header = MakePacketHeader(length);
    RequireRejected([&] {
      return driver.ParseHead(reinterpret_cast<const char*>(header.data()), header.size(), 0);
    }, "32 + data_len must not overflow the signed frame-length return type");
  }
}

void ParsePacketRejectsInvalidArguments() {
  MyDriver driver("127.0.0.1", 0);
  const auto header = MakePacketHeader(0);
  RequireRejected([&] { return driver.ParseHead(nullptr, 32, 0); },
                  "null buffer with non-empty header length must be rejected");
  RequireRejected([&] {
    return driver.ParseHead(reinterpret_cast<const char*>(header.data()), -1, 0);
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
      {"configuration preserved", ConfigurationPreserved},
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
      {"connection destruction closes fd", ConnectionDestructionClosesFd},
      {"connection Close preserves reused fd", ConnectionCloseDoesNotCloseReusedFd},
      {"driver accept registers connection", DriverAcceptRegistersConnection},
      {"driver sockets are nonblocking", DriverSocketsAreNonblocking},
      {"driver data keeps connection open", DriverDataKeepsConnectionOpen},
      {"driver EOF removes connection", DriverEofRemovesConnection},
      {"driver Update runs one ready batch", DriverUpdateRunsOneReadyBatch},
      {"packet default values", PacketDefaultValues},
      {"packet binary payload", PacketBinaryPayload},
      {"packet copies own payload", PacketCopiesOwnPayload},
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
