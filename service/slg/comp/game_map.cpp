#include "service/slg/comp/game_map.hpp"

#include <utility>
#include <random>
#include <iostream>

#include <rapidjson/document.h>

#include "tinyutil/file_util.hpp"
#include "tinyutil/time_util.hpp"

namespace slg {

namespace {

// 一个格子固定是 [type, level]。
constexpr rapidjson::SizeType kTileFields = 2;

// 缺省字段按 0 处理；出现但不是整数就算坏配置。
bool ReadIntField(const rapidjson::Value& obj, const char* key, int32_t* out) {
  const auto it = obj.FindMember(key);
  if (it == obj.MemberEnd()) {
    return true;
  }
  if (!it->value.IsInt()) {
    return false;
  }
  *out = it->value.GetInt();
  return true;
}

}  // namespace

void GameMap::Clear() {
  map_config_.clear();
  map_tiles_.clear();
  owners_.clear();
  tile_confs_.clear();
  width_ = 0;
  height_ = 0;
}

int32_t GameMap::Init() {
  Clear();
  if (map_config_path_.empty() || map_tile_cfg_.empty()) {
    return -1;
  }

  // 1属性表
  std::string data;
  int32_t rc = tinyutil::FileUtil::ReadAll(map_config_path_, data, kMaxConfigBytes);
  if (rc != 0) {
    return rc;
  }
  map_config_ = std::move(data);

  rc = InitTileConfs(map_config_);
  if (rc != 0) {
    Clear();
    return rc;
  }

  // 2地形
  rc = tinyutil::FileUtil::ReadAll(map_tile_cfg_, data, kMaxConfigBytes);
  if (rc != 0) {
    Clear();
    return rc;
  }
  rc = InitMapTiles(data);
  if (rc != 0) {
    Clear();
    return rc;
  }
  return 0;
}

int32_t GameMap::InitTileConfs(const std::string& data) {
  rapidjson::Document doc;
  doc.Parse(data.c_str(), data.size());
  if (doc.HasParseError() || !doc.IsObject()) {
    return -8;
  }

  const auto confs = doc.FindMember("Confs");
  if (confs == doc.MemberEnd() || !confs->value.IsArray()) {
    return -9;
  }

  std::unordered_map<int32_t, MapTileConf> table;
  table.reserve(confs->value.Size());
  for (const auto& entry : confs->value.GetArray()) {
    if (!entry.IsObject()) {
      return -10;
    }
    const auto type = entry.FindMember("type");
    const auto level = entry.FindMember("level");
    if (type == entry.MemberEnd() || !type->value.IsInt() || level == entry.MemberEnd() || !level->value.IsInt()) {
      return -10;
    }
    const int32_t t = type->value.GetInt();
    const int32_t l = level->value.GetInt();
    if (t < 0 || l < 1 || l > 99) {
      return -10;
    }

    MapTileConf conf;
    const auto name = entry.FindMember("name");
    if (name != entry.MemberEnd()) {
      if (!name->value.IsString()) {
        return -10;
      }
      conf.name.assign(name->value.GetString(), name->value.GetStringLength());
    }
    if (!ReadIntField(entry, "Wood", &conf.wood) || !ReadIntField(entry, "iron", &conf.iron) ||
        !ReadIntField(entry, "stone", &conf.stone) || !ReadIntField(entry, "grain", &conf.grain) ||
        !ReadIntField(entry, "durable", &conf.durable) || !ReadIntField(entry, "defender", &conf.defender)) {
      return -10;
    }

    if (!table.emplace(ConfKey(t, l), std::move(conf)).second) {
      return -11;
    }
  }

  tile_confs_ = std::move(table);
  return 0;
}

int32_t GameMap::InitMapTiles(const std::string& data) {
  rapidjson::Document doc;
  doc.Parse(data.c_str(), data.size());
  if (doc.HasParseError() || !doc.IsObject()) {
    return -4;
  }

  const auto w = doc.FindMember("w");
  const auto h = doc.FindMember("h");
  if (w == doc.MemberEnd() || !w->value.IsInt() || w->value.GetInt() <= 0 || h == doc.MemberEnd() ||
      !h->value.IsInt() || h->value.GetInt() <= 0) {
    return -5;
  }
  const int32_t width = w->value.GetInt();
  const int32_t height = h->value.GetInt();

  const auto list = doc.FindMember("list");
  if (list == doc.MemberEnd() || !list->value.IsArray()) {
    return -6;
  }
  const auto& grid = list->value;
  const size_t expect = static_cast<size_t>(width) * static_cast<size_t>(height);
  if (grid.Size() != expect) {
    return -6;
  }

  // 先攒到临时 vector，解析完再换给成员：中途失败不留半张地图。
  std::vector<MapTile> tiles;
  tiles.reserve(expect);
  for (rapidjson::SizeType i = 0; i < grid.Size(); ++i) {
    const auto& cell = grid[i];
    if (!cell.IsArray() || cell.Size() != kTileFields || !cell[0].IsInt() || !cell[1].IsInt() || cell[0].GetInt() < 0 ||
        cell[1].GetInt() < 0) {
      return -7;
    }
    tiles.push_back(MapTile{cell[0].GetInt(), cell[1].GetInt()});
  }

  map_tiles_ = std::move(tiles);
  owners_.assign(expect, TileOwner{});
  width_ = width;
  height_ = height;
  return 0;
}

const GameMap::MapTile* GameMap::TileAt(int32_t x, int32_t y) const {
  if (x < 0 || y < 0 || x >= width_ || y >= height_) {
    return nullptr;
  }
  const size_t index = static_cast<size_t>(y) * static_cast<size_t>(width_) + static_cast<size_t>(x);
  if (index >= map_tiles_.size()) {
    return nullptr;
  }
  return &map_tiles_[index];
}

const GameMap::MapTileConf* GameMap::FindTileConf(int32_t type, int32_t level) const {
  if (level < 1 || level > 99) {
    return nullptr;
  }
  const auto it = tile_confs_.find(ConfKey(type, level));
  return it == tile_confs_.end() ? nullptr : &it->second;
}

const GameMap::MapTileConf* GameMap::TileConfAt(int32_t x, int32_t y) const {
  const MapTile* tile = TileAt(x, y);
  return tile == nullptr ? nullptr : FindTileConf(tile->type, tile->level);
}

int32_t GameMap::ApplyOwner(int32_t x, int32_t y, int64_t owner_rid, int64_t city_id, int64_t ver) {
  if (x < 0 || y < 0 || x >= width_ || y >= height_) {
    return -1;
  }
  const size_t index = static_cast<size_t>(y) * static_cast<size_t>(width_) + static_cast<size_t>(x);
  if (index >= owners_.size()) {
    return -1;
  }
  owners_[index] = TileOwner{owner_rid, city_id, ver};
  return 0;
}

const GameMap::TileOwner* GameMap::OwnerAt(int32_t x, int32_t y) const {
  if (x < 0 || y < 0 || x >= width_ || y >= height_) {
    return nullptr;
  }
  const size_t index = static_cast<size_t>(y) * static_cast<size_t>(width_) + static_cast<size_t>(x);
  if (index >= owners_.size()) {
    return nullptr;
  }
  return &owners_[index];
}

bool GameMap::IsOccupied(int32_t x, int32_t y) const {
  const TileOwner* owner = OwnerAt(x, y);
  return owner != nullptr && (owner->owner_rid != 0 || owner->city_id != 0);
}

size_t GameMap::OwnedCount() const {
  size_t n = 0;
  for (const auto& owner : owners_) {
    if (owner.owner_rid != 0 || owner.city_id != 0) {
      ++n;
    }
  }
  return n;
}

std::pair<int32_t, int32_t> GameMap::RandNewCity() const {
  std::mt19937 gen(tinyutil::TimeUtil::NowMs());
  std::uniform_int_distribution<int> dist(1, 199);
  for (int32_t i = 0; i < 16; i++) {
    int32_t x = static_cast<int32_t>(dist(gen));
    int32_t y = static_cast<int32_t>(dist(gen));
    if (CityValid(x, y)) {
      std::cout << "random new city" << x << "," << y << std::endl;
      return std::make_pair(x, y);
    }
  }
  return std::make_pair(-1, -1);
}

bool GameMap::CityValid(int32_t x, int32_t y) const {
  // TODO
  // 暂时只检查一格，原版也是这样，虽然其实算个bug，两个城贴在一起其实是有问题的
  // 而且好像城坐下去也没把3x3的给占领掉？
  auto to_ptr = OwnerAt(x, y);
  if (to_ptr == nullptr) {
    return false;
  }
  if (to_ptr->owner_rid == 0) {
    return true;
  }
  return false;
}
}  // namespace slg
