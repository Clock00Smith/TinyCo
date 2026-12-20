#pragma once

#include <cstdint>
#include <memory>
#include <string>
#include <vector>

#include "game_comp.hpp"
#include "service/slg/pb/slg.pb.h"

namespace slg {

class City;
class FacilityCfg;
class Role;
class RoleRes;

// 设施升级的返回码：0 = 可以升，<0 = 具体原因（CanUpgradeFac / UpgradeFac 共用）。
// 用 -101.. 这一段，避免和 kMsgErrInternal(-1) / tinydb 的码撞在一起。
enum : int32_t {
  kUpgradeOk = 0,
  kUpgradeNoCity = -101,        // 没有主城
  kUpgradeNoCfg = -102,         // 配置表没加载
  kUpgradeCityMismatch = -103,  // city_id 不是主城
  kUpgradeBadType = -104,       // 设施类型越界
  kUpgradeNoFacility = -105,    // 城里没有这个设施
  kUpgradeInProgress = -106,    // 这个设施正在升级
  kUpgradeMaxLevel = -107,      // 已经满级
  kUpgradeNoConfig = -108,      // 配置表里没配这一级
  kUpgradeNoRoleRes = -109,     // 资源对象没加载
  kUpgradeNoWood = -110,        // 木头不够
  kUpgradeNoIron = -111,        // 铁不够
  kUpgradeNoStone = -112,       // 石料不够
  kUpgradeNoGrain = -113,       // 粮食不够
};

// 返回码对应的名字，打日志用。
const char* UpgradeCodeName(int32_t code);

class Player : public GameComp {
 public:
  Player(int32_t conn_id, int32_t uid, const std::string& session,
         const FacilityCfg* facility_cfg);
  ~Player() override;

  void Tick() override;

  int32_t conn_id() const { return conn_id_; }
  int32_t uid() const { return uid_; }
  const std::string& session() const { return session_; }

  void setRole(std::shared_ptr<Role> role);
  const std::shared_ptr<Role>& role() const { return role_; }

  void setRoleRes(std::shared_ptr<RoleRes> role_res);
  void setRoleRes(const slg::RoleRes& role_res);
  const std::shared_ptr<RoleRes>& role_res() const { return role_res_; }

  void setMainCity(std::shared_ptr<City> city);
  void setMainCity(const slg::MapRoleCity& city);
  const std::shared_ptr<City>& main_city() const { return main_city_; }

  int32_t main_city_id() const { return main_city_id_; }

  int32_t CanUpgradeFac(int32_t city_id, int32_t ftype) const;
  int32_t UpgradeFac(int32_t city_id, int32_t ftype);
  void RollbackUpgradeFac(int32_t city_id, int32_t ftype);

  struct FacilityDone {
    int32_t city_id = 0;
    int32_t type = 0;
    int32_t level = 0;
  };
  std::vector<FacilityDone> TakeFacilityDone();
  int32_t GetFacLevel(int32_t city_id, int32_t ftype) const;
  void UpdateRes(int64_t now_ms);

 private:
  void CheckFacilityUpgrade(int64_t now_ms);

  int32_t conn_id_;
  int32_t uid_;
  std::string session_;
  std::shared_ptr<Role> role_;              // 角色
  int64_t last_settle_ts_{-1};              // 上次结算资源
  std::shared_ptr<RoleRes> role_res_;       // 角色资源
  int32_t main_city_id_{0};                 // 实际上可以多个，先这样
  std::shared_ptr<City> main_city_;
  const FacilityCfg* facility_cfg_ = nullptr;  // 进程级配置，生命周期比 Player 长
  std::vector<FacilityDone> facility_done_;
};

}  // namespace slg
