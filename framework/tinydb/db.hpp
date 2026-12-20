#pragma once
#include <cstdint>
#include <functional>
#include <string>

namespace tinydb {

// 传输层返回码：0 = 成功，负数 = 失败。
// 业务层（PlayerStore 之类）直接透传这一套，不要再自己定义一份，
// 否则很容易出现"SQL 报错 -1"和"查不到 -1"撞车。
enum : int32_t {
  kDbOk = 0,
  kDbNotFound = -1,   // 查不到（0 行）
  kDbBadArg = -2,     // 参数非法（比如出参指针为空）
  kDbError = -3,      // 其它数据库错误（语法 / 约束 / 类型转换……）
  kDbTimeout = -5,    // sqlstate 57014：statement_timeout 或语句被取消
  kDbConnLost = -6,   // 连接断开，需要重连
  kDbDuplicate = -7,  // sqlstate 23505：唯一键冲突
  kDbConflict = -8,   // sqlstate 40001 / 40P01：并发冲突，可以整个事务重试
  kUnPackErr = -9,
};

class DB {
 public:
  DB() {}
  virtual ~DB() {}
  virtual int32_t Init() = 0;
  virtual int32_t Load(const std::string& table, int64_t key, std::string& data) = 0;
  virtual int32_t Save(const std::string& table, int64_t key, const std::string& data) = 0;
};

class DBJob {
 public:
  std::function<int32_t()> fn_;
  int32_t co_id_;
};
}  // namespace tinydb
