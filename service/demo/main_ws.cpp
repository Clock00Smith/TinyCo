// WebSocket 入口（JSON 信封），8081。
//
// 客户端协议：握手后服务端先推 {"name":"handshake",...}，
// 之后请求用 name 路由，回包用 code/msg。

#include <memory>
#include <unistd.h>

#include "service/demo/handlers/login_handler.hpp"
#include "service/demo/handlers/role_handler.hpp"
#include "service/demo/handlers/nation_handler.hpp"
#include "service/demo/handlers/heartbeat_handler.hpp"
#include "service/demo/comp/game_map.hpp"
#include "service/demo/comp/game.hpp"
#include "tinyserver/ws_driver.hpp"
#include "tinyco/scheduler.hpp"
#include "tinyco/stack_pool.hpp"
#include "service/demo/data/player_store.hpp"

int main() {
  tinyco::StackPool::GetInstance().SetCapacityAndPrepare(256);

  auto scheduler = std::make_shared<tinyco::Scheduler>();
  tinyserver::WsDriver driver("127.0.0.1", 8081, *scheduler);
  auto game = std::make_shared<demo::Game>();
  auto ret = game->Init();
  if (ret != 0) {
    std::cout << "init failed" << ret << std::endl;
    return 0;
  }

  auto pgdb = std::make_shared<tinydb::PgDb>("host=localhost port=5432 dbname=game user=postgres password=dev", 1, scheduler);
  ret = pgdb->Init();
  if (ret != 0) {
    std::cout << "db init failed" << ret << std::endl;
    return 0;
  }
  auto ps = std::make_shared<demo::PlayerStore>(pgdb);

  auto accountLoginHandler = tinyserver::MakeJsonHandler(std::make_shared<demo::AccountLoginHandler>(game, ps));
  driver.RegName("account.login", accountLoginHandler);

  auto accountReLoginHandler = tinyserver::MakeJsonHandler(std::make_shared<demo::AccountReLoginHandler>(game, ps));
  driver.RegName("account.reLogin", accountReLoginHandler);

  auto roleEnterServerHandler = tinyserver::MakeJsonHandler(std::make_shared<demo::RoleEnterServerHandler>(game, ps));
  driver.RegName("role.enterServer", roleEnterServerHandler);

  auto roleMyPropertyHandler = tinyserver::MakeJsonHandler(std::make_shared<demo::RoleMyPropertyHandler>(game, ps));
  driver.RegName("role.myProperty", roleMyPropertyHandler);

  auto roleCreateHandler = tinyserver::MakeJsonHandler(std::make_shared<demo::RoleCreateHandler>(game, ps));
  driver.RegName("role.create", roleCreateHandler);

  auto nationHandler = std::make_shared<demo::NationHandler>(game);
  driver.RegName("nationMap.config", nationHandler);

  driver.RegName("heartbeat", std::make_shared<demo::HeartbeatHandler>());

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