#include "tinydb/pg_db.hpp"

#include <iostream>

namespace tinydb {

PgDb::PgDb(const std::string& cfg, int32_t worker_threads_num, std::shared_ptr<tinyco::Scheduler> sche) : sche_(sche) {
  pg_cfg_ = cfg;
  worker_num_ = worker_threads_num;
  jobs_.sche = sche;
}

PgDb::~PgDb() {
  {
    std::unique_lock<std::mutex> lock(jobs_.mu);
    jobs_.stop = true;
  }
  jobs_.cv.notify_all();
  for (auto itr = workers_.begin(); itr != workers_.end(); itr++) {
    if (itr->thread_.joinable()) {
      itr->thread_.join();
    }
  }
}

PgDb::Worker::Worker(const std::string& cfg) : cfg_(cfg) {}

int32_t PgDb::Worker::Init(JobQueue& jobs) {
  jobs_ = &jobs;
  try {
    conn_ = std::make_unique<pqxx::connection>(cfg_);
    if (conn_->is_open()) {
      std::cout << "Connected to " << conn_->dbname() << std::endl;
    }
    pqxx::nontransaction tx(*conn_);
    tx.exec("SET statement_timeout = 3000");                     // 单条语句最多 3s
    tx.exec("SET lock_timeout = 2000");                          // 等锁最多 2s
    tx.exec("SET idle_in_transaction_session_timeout = 10000");  // 事务开着不干活最多 10s
  } catch (const std::exception& e) {
    std::cerr << "Connection failed: " << e.what() << std::endl;
    return 1;
  }
  thread_ = std::thread([this]() {
    for (;;) {
      DBJob job;
      {
        std::unique_lock<std::mutex> lock(jobs_->mu);
        jobs_->cv.wait(lock, [this] { return jobs_->stop || !jobs_->jobs.empty(); });
        if (jobs_->stop) {
          return;
        }
        job = std::move(jobs_->jobs.front());
        jobs_->jobs.pop_front();
      }
      int32_t rc = kDbError;
      try {
        rc = job.fn_(conn_.get());
      } catch (const std::exception& e) {
        std::cerr << "job threw: " << e.what() << std::endl;
      } catch (...) {
        std::cerr << "job threw unknown" << std::endl;
      }
      *job.rc_out = rc;
      jobs_->sche->PostWake(job.co_id_);
    }
  });
  return 0;
}

int32_t PgDb::Init() {
  workers_.reserve(worker_num_);
  for (int32_t i = 0; i < worker_num_; i++) {
    workers_.push_back(Worker(pg_cfg_));
  }
  for (auto itr = workers_.begin(); itr != workers_.end(); itr++) {
    if (itr->Init(jobs_) != 0) {
      return kDbError;
    }
  }
  return kDbOk;
}

int32_t PgDb::CoSubmit(std::function<int32_t(pqxx::connection*)> fn, int32_t co_id) {
  tinyco::Coroutine::Block();
  int32_t rc = kDbError;
  DBJob job{std::move(fn), co_id, &rc};
  {
    std::unique_lock<std::mutex> lock(jobs_.mu);
    jobs_.jobs.push_back(std::move(job));
  }
  jobs_.cv.notify_one();
  tinyco::Coroutine::Yield();
  return rc;
}

int32_t PgDb::Load(const std::string& table, int64_t key, std::string& data) {
  (void)table;
  (void)key;
  (void)data;
  return kDbError;
}

int32_t PgDb::Save(const std::string& table, int64_t key, const std::string& data) {
  (void)table;
  (void)key;
  (void)data;
  return kDbError;
}

}  // namespace tinydb
