#pragma once

#include <cstdint>
#include <memory>
#include <vector>

#include "tinydb/pg_db.hpp"

namespace slg {

// tiles 表里的一行：只有"变过的格子"才会有行。地形不在这里。
struct TileRow {
  int32_t x = 0;
  int32_t y = 0;
  int64_t owner_rid = 0;  // 0 = 无主
  int64_t city_id = 0;    // 0 = 没城
  int64_t ver = 0;
};

// 世界地图在 DB 里的那一半：只存占领/城池这类变化，地形以 map.json 为准。
class MapStore {
 public:
  explicit MapStore(std::shared_ptr<tinydb::PgDb> db);

  // 有主或者有城的格子，启动时读回来覆盖到内存地图上。
  int32_t LoadOccupied(std::vector<TileRow>* out);

 private:
  std::shared_ptr<tinydb::PgDb> db_;
};

}  // namespace slg
