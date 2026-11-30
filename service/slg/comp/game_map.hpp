#pragma once

#include <cstddef>
#include <cstdint>
#include <string>
#include <unordered_map>
#include <utility>
#include <vector>

#include "game_comp.hpp"

namespace slg {

class GameMap : public GameComp {
 public:
  struct MapTile {
    int32_t type = 0;
    int32_t level = 0;
  };

  struct MapTileConf {
    std::string name;
    int32_t wood = 0;
    int32_t iron = 0;
    int32_t stone = 0;
    int32_t grain = 0;
    int32_t durable = 0;
    int32_t defender = 0;
  };

  static constexpr size_t kMaxConfigBytes = 64 * 1024 * 1024;

  explicit GameMap(std::string map_cfg, std::string map_tile_cfg)
      : map_config_path_(std::move(map_cfg)), map_tile_cfg_(std::move(map_tile_cfg)) {}
  ~GameMap() override {}

  // 读两份配置并建好地图。返回 0 表示成功：
  //   -1 路径为空或打不开     -2 单个文件超过 kMaxConfigBytes   -3 读出错
  //   -4 网格 JSON 语法错     -5 w/h 缺失或不是正整数
  //   -6 list 缺失/不是数组/元素个数 != w*h
  //   -7 某个格子不是 [int, int]
  //   -8 属性表 JSON 语法错   -9 Confs 缺失或不是数组
  //   -10 某条 Confs 字段非法（type/level 不是整数、level 不在 [1, 99]、
  //       数值字段不是整数、name 不是字符串）
  //   -11 同一个 type+level 出现两次
  // 任何失败都会清空 map_config_、属性表和地图。
  int32_t Init();

  const std::string& Raw() const { return map_config_; }
  size_t Size() const { return map_config_.size(); }
  const std::string& Path() const { return map_config_path_; }
  bool Empty() const { return map_config_.empty(); }

  int32_t Width() const { return width_; }
  int32_t Height() const { return height_; }

  const MapTile* TileAt(int32_t x, int32_t y) const;

  const MapTileConf* FindTileConf(int32_t type, int32_t level) const;

  const MapTileConf* TileConfAt(int32_t x, int32_t y) const;

  struct TileOwner {
    int64_t owner_rid = 0;
    int64_t city_id = 0;
    int64_t ver = 0;
  };

  int32_t ApplyOwner(int32_t x, int32_t y, int64_t owner_rid, int64_t city_id,
                     int64_t ver);

  // 越界返回 nullptr。
  const TileOwner* OwnerAt(int32_t x, int32_t y) const;
  bool IsOccupied(int32_t x, int32_t y) const;
  size_t OwnedCount() const;

  const std::vector<MapTile>& Tiles() const { return map_tiles_; }

  std::pair<int32_t, int32_t > RandNewCity() const;

  void Tick() override { return; }

 private:
  static int32_t ConfKey(int32_t type, int32_t level) {
    return type * 100 + level;
  }

  void Clear();
  bool CityValid(int32_t x, int32_t y) const;

  // data 是 map.json 的内容，解析成功才替换现有地图。
  int32_t InitMapTiles(const std::string& data);
  // data 是 mapConfig.json 的内容，解析成功才替换现有属性表。
  int32_t InitTileConfs(const std::string& data);

  std::string map_config_path_;
  std::string map_config_;

  std::string map_tile_cfg_;
  std::vector<MapTile> map_tiles_;
  std::vector<TileOwner> owners_;  // 和 map_tiles_ 同下标，y * width_ + x
  std::unordered_map<int32_t, MapTileConf> tile_confs_;
  int32_t width_ = 0;
  int32_t height_ = 0;
};

}  // namespace slg
