#pragma once
#include <string>
#include "game_comp.hpp"
#include "city.hpp"
#include "service/slg/pb/slg.pb.h"
namespace slg {
class Player : public GameComp {
 public:
  Player(int32_t conn_id, int32_t uid, const std::string& session) : conn_id_(conn_id), uid_(uid), session_(session) {}
  ~Player() {}
  void Tick() { return; }
  int32_t conn_id() const { return conn_id_; }
  int32_t uid() const { return uid_; }
  std::string session() const { return session_; }
  void setRole(std::shared_ptr<slg::Role> role) { role_ = role; }
  std::shared_ptr<slg::Role> role() { return role_; }
  int32_t city_id() const {return city_id_;}
  void setCity(std::shared_ptr<City> city) { city_ = city; }
  std::shared_ptr<City> city() { return city_; }

 private:
  int32_t conn_id_;
  int32_t uid_;
  std::string session_;
  std::shared_ptr<slg::Role> role_;  // 角色
  int32_t city_id_; // 实际上可以多个，先这样
  std::shared_ptr<City> city_;
};
}  // namespace slg
