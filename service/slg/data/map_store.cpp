#include "service/slg/data/map_store.hpp"

#include <utility>

namespace slg {

MapStore::MapStore(std::shared_ptr<tinydb::PgDb> db) : db_(std::move(db)) {}

int32_t MapStore::LoadOccupied(std::vector<TileRow>* out) {
  if (out == nullptr) {
    return tinydb::kDbBadArg;
  }
  pqxx::result res;
  const int32_t rc = db_->Query(
      "SELECT x, y, coalesce(owner_rid, 0) AS owner_rid,"
      "       coalesce(city_id, 0) AS city_id, ver "
      "FROM tiles "
      "WHERE owner_rid IS NOT NULL OR city_id IS NOT NULL "
      "ORDER BY y, x",
      res);
  if (rc != tinydb::kDbOk) {
    return rc;
  }

  std::vector<TileRow> rows;
  rows.reserve(res.size());
  for (const auto& r : res) {
    TileRow t;
    t.x = r["x"].as<int32_t>();
    t.y = r["y"].as<int32_t>();
    t.owner_rid = r["owner_rid"].as<int64_t>();
    t.city_id = r["city_id"].as<int64_t>();
    t.ver = r["ver"].as<int64_t>();
    rows.push_back(t);
  }
  *out = std::move(rows);
  return tinydb::kDbOk;
}

}  // namespace slg
