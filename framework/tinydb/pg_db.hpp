#pragma once

#include <pqxx/pqxx>
#include <condition_variable>
#include <deque>
#include <iostream>
#include <mutex>
#include <thread>
#include <vector>

#include "db.hpp"
#include "tinyco/scheduler.hpp"

namespace tinydb {
class PgDb : public DB {
 public:
  PgDb(const std::string& cfg, int32_t worker_threads_num, std::shared_ptr<tinyco::Scheduler> sche);
  ~PgDb() override;
  int32_t Init() override;
  int32_t Load(const std::string& table, int64_t key, std::string& data) override;
  int32_t Save(const std::string& table, int64_t key, const std::string& data) override;

  struct PGResult {
    pqxx::result result;
    pqxx::row row;
    int64_t affected{0};
  };

  template <typename... Args>
  int32_t Exec(const std::string& sql, int64_t& out_affected, Args&&... args) {
    auto box = std::make_shared<PGResult>();
    const int32_t rc = CoSubmit(
        [sql = std::string(sql), tup = std::make_tuple(std::forward<Args>(args)...),
         box](pqxx::connection* conn) -> int32_t {
          try {
            pqxx::nontransaction tx(*conn);
            auto r = std::apply([&](auto&&... a) { return tx.exec_params(sql, a...); }, tup);
            box->affected = static_cast<int64_t>(r.affected_rows());
            return kDbOk;
          } catch (const std::exception& e) {
            std::cerr << "exec failed: " << e.what() << std::endl;
            return MapError(e);
          }
        },
        tinyco::Coroutine::Current()->GetCoId());
    if (rc == kDbOk) {
      out_affected = box->affected;
    }
    return rc;
  }

  template <typename... Args>
  int32_t Query(const std::string& sql, pqxx::result& out_result, Args&&... args) {
    auto box = std::make_shared<PGResult>();
    const int32_t rc = CoSubmit(
        [sql = std::string(sql), tup = std::make_tuple(std::forward<Args>(args)...),
         box](pqxx::connection* conn) -> int32_t {
          try {
            pqxx::nontransaction tx(*conn);
            box->result = std::apply([&](auto&&... a) { return tx.exec_params(sql, a...); }, tup);
            return kDbOk;
          } catch (const std::exception& e) {
            std::cerr << "query failed: " << e.what() << std::endl;
            return MapError(e);
          }
        },
        tinyco::Coroutine::Current()->GetCoId());
    if (rc == kDbOk) {
      out_result = box->result;
    }
    return rc;
  }

  template <typename... Args>
  int32_t QueryOne(const std::string& sql, pqxx::row& out_row, Args&&... args) {
    auto box = std::make_shared<PGResult>();
    const int32_t rc = CoSubmit(
        [sql = std::string(sql), tup = std::make_tuple(std::forward<Args>(args)...),
         box](pqxx::connection* conn) -> int32_t {
          try {
            pqxx::nontransaction tx(*conn);
            auto r = std::apply([&](auto&&... a) { return tx.exec_params(sql, a...); }, tup);
            if (r.empty()) {
              return kDbNotFound;
            }
            if (r.size() > 1) {
              std::cerr << "QueryOne got " << r.size() << " rows, expect 1" << std::endl;
              return kDbError;
            }
            box->row = r[0];
            return kDbOk;
          } catch (const std::exception& e) {
            std::cerr << "query failed: " << e.what() << std::endl;
            return MapError(e);
          }
        },
        tinyco::Coroutine::Current()->GetCoId());
    if (rc == kDbOk) {
      out_row = box->row;
    }
    return rc;
  }

  template <typename Fn>
  int32_t RunInTxn(Fn&& fn) {
    return CoSubmit(
        [fn](pqxx::connection* conn) -> int32_t {
          try {
            pqxx::work tx{*conn};
            const int32_t rc = fn(tx);
            if (rc != kDbOk) {
              tx.abort();
              return rc;
            }
            tx.commit();
            return kDbOk;
          } catch (const pqxx::unique_violation& e) {
            std::cerr << "txn duplicate: " << e.what() << std::endl;
            return kDbDuplicate;
          } catch (const std::exception& e) {
            std::cerr << "txn failed: " << e.what() << std::endl;
            return MapError(e);
          }
        },
        tinyco::Coroutine::Current()->GetCoId());
  }

 private:
  struct DBJob {
    std::function<int32_t(pqxx::connection*)> fn_;
    int32_t co_id_;
    int32_t* rc_out;
  };

  struct JobQueue {
    std::mutex mu;
    std::condition_variable cv;
    std::deque<DBJob> jobs;
    bool stop{false};
    std::shared_ptr<tinyco::Scheduler> sche;
  };

  class Worker {
   public:
    Worker(const std::string& cfg);
    int32_t Init(JobQueue& jobs);
    std::thread thread_;
    std::unique_ptr<pqxx::connection> conn_;
    std::string cfg_;

    JobQueue* jobs_;
  };

  // pqxx 异常 → 统一返回码
  static int32_t MapError(const std::exception& e) {
    if (dynamic_cast<const pqxx::broken_connection*>(&e) != nullptr) {
      return kDbConnLost;
    }
    const auto* sql_err = dynamic_cast<const pqxx::sql_error*>(&e);
    if (sql_err == nullptr) {
      return kDbError;
    }
    const std::string& code = sql_err->sqlstate();
    if (code == "57014") {  // statement_timeout / cancel
      return kDbTimeout;
    }
    if (code == "23505") {  // unique_violation
      return kDbDuplicate;
    }
    if (code == "40001" || code == "40P01") {  // serialization / deadlock
      return kDbConflict;
    }
    return kDbError;
  }

  int32_t CoSubmit(std::function<int32_t(pqxx::connection*)> fn, int32_t co_id);

  std::string pg_cfg_;

  int32_t worker_num_;
  std::vector<Worker> workers_;
  JobQueue jobs_;

  std::shared_ptr<tinyco::Scheduler> sche_;
};

}  // namespace tinydb
