// 包协议入口（32 字节头 + body），8080。
//
// 这个文件是业务的"组装点"：选哪个 driver、听哪个端口、注册哪些 handler。
// 业务实现里不应该出现 MyDriver / TcpDriver 这些类型。

#include <memory>
#include <unistd.h>

#include "service/demo/handlers/login_handler.hpp"
#include "service/demo/handlers/lua_handler.hpp"
#include "tinyserver/mydriver.hpp"
#include "tinyco/scheduler.hpp"
#include "tinyco/stack_pool.hpp"

int main() {
  tinyco::StackPool::GetInstance().SetCapacityAndPrepare(256);

  auto scheduler = std::make_unique<tinyco::Scheduler>();
  tinyserver::MyDriver driver("127.0.0.1", 8080, *scheduler);

  driver.RegHandler(2000, std::make_shared<demo::LuaHandler>());

  if (driver.Bind() < 0 || driver.Listen() < 0) {
    return 1;
  }

  for (;;) {
    const int n = driver.Update() + scheduler->RunOnce();
    if (n == 0) {
      usleep(1000);
    }
  }
}
