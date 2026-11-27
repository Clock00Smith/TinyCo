#pragma once
#include "game_comp.hpp"
#include <string>
#include "service/demo/pb/slg.pb.h"
namespace demo {
class Player : public GameComp {
 public:
  Player(int32_t conn_id, int32_t uid, const std::string& session) : conn_id_(conn_id), uid_(uid), session_(session) {}
  ~Player() {}
  void Tick() { return; }
  int32_t conn_id() const { return conn_id_; }
  int32_t uid() const { return uid_; }
  std::string session() const { return session_; }
  void setRole(std::shared_ptr<demo::Role> role) { role_ = role; }
  std::shared_ptr<demo::Role> role() { return role_; }

 private:
  int32_t conn_id_;
  int32_t uid_;
  std::string session_;
  std::shared_ptr<demo::Role> role_;
};
}  // namespace demo
