#pragma once

#include <cstdint>
#include <memory>
#include <string>

#include "service/demo/pb/slg.pb.h"
#include "tinydb/pg_db.hpp"

namespace demo {

enum : int32_t {
  kStoreNoSpace = -20,  // 地图上找不到空位
};

class PlayerStore {
 public:
  explicit PlayerStore(std::shared_ptr<tinydb::PgDb> db);

  int32_t LoadRole(int64_t uid, const std::shared_ptr<Role>& role);

  //   kDbDuplicate —— uid 已经有角色
  //   kStoreNoSpace —— 地图满
  int32_t CreateRole(int64_t uid, const std::shared_ptr<Role>& role);

  // role.enterServer
  int32_t LoadEnterData(int64_t uid, RoleEnterServerRes* res, std::string* payload);

  // role.myProperty
  int32_t LoadMyProperty(int64_t uid, RoleMyPropertyRes* res, std::string* payload);

 private:
  std::shared_ptr<tinydb::PgDb> db_;
};

}  // namespace demo
