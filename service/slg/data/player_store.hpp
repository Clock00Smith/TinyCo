#pragma once

#include <cstdint>
#include <memory>
#include <string>

#include "service/slg/pb/slg.pb.h"
#include "tinydb/pg_db.hpp"
#include "service/slg/comp/city.hpp"

namespace slg {

enum : int32_t {
  kStoreNoSpace = -20,  // 地图上找不到空位
};

class PlayerStore {
  // 这玩意很多的uid其实是用不上的，不过一样带上，一个是可以校验，另一个是以后有需要可以做uid 串行
 public:
  explicit PlayerStore(std::shared_ptr<tinydb::PgDb> db);

  int32_t LoadRole(int64_t uid, const std::shared_ptr<Role>& role);

  // 主城落在哪。建角色成功后回给上层，用来同步内存地图。
  struct CityPlacement {
    int32_t x = 0;
    int32_t y = 0;
    int64_t city_id = 0;
  };

  //   kDbDuplicate —— uid 已经有角色
  //   kStoreNoSpace —— 地图满
  int32_t CreateRole(int64_t uid, const std::shared_ptr<Role>& role, CityPlacement& place);

  // role.enterServer
  int32_t LoadEnterData(int64_t uid, RoleEnterServerRes* res, std::string* payload);

  // role.myProperty
  int32_t LoadMyProperty(int64_t uid, RoleMyPropertyRes* res, std::string* payload);

  int32_t LoadCity(int64_t uid, int32_t city_id, City& city);

  // 进服/资源变动节点：把当前资源写回 role_res
  int32_t SaveRoleRes(int64_t rid, const RoleRes& res);

  // 升级完成节点：写回一条设施的等级和 up_time
  int32_t SaveFacility(int64_t city_id, int32_t type, int32_t level, int64_t up_time);

  // 升级开始节点：设施的 up_time + 扣完的资源，一个事务里写
  int32_t SaveFacilityUpgrade(int64_t rid, int64_t city_id, int32_t type,
                              int64_t up_time, const RoleRes& res);

 private:
  std::shared_ptr<tinydb::PgDb> db_;
};

}  // namespace slg
