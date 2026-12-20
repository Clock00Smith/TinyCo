#include "player_store.hpp"

#include <functional>
#include <random>
#include <string>
#include <vector>

#include "service/slg/data/db_defs.hpp"  // slg::pbu
#include "tinyutil/time_util.hpp"

namespace slg {
namespace {

// ---------------------------------------------------------------- 常量
// 一角色的 id 分配：city_id = rid*16 + 1..8，army_id = rid*16 + 9..16。
// 用 16 而不是 1000：proto 里 cityId / Army.id 是 uint32，rid*1000 在 rid 还很小的时候
// 就会溢出 uint32（rid > 430 万）。16 能支撑 2.6 亿个角色，够用。
constexpr int64_t kIdStride = 16;
constexpr int64_t kIdCityMain = 1;
constexpr int64_t kIdArmyFirst = 9;

// 地图 200x200 = 40000 格
constexpr int32_t kMapW = 200;
constexpr int32_t kMapH = 200;
constexpr int64_t kMapCells = static_cast<int64_t>(kMapW) * kMapH;

// 主城开局耐久
constexpr int64_t kMainCityDurable = 1000;

// 主城开局自带哪些设施（对应配置表里的 type；先给一个，按需加）
constexpr int16_t kInitFacilityTypes[] = {1};

// 坐标冲突时最多挪几次
constexpr int32_t kPlaceAttempts = 16;

// ---------------------------------------------------------------- SQL 片段
// role_res 整行写回：$1 = rid，后面依次是资源、产量、容量、结算时间。
const std::string kUpdateRoleResSql =
    "UPDATE role_res SET wood = $2, iron = $3, stone = $4, grain = $5, gold = $6, "
    "decree = $7, wood_yield = $8, iron_yield = $9, stone_yield = $10, "
    "grain_yield = $11, gold_yield = $12, depot_capacity = $13, "
    "last_settle_ts = $14 WHERE rid = $1";
// role_res 这一段 enter 和 myProperty 共用，字段名（json key）必须和
// slg.proto 里 RoleRes 各字段的 json_name 完全一致。
const std::string kRoleResJson =
    "'role_res', jsonb_build_object("
    "  'wood', rr.wood, 'iron', rr.iron, 'stone', rr.stone,"
    "  'grain', rr.grain, 'gold', rr.gold, 'decree', rr.decree,"
    "  'wood_yield', rr.wood_yield, 'iron_yield', rr.iron_yield,"
    "  'stone_yield', rr.stone_yield, 'grain_yield', rr.grain_yield,"
    "  'gold_yield', rr.gold_yield, 'depot_capacity', rr.depot_capacity, 'last_settle_ts', rr.last_settle_ts)";

const std::string kEnterSql =
    "SELECT jsonb_build_object("
    "  'role', jsonb_build_object("
    "    'rid', r.rid, 'uid', r.uid, 'nickName', r.nick, 'sex', r.sex,"
    "    'balance', r.balance, 'headId', r.head_id, 'profile', r.profile),"
    "  " +
    kRoleResJson +
    ")::text AS payload "
    "FROM roles r JOIN role_res rr ON rr.rid = r.rid "
    "WHERE r.uid = $1";

// 这些也是巨丑无比，先凑合后面改去mongodb
const std::string kMyPropertySql =
    "SELECT jsonb_build_object("
    "  " +
    kRoleResJson +
    ","
    "  'mr_builds', '[]'::jsonb,"
    "  'generals', '[]'::jsonb,"
    "  'citys', coalesce(("
    "    SELECT jsonb_agg(jsonb_build_object("
    "      'cityId', c.city_id, 'rid', c.rid, 'name', c.name, 'x', c.x, 'y', c.y,"
    "      'is_main', c.is_main, 'level', c.level,"
    "      'cur_durable', c.cur_durable, 'max_durable', c.max_durable,"
    "      'union_id', c.union_id, 'parent_id', c.parent_id,"
    "      'union_name', c.union_name, 'occupy_time', c.occupy_time))"
    "    FROM cities c WHERE c.rid = r.rid), '[]'::jsonb),"
    "  'armys', coalesce(("
    "    SELECT jsonb_agg(jsonb_build_object("
    "      'id', a.army_id, 'cityId', a.city_id, 'order', a.slot_no,"
    "      'generals', (SELECT coalesce(jsonb_agg(s.general_id ORDER BY s.slot_no), '[]'::jsonb)"
    "                   FROM army_slots s WHERE s.army_id = a.army_id),"
    "      'soldiers', (SELECT coalesce(jsonb_agg(s.soldiers ORDER BY s.slot_no), '[]'::jsonb)"
    "                   FROM army_slots s WHERE s.army_id = a.army_id),"
    "      'con_times', (SELECT coalesce(jsonb_agg(s.con_done_at ORDER BY s.slot_no), '[]'::jsonb)"
    "                    FROM army_slots s WHERE s.army_id = a.army_id),"
    "      'con_cnts', (SELECT coalesce(jsonb_agg(s.con_count ORDER BY s.slot_no), '[]'::jsonb)"
    "                   FROM army_slots s WHERE s.army_id = a.army_id),"
    "      'cmd', a.cmd, 'state', a.state,"
    "      'from_x', a.from_x, 'from_y', a.from_y, 'to_x', a.to_x, 'to_y', a.to_y,"
    "      'start', a.start_ts, 'end', a.end_ts))"
    "    FROM armys a JOIN cities c2 ON c2.city_id = a.city_id WHERE c2.rid = r.rid), '[]'::jsonb)"
    ")::text AS payload "
    "FROM roles r JOIN role_res rr ON rr.rid = r.rid "
    "WHERE r.uid = $1";

// 跑一条"返回 payload 列"的查询，并把 JSON 交给回调。
// 返回码直接透传（kDbNotFound / kDbTimeout / kDbError ……）。
int32_t QueryPayload(tinydb::PgDb& db, const std::string& sql, int64_t uid,
                     const std::function<int32_t(const std::string&)>& on_payload) {
  pqxx::row row;
  int32_t rc = db.QueryOne(sql, row, uid);
  if (rc != tinydb::kDbOk) {
    return rc;
  }
  rc = on_payload(row["payload"].as<std::string>());
  if (rc != tinydb::kDbOk) {
    return rc;
  }
  return tinydb::kDbOk;
}

}  // namespace

PlayerStore::PlayerStore(std::shared_ptr<tinydb::PgDb> db) : db_(std::move(db)) {}

int32_t PlayerStore::LoadRole(int64_t uid, const std::shared_ptr<Role>& role) {
  if (role == nullptr) {
    return tinydb::kDbBadArg;
  }

  pqxx::row row;
  const int32_t rc = db_->QueryOne("SELECT rid, uid, nick, sex, balance, head_id FROM roles WHERE uid = $1", row, uid);
  if (rc != tinydb::kDbOk) {
    return rc;
  }

  role->set_rid(row["rid"].as<int64_t>());
  role->set_uid(row["uid"].as<int64_t>());
  role->set_nick_name(row["nick"].as<std::string>());
  role->set_sex(row["sex"].as<int>());
  role->set_balance(row["balance"].as<int64_t>());
  role->set_head_id(row["head_id"].as<int>());
  return tinydb::kDbOk;
}

int32_t PlayerStore::CreateRole(int64_t uid, const std::shared_ptr<Role>& role, CityPlacement& place) {
  if (role == nullptr) {
    return tinydb::kDbBadArg;
  }
  auto now = tinyutil::TimeUtil::NowMs();

  return db_->RunInTxn([&](pqxx::work& tx) -> int32_t {
    // 1角色
    auto r = tx.exec_params(
        "INSERT INTO roles (uid, nick, sex, head_id, profile) "
        "VALUES ($1, $2, $3, $4, $5) "
        "RETURNING rid",
        uid, role->nick_name(), role->sex(), role->head_id(), role->profile());
    if (r.empty()) {
      return tinydb::kDbError;
    }
    const int64_t rid = r[0]["rid"].as<int64_t>();
    role->set_rid(rid);  // 回填给调用方
    role->set_uid(uid);

    // 2资源
    tx.exec_params(
        "INSERT INTO role_res (rid, wood_yield, iron_yield, stone_yield, grain_yield, gold_yield, last_settle_ts) VALUES ($1, $2, $3, "
        "$4, $5, $6, $7)",
        rid, 10000, 10000, 10000, 10000, 10000, now);

    // 3主城
    const int64_t city_id = rid * kIdStride + kIdCityMain;
    const std::string city_name = role->nick_name() + "的主城";
    int32_t city_x = place.x;
    int32_t city_y = place.y;
    bool placed = false;
    auto ins = tx.exec_params(
        "INSERT INTO cities (city_id, rid, name, x, y, is_main, level, cur_durable, max_durable) "
        "VALUES ($1, $2, $3, $4, $5, true, 1, $6, $6) "
        "ON CONFLICT (x, y) DO NOTHING",
        city_id, rid, city_name, city_x, city_y, kMainCityDurable);
    placed = (ins.affected_rows() == 1);
    if (!placed) {
      return kStoreNoSpace;
    }

    // 4设施
    tx.exec_params(
        "INSERT INTO city_facilities (city_id, type, level, up_time)"
        " SELECT $1, t, 0, 0 FROM unnest(ARRAY[0,1,2,3,4,5,6,7,8,9,10,11,12,13,14,15,16,17,18,19,20,21,22,23,24,25]) "
        "AS "
        "t;",
        city_id);
    // 5军队
    const int64_t army_id = rid * kIdStride + kIdArmyFirst;
    tx.exec_params(
        "INSERT INTO armys (army_id, city_id, slot_no, from_x, from_y, to_x, to_y) "
        "VALUES ($1, $2, 1, $3, $4, $3, $4)",
        army_id, city_id, city_x, city_y);

    // 6占领：tiles 只存变过的格子，第一次写就是 INSERT，不能假设行已存在
    tx.exec_params(
        "INSERT INTO tiles (cell_id, x, y, owner_rid, city_id) "
        "VALUES ($1, $2, $3, $4, $5) "
        "ON CONFLICT (x, y) DO UPDATE "
        "SET owner_rid = EXCLUDED.owner_rid, city_id = EXCLUDED.city_id,"
        "    ver = tiles.ver + 1",
        static_cast<int64_t>(city_y) * kMapW + city_x, city_x, city_y, rid, city_id);

    place.city_id = city_id;

    return tinydb::kDbOk;
  });
}

int32_t PlayerStore::LoadEnterData(int64_t uid, RoleEnterServerRes* res, std::string* payload) {
  return QueryPayload(*db_, kEnterSql, uid, [&](const std::string& json) -> int32_t {
    if (payload != nullptr) {
      *payload = json;
    }
    if (res != nullptr) {
      // 现在影响了，因为得用这个更新game的内存
      return pbu::JsonStringToMessage(json, res).ok() ? tinydb::kDbOk : tinydb::kUnPackErr;
    }
    return tinydb::kDbOk;
  });
}

int32_t PlayerStore::LoadMyProperty(int64_t uid, RoleMyPropertyRes* res, std::string* payload) {
  return QueryPayload(*db_, kMyPropertySql, uid, [&](const std::string& json) -> int32_t {
    if (payload != nullptr) {
      *payload = json;
    }
    if (res != nullptr) {
      return pbu::JsonStringToMessage(json, res).ok() ? tinydb::kDbOk : tinydb::kUnPackErr;
    }
    return tinydb::kDbOk;
  });
}

int32_t PlayerStore::LoadCity(int64_t uid, int32_t city_id, City& city) {
  pqxx::result result;
  auto tc = db_->Query("SELECT city_id, type, level, up_time FROM city_facilities WHERE city_id = $1", result, city_id);
  if (tc != 0) {
    return tinydb::kDbError;
  }
  std::vector<City::Facility> facs;
  facs.reserve(result.size());
  for (const auto& r : result) {
    facs.emplace_back(City::Facility{
        r["type"].as<int32_t>(),
        r["level"].as<int32_t>(),
        r["up_time"].as<int64_t>(),
    });
  }
  city.setFacilities(std::move(facs));
  return 0;
}

int32_t PlayerStore::SaveRoleRes(int64_t rid, const RoleRes& res) {
  int64_t affected = 0;
  const int32_t rc = db_->Exec(
      kUpdateRoleResSql, affected, rid, res.wood(), res.iron(), res.stone(),
      res.grain(), res.gold(), res.decree(), res.wood_yield(), res.iron_yield(),
      res.stone_yield(), res.grain_yield(), res.gold_yield(),
      res.depot_capacity(), res.last_settle_ts());
  if (rc != tinydb::kDbOk) {
    return rc;
  }
  return affected == 0 ? tinydb::kDbNotFound : tinydb::kDbOk;
}

int32_t PlayerStore::SaveFacility(int64_t city_id, int32_t type, int32_t level,
                                  int64_t up_time) {
  int64_t affected = 0;
  const int32_t rc = db_->Exec(
      "UPDATE city_facilities SET level = $1, up_time = $2"
      " WHERE city_id = $3 AND type = $4",
      affected, level, up_time, city_id, type);
  if (rc != tinydb::kDbOk) {
    return rc;
  }
  return affected == 0 ? tinydb::kDbNotFound : tinydb::kDbOk;
}

int32_t PlayerStore::SaveFacilityUpgrade(int64_t rid, int64_t city_id, int32_t type,
                                         int64_t up_time, const RoleRes& res) {
  return db_->RunInTxn([&](pqxx::work& tx) -> int32_t {
    auto fac = tx.exec_params(
        "UPDATE city_facilities SET up_time = $1 WHERE city_id = $2 AND type = $3",
        up_time, city_id, type);
    if (fac.affected_rows() == 0) {
      return tinydb::kDbNotFound;
    }
    tx.exec_params(kUpdateRoleResSql, rid, res.wood(), res.iron(), res.stone(),
                   res.grain(), res.gold(), res.decree(), res.wood_yield(),
                   res.iron_yield(), res.stone_yield(), res.grain_yield(),
                   res.gold_yield(), res.depot_capacity(), res.last_settle_ts());
    return tinydb::kDbOk;
  });
}

}  // namespace slg
