#pragma once
#include <memory>
#include "game_map.hpp"
#include "player_mgr.hpp"
namespace slg {
class Game {
 public:
  Game() {}
  int32_t Init() {
    player_mgr_ = std::make_shared<PlayerMgr>();
    game_map_ = std::make_shared<GameMap>("../conf/mapConfig.json",
                                         "../conf/map.json");
    if (game_map_->Init() != 0) {
      return 1;
    }
    return 0;
  }
  std::shared_ptr<GameMap> gameMap() { return game_map_; }
  std::shared_ptr<PlayerMgr> playerMgr() { return player_mgr_; }

 private:
  std::shared_ptr<GameMap> game_map_;
  std::shared_ptr<PlayerMgr> player_mgr_;
};
}  // namespace slg
