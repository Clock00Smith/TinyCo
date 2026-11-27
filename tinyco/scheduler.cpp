#include "tinyco/scheduler.hpp"
#include <unistd.h>
#include <algorithm>
#include <chrono>
#include <iostream>
#include <string>

namespace tinyco {
int32_t Scheduler::g_timer_id_ = 0;
int32_t Scheduler::g_co_id_ = 0;

Scheduler::Scheduler() : owner_(std::this_thread::get_id()) {}

Scheduler::~Scheduler() {
  for (auto& coroutine : coroutines_) {
    coroutine.second->SetState(Coroutine::State::Finished);
    coroutine.second->Detach();
  }
  coroutines_.clear();
  while (!timers_.empty()) {
    timers_.pop();
  }
}

int32_t Scheduler::RunOnce() {
  if (std::this_thread::get_id() != owner_) {
    throw std::logic_error("scheduler can only be run by the owner thread");
  }
  if (running_) {
    throw std::logic_error("scheduler is already running");
  }
  running_ = true;
  const auto tick_begin = std::chrono::steady_clock::now();

  int32_t lord_num = 0;
  std::vector<int32_t> finished;

  WakeAll();

  auto run_one = [&](Coroutine* coroutine) {
    lord_num++;
    coroutine->Resume();
    if (coroutine->GetState() == Coroutine::State::Waiting && coroutine->TimerId() == -1) {
      coroutine->timer_id_ = g_timer_id_++;
      timers_.push(Timer{coroutine->GetDeadLine(), coroutine->GetCoId(), coroutine->timer_id_});
    }
  };

  auto collect = [&](int32_t coid) {
    if (std::find(finished.begin(), finished.end(), coid) == finished.end()) {
      finished.push_back(coid);
    }
  };

  for (auto co_itr = coroutines_.begin(); co_itr != coroutines_.end(); co_itr++) {
    auto& coroutine = co_itr->second;
    const auto state = coroutine->GetState();
    if (state == Coroutine::State::Ready || state == Coroutine::State::Suspended) {
      run_one(coroutine.get());
    }
    if (coroutine->GetState() == Coroutine::State::Finished) {
      if (coroutine->Result() < 0) {
        std::cout << "co err: " << coroutine->Result() << std::endl;
      }
      coroutine->Detach();
      collect(co_itr->first);
    }
  }

  const auto now = std::chrono::steady_clock::now();

  while (!timers_.empty() && timers_.top().deadline <= now) {
    const Timer timer = timers_.top();
    timers_.pop();
    auto it = coroutines_.find(timer.task_id);
    if (it == coroutines_.end()) {
      continue;
    }
    if (it->second->TimerId() != timer.timer_id) {
      continue;
    }
    it->second->timer_id_ = -1;
    it->second->SetState(Coroutine::State::Suspended);
    run_one(it->second.get());
    if (it->second->GetState() == Coroutine::State::Finished) {
      it->second->Detach();
      collect(it->first);
    }
  }

  for (auto co_id : finished) {
    coroutines_.erase(co_id);
  }
  finished.clear();

  const auto tick_end = std::chrono::steady_clock::now();
  last_tick_us_ = std::chrono::duration_cast<std::chrono::microseconds>(tick_end - tick_begin).count();
  if (last_tick_us_ > max_tick_us_) {
    max_tick_us_ = last_tick_us_;
  }

  running_ = false;  // 可以搞个guard？
  return lord_num;
}

void Scheduler::Run() {
  if (std::this_thread::get_id() != owner_) {
    throw std::logic_error("scheduler can only be run by the owner thread");
  }
  try {
    while (!coroutines_.empty()) {
      if (RunOnce() == 0) {
        ::usleep(1000);
      }
    }
  } catch (...) {
    throw;
  }
}

int32_t Scheduler::Add(std::unique_ptr<Coroutine> coroutine) {
  if (coroutine->scheduler_ != nullptr) {
    throw std::logic_error("coroutine already added");
  }
  if (std::this_thread::get_id() != owner_) {
    throw std::logic_error("coroutine not owned by this thread");
  }
  if (coroutine->GetOwner() != owner_) {
    throw std::logic_error("coroutine not owned by this thread");
  }
  if (coroutine->GetState() != Coroutine::State::Ready) {
    throw std::logic_error("coroutine not ready");
  }
  coroutine->scheduler_ = this;
  coroutine->co_id_ = g_co_id_++;
  auto coid = coroutine->GetCoId();
  coroutines_[coroutine->GetCoId()] = std::move(coroutine);
  return coid;
}

int32_t Scheduler::Cancel(int32_t coid) {
  auto itr = coroutines_.find(coid);
  if (itr == coroutines_.end()) {
    return -1;
  }
  Coroutine* co = itr->second.get();
  switch (co->GetState()) {
    case Coroutine::State::Ready:
      co->SetCancelled();
      co->SetState(Coroutine::State::Finished);
      break;
    case Coroutine::State::Waiting:
      co->timer_id_ = -1;
      co->SetState(Coroutine::State::Suspended);
      co->SetCancelled();
      co->Resume();
      break;
    case Coroutine::State::Suspended:
      co->SetCancelled();
      co->Resume();
      break;
    case Coroutine::State::Running:
      co->SetCancelled();
      break;
    case Coroutine::State::Finished:
      return -1;
  }
  return 0;
}

void Scheduler::WakeAll() {
  {
    std::unique_lock<std::mutex> lock(wake_mu_);
    std::swap(wake_list_, wake_buff_);
  }
  for (auto coid : wake_buff_) {
    Wake(coid);
  }
  wake_buff_.clear();
}

void Scheduler::Wake(int32_t coid) {
  auto itr = coroutines_.find(coid);
  if (itr == coroutines_.end()) {
    return;
  }
  itr->second->Wake();
}
void Scheduler::PostWake(int32_t coid) {
  std::unique_lock<std::mutex> lock(wake_mu_);
  wake_list_.emplace_back(coid);
}

Coroutine::State Scheduler::Status(int32_t coid) {
  auto itr = coroutines_.find(coid);
  if (itr == coroutines_.end()) {
    return Coroutine::State::Finished;
  }
  return itr->second->GetState();
}

bool Scheduler::IsRunning() const { return running_; }
}  // namespace tinyco
