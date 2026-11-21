#include "tinyco/scheduler.hpp"
#include <unistd.h>
#include <algorithm>
#include <iostream>
#include <string>

namespace tinyco {
int32_t Scheduler::g_timer_id_ = 0;
int32_t Scheduler::g_co_id_ = 0;
Scheduler::Scheduler() : coroutines_(), timers_(), cancelled_tasks_(), owner_(std::this_thread::get_id()) {}
Scheduler::~Scheduler() {
  for (auto& coroutine : coroutines_) {
    coroutine.second->Detach();
  }
  while (!timers_.empty()) {
    auto top = timers_.top();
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
  int32_t lord_num = 0;
  std::vector<int32_t> finished;
  for (auto co_itr = coroutines_.begin(); co_itr != coroutines_.end(); co_itr++) {
    auto& coroutine = co_itr->second;
    if (coroutine->GetState() == Coroutine::State::Ready || coroutine->GetState() == Coroutine::State::Suspended) {
      lord_num++;
      coroutine->Resume();
      if (coroutine->GetState() == Coroutine::State::Waiting) {
        if (coroutine->TimerId() == -1) {
          coroutine->timer_id_ = g_timer_id_++;
          timers_.push(Timer{coroutine->GetDeadLine(), coroutine->GetCoId(), coroutine->timer_id_});
        }
      }
    }
    if (coroutine->GetState() == Coroutine::State::Finished) {
      if (coroutine->Result() < 0) {
        std::cout << "co err: " << coroutine->Result() << std::endl;
      }
      coroutine->Detach();
      finished.emplace_back(co_itr->first);
    }
  }

  if (!timers_.empty()) {
    auto timer = timers_.top();
    auto itr = cancelled_tasks_.find(timer.task_id);
    // top is cancelled
    if (itr != cancelled_tasks_.end()) {
      timers_.pop();
    } else {
      if (timers_.top().deadline <= std::chrono::steady_clock::now()) {
        timers_.pop();
        auto& co = coroutines_[timer.task_id];
        co->SetState(Coroutine::State::Suspended);
        co->timer_id_ = -1;
        lord_num++;
      }
    }
  }
  for (auto co_id : finished) {
    coroutines_.erase(co_id);
  }
  finished.clear();
  running_ = false;  // 可以搞个guard？
  return lord_num;
}

void Scheduler::Run() {
  if (std::this_thread::get_id() != owner_) {
    throw std::logic_error("scheduler can only be run by the owner thread");
  }
  try {
    while (!coroutines_.empty() || !timers_.empty()) {
      RunOnce();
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
  auto& co = itr->second;
  if (co->GetState() == Coroutine::State::Waiting) {
    co->SetState(Coroutine::State::Suspended);
    co->SetCancelled();
    cancelled_tasks_[coid] = true;
    co->Resume();
  } else if (co->GetState() == Coroutine::State::Finished) {
    return -1;
  } else {
    coroutines_.erase(coid);
  }
  return 0;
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
