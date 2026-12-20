#pragma once
#include "game_comp.hpp"
#include <map>
#include "player.hpp"
#include <memory>
namespace slg {
class PlayerMgr : public GameComp {
 public:
  ~PlayerMgr() = default; 
  void Tick() {
    for (auto itr = players_.begin(); itr != players_.end(); itr++) {
      itr->second->Tick();
    }
  }

  void AddPlayer(std::shared_ptr<Player> p) {
    players_[p->uid()] = p;
    player_sessions_[p->session()] = p;
    player_conns_[p->conn_id()] = p;
  }

  std::shared_ptr<Player> GetPlayerBySession(const std::string& session) {
    auto itr = player_sessions_.find(session);
    if (itr == player_sessions_.end()) {
      return nullptr;
    }
    return itr->second;
  }
  std::shared_ptr<Player> GetPlayerByUid(int32_t uid) {
    auto itr = players_.find(uid);
    if (itr == players_.end()) {
      return nullptr;
    }
    return itr->second;
  }
  std::vector<Player::FacilityDone> TakeFacilityDone() {
    std::vector<Player::FacilityDone> out;
    for (auto& itr : players_) {
      auto one = itr.second->TakeFacilityDone();
      out.insert(out.end(), one.begin(), one.end());
    }
    return out;
  }

  std::shared_ptr<Player> GetPlayerByConnId(int32_t conn_id) {
    auto itr = player_conns_.find(conn_id);
    if (itr == player_conns_.end()) {
      return nullptr;
    }
    return itr->second;
  }

 private:
  std::map<int32_t, std::shared_ptr<Player>> players_;
  std::map<std::string, std::shared_ptr<Player>> player_sessions_;
  std::map<int32_t, std::shared_ptr<Player>> player_conns_;
};
}  // namespace slg
