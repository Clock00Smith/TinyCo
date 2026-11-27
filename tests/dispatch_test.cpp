#include <arpa/inet.h>
#include <netinet/in.h>
#include <poll.h>
#include <sys/socket.h>
#include <unistd.h>

#include <chrono>
#include <cstdint>
#include <cstring>
#include <iostream>
#include <memory>
#include <stdexcept>
#include <string>
#include <vector>

#include "tinyserver/handler.hpp"
#include "tinyserver/mydriver.hpp"
#include "tinyserver/tcp_connection.hpp"
#include "tinyserver/tcp_listener.hpp"
#include "tinyco/coroutine.hpp"
#include "tinyco/scheduler.hpp"

namespace {

using tinyserver::kMsgOk;
using tinyserver::MsgContext;
using tinyserver::Packet;

struct Failure : std::runtime_error {
    explicit Failure(const char* message) : std::runtime_error(message) {}
};

void Require(bool condition, const char* message) {
    if (!condition) {
        throw Failure(message);
    }
}

class TestDriver : public tinyserver::MyDriver {
public:
    TestDriver(const std::string& ip, uint16_t port, tinyco::Scheduler& scheduler)
        : tinyserver::MyDriver(ip, port, scheduler) {}
    int ListenerFd() const { return listener_->GetSocketFd(); }
    size_t ConnCount() const { return connections_.size(); }
};

struct Reply {
    int32_t seq{0};
    int32_t result{0};
    std::string body;
};

std::string Frame(int32_t msgid, int32_t seq, const std::string& body) {
    Packet::Head head{};
    head.msgid = msgid;
    head.seq = seq;
    head.uid = 7;
    head.data_len = static_cast<int32_t>(htonl(static_cast<uint32_t>(body.size())));
    std::string out(sizeof(Packet::Head), '\0');
    std::memcpy(&out[0], &head, sizeof(head));
    out += body;
    return out;
}

uint16_t LocalPort(int fd) {
    sockaddr_in address{};
    socklen_t len = sizeof(address);
    Require(::getsockname(fd, reinterpret_cast<sockaddr*>(&address), &len) == 0, "getsockname");
    return ntohs(address.sin_port);
}

int ConnectTo(uint16_t port) {
    const int fd = ::socket(AF_INET, SOCK_STREAM, 0);
    Require(fd >= 0, "client socket");
    sockaddr_in address{};
    address.sin_family = AF_INET;
    address.sin_port = htons(port);
    Require(::inet_pton(AF_INET, "127.0.0.1", &address.sin_addr) == 1, "inet_pton");
    Require(::connect(fd, reinterpret_cast<sockaddr*>(&address), sizeof(address)) == 0, "connect");
    return fd;
}

void ParseFrames(std::string* buffer, std::vector<Reply>* out) {
    const size_t head_len = sizeof(Packet::Head);
    while (buffer->size() >= head_len) {
        Packet::Head head{};
        std::memcpy(&head, buffer->data(), head_len);
        const int32_t body_len = static_cast<int32_t>(ntohl(static_cast<uint32_t>(head.data_len)));
        if (body_len < 0 || buffer->size() < head_len + static_cast<size_t>(body_len)) {
            return;
        }
        Reply reply;
        reply.seq = head.seq;
        reply.result = head.result;
        reply.body.assign(buffer->data() + head_len, static_cast<size_t>(body_len));
        out->push_back(reply);
        buffer->erase(0, head_len + static_cast<size_t>(body_len));
    }
}

// 边跑主循环边读，直到收够 want 个完整回包或者超过 budget。
void PumpRead(TestDriver* driver, tinyco::Scheduler* scheduler, int fd, size_t want,
              int32_t budget_ms, std::vector<Reply>* replies, std::string* buffer) {
    const auto deadline = std::chrono::steady_clock::now() + std::chrono::milliseconds(budget_ms);
    char chunk[4096];
    while (replies->size() < want && std::chrono::steady_clock::now() < deadline) {
        driver->Update();
        scheduler->RunOnce();
        for (;;) {
            const ssize_t got = ::recv(fd, chunk, sizeof(chunk), MSG_DONTWAIT);
            if (got > 0) {
                buffer->append(chunk, static_cast<size_t>(got));
                continue;
            }
            break;
        }
        ParseFrames(buffer, replies);
        if (replies->size() >= want) {
            break;
        }
        ::usleep(200);
    }
}

void Pump(TestDriver* driver, tinyco::Scheduler* scheduler, int32_t millis) {
    const auto deadline = std::chrono::steady_clock::now() + std::chrono::milliseconds(millis);
    while (std::chrono::steady_clock::now() < deadline) {
        driver->Update();
        scheduler->RunOnce();
        ::usleep(200);
    }
}

// 让出一次再回包：body 必须还在。这就是当初"回包内容是第二帧"的回归。
class EchoHandler : public tinyserver::Handler {
public:
    virtual int32_t OnMsg(MsgContext& ctx) {
        tinyco::Coroutine::SleepFor(std::chrono::milliseconds(30));
        return ctx.Reply(kMsgOk, ctx.msg().body);
    }
};

class LongHandler : public tinyserver::Handler {
public:
    virtual int32_t OnMsg(MsgContext& ctx) {
        tinyco::Coroutine::SleepFor(std::chrono::milliseconds(200));
        return ctx.Reply(kMsgOk, ctx.msg().body);
    }
};

void TwoFramesKeepOwnPayload() {
    tinyco::Scheduler scheduler;
    TestDriver driver("127.0.0.1", 0, scheduler);
    Require(driver.RegHandler(100, std::make_shared<EchoHandler>()) == 0, "reg handler");
    Require(driver.Bind() == 0, "bind");
    Require(driver.Listen() == 0, "listen");

    const int fd = ConnectTo(LocalPort(driver.ListenerFd()));
    const std::string request = Frame(100, 1, "AAAA") + Frame(100, 2, "BBBB");
    Require(::send(fd, request.data(), request.size(), 0) == static_cast<ssize_t>(request.size()),
            "send two frames");

    std::vector<Reply> replies;
    std::string buffer;
    PumpRead(&driver, &scheduler, fd, 2, 800, &replies, &buffer);

    Require(replies.size() == 2, "two replies");
    Require(replies[0].seq == 1 && replies[0].body == "AAAA", "first reply must carry its own body");
    Require(replies[1].seq == 2 && replies[1].body == "BBBB", "second reply must carry its own body");

    ::close(fd);
    Pump(&driver, &scheduler, 20);
    Require(scheduler.CoCount() == 0, "no coroutine left behind");
}

void ClientCloseDuringHandler() {
    tinyco::Scheduler scheduler;
    TestDriver driver("127.0.0.1", 0, scheduler);
    Require(driver.RegHandler(300, std::make_shared<LongHandler>()) == 0, "reg handler");
    Require(driver.RegHandler(100, std::make_shared<EchoHandler>()) == 0, "reg handler");
    Require(driver.Bind() == 0, "bind");
    Require(driver.Listen() == 0, "listen");
    const uint16_t port = LocalPort(driver.ListenerFd());

    const int fd = ConnectTo(port);
    const std::string request = Frame(300, 3, "gone");
    Require(::send(fd, request.data(), request.size(), 0) == static_cast<ssize_t>(request.size()),
            "send request");
    ::close(fd);

    Pump(&driver, &scheduler, 400);
    Require(driver.ConnCount() == 0, "closed connection must be removed");
    Require(scheduler.CoCount() == 0, "handler must finish even though the peer is gone");

    // 服务端还活着：新连接照常服务。
    const int fd2 = ConnectTo(port);
    const std::string request2 = Frame(100, 4, "alive");
    Require(::send(fd2, request2.data(), request2.size(), 0) == static_cast<ssize_t>(request2.size()),
            "send request on new connection");
    std::vector<Reply> replies;
    std::string buffer;
    PumpRead(&driver, &scheduler, fd2, 1, 800, &replies, &buffer);
    Require(replies.size() == 1 && replies[0].body == "alive", "server still serves after peer close");
    ::close(fd2);
}

// 带睡眠协程的调度器被销毁：不能 terminate（原来会 abort）。
void SchedulerDestroyedWhileSleeping() {
    auto scheduler = std::make_unique<tinyco::Scheduler>();
    scheduler->Add(tinyco::Coroutine::Create([] {
        tinyco::Coroutine::SleepFor(std::chrono::seconds(30));
    }));
    scheduler->RunOnce();
    Require(scheduler->CoCount() == 1, "one waiting coroutine before shutdown");
    scheduler.reset();
}

struct TestCase {
    const char* name;
    void (*run)();
};

}  // namespace

int main() {
    const TestCase cases[] = {
        {"two frames keep own payload", TwoFramesKeepOwnPayload},
        {"client close during handler", ClientCloseDuringHandler},
        {"scheduler destroyed while sleeping", SchedulerDestroyedWhileSleeping},
    };

    int failed = 0;
    for (const TestCase& test : cases) {
        try {
            test.run();
            std::cout << "[ OK ] " << test.name << std::endl;
        } catch (const std::exception& error) {
            ++failed;
            std::cout << "[FAIL] " << test.name << ": " << error.what() << std::endl;
        }
    }
    if (failed != 0) {
        std::cout << failed << " case(s) failed" << std::endl;
        return 1;
    }
    std::cout << "all dispatch cases passed" << std::endl;
    return 0;
}
