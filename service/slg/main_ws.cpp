// WebSocket 入口（JSON 信封），8081。
//
// 客户端协议：握手后服务端先推 {"name":"handshake",...}，
// 之后请求用 name 路由，回包用 code/msg。

#include <cstdlib>
#include <functional>
#include <memory>
#include <string>
#include <unistd.h>
#include <vector>

#include "service/slg/handlers/login_handler.hpp"
#include "service/slg/handlers/role_handler.hpp"
#include "service/slg/handlers/nation_handler.hpp"
#include "service/slg/handlers/heartbeat_handler.hpp"
#include "service/slg/handlers/city_handler.hpp"
#include "service/slg/comp/game_map.hpp"
#include "service/slg/comp/game.hpp"
#include "tinyserver/ws_driver.hpp"
#include "tinyco/scheduler.hpp"
#include "tinyco/stack_pool.hpp"
#include "service/slg/data/map_store.hpp"
#include "service/slg/data/player_store.hpp"
#include "server.hpp"

namespace {
// 感觉好丑，凑合先
void RunBlocking(tinyco::Scheduler& scheduler, const std::function<void()>& fn) {
  bool done = false;
  auto co = tinyco::Coroutine::Create([&]() {
    try {
      fn();
    } catch (...) {
    }
    done = true;
  });
  scheduler.Add(std::move(co));
  while (!done) {
    if (scheduler.RunOnce() == 0) {
      ::usleep(1000);
    }
  }
}

int32_t LoadOccupiedTiles(slg::MapStore& store, slg::GameMap& map) {
  std::vector<slg::TileRow> occupied;
  const int32_t rc = store.LoadOccupied(&occupied);
  if (rc != tinydb::kDbOk) {
    return rc;
  }
  for (const auto& tile : occupied) {
    map.ApplyOwner(tile.x, tile.y, tile.owner_rid, tile.city_id, tile.ver);
  }

  std::cout << "map: " << map.Width() << "x" << map.Height()
            << " occupied=" << map.OwnedCount() << " (db rows=" << occupied.size()
            << ")" << std::endl;
  return tinydb::kDbOk;
}

}  // namespace

int main() {
  tinyco::StackPool::GetInstance().SetCapacityAndPrepare(256);

  auto scheduler = std::make_shared<tinyco::Scheduler>();
  // 按127吧，等cfg接了再改了
  const char* ws_ip_env = std::getenv("TINYCO_WS_IP");
  const char* ws_port_env = std::getenv("TINYCO_WS_PORT");
  const std::string ws_ip = ws_ip_env != nullptr ? ws_ip_env : "127.0.0.1";
  const int32_t ws_port =
      ws_port_env != nullptr ? std::atoi(ws_port_env) : 8081;
  tinyserver::WsDriver driver(ws_ip, static_cast<uint16_t>(ws_port), *scheduler);
  auto game = std::make_shared<slg::Game>();
  auto ret = game->Init();
  if (ret != 0) {
    std::cout << "init failed" << ret << std::endl;
    return 0;
  }

  const char* dsn_env = std::getenv("TINYCO_PG_DSN");
  const std::string dsn =
      dsn_env != nullptr ? std::string(dsn_env)
                         : "host=127.0.0.1 port=5432 dbname=game user=postgres password=dev";
  auto pgdb = std::make_shared<tinydb::PgDb>(dsn, 1, scheduler);
  ret = pgdb->Init();
  if (ret != 0) {
    std::cout << "db init failed" << ret << std::endl;
    return 0;
  }
  auto ps = std::make_shared<slg::PlayerStore>(pgdb);

  // ---- 世界地图的动态一半：tiles 表 ----
  // 地形在 map.json 里，tiles 只管"谁占的、上面有没有城"。
  auto map_store = std::make_shared<slg::MapStore>(pgdb);
  auto world = game->gameMap();
  int32_t map_rc = tinydb::kDbOk;
  RunBlocking(*scheduler, [&]() { map_rc = LoadOccupiedTiles(*map_store, *world); });
  if (map_rc != tinydb::kDbOk) {
    std::cout << "map load failed " << map_rc << std::endl;
    return 0;
  }

  auto accountLoginHandler = tinyserver::MakeJsonHandler(std::make_shared<slg::AccountLoginHandler>(game, ps));
  driver.RegName("account.login", accountLoginHandler);
  auto accountReLoginHandler = tinyserver::MakeJsonHandler(std::make_shared<slg::AccountReLoginHandler>(game, ps));
  driver.RegName("account.reLogin", accountReLoginHandler);

  auto roleEnterServerHandler = tinyserver::MakeJsonHandler(std::make_shared<slg::RoleEnterServerHandler>(game, ps));
  driver.RegName("role.enterServer", roleEnterServerHandler);
  auto roleMyPropertyHandler = tinyserver::MakeJsonHandler(std::make_shared<slg::RoleMyPropertyHandler>(game, ps));
  driver.RegName("role.myProperty", roleMyPropertyHandler);
  auto roleCreateHandler = tinyserver::MakeJsonHandler(std::make_shared<slg::RoleCreateHandler>(game, ps));
  driver.RegName("role.create", roleCreateHandler);

  auto cityFacilitiesHandler = tinyserver::MakeJsonHandler(std::make_shared<slg::CityFacilitiesHandler>(game, ps));
  driver.RegName("city.facilities", cityFacilitiesHandler);
  auto cityUpFacilityHandler = tinyserver::MakeJsonHandler(std::make_shared<slg::CityUpFacilityHandler>(game, ps));
  driver.RegName("city.upFacility", cityUpFacilityHandler);

  auto nationHandler = std::make_shared<slg::NationHandler>(game);
  driver.RegName("nationMap.config", nationHandler);

  driver.RegName("heartbeat", std::make_shared<slg::HeartbeatHandler>());

  if (driver.Bind() < 0 || driver.Listen() < 0) {
    return 1;
  }

  for (;;) {
    // tick 的时候加个elapse，TODO了
    game->Tick();

    // 到点升级完成的设施：tick 里只改内存，这里丢给协程写库，
    // 不在 tick 里同步等 DB；没有变化就什么都不做。
    auto done = game->playerMgr()->TakeFacilityDone();
    if (!done.empty()) {
      auto co = tinyco::Coroutine::Create([done = std::move(done), ps]() {
        for (const auto& fac : done) {
          const int32_t rc = ps->SaveFacility(fac.city_id, fac.type, fac.level, 0);
          if (rc != tinydb::kDbOk) {
            std::cout << "SaveFacility failed " << rc << std::endl;
          }
        }
      });
      scheduler->Add(std::move(co));
    }

    const int n = driver.Update() + scheduler->RunOnce();
    if (n == 0) {
      usleep(1000);
    }
  }
}