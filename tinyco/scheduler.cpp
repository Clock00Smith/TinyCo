#include "tinyco/scheduler.hpp"
#include <unistd.h>
#include <algorithm>
#include <iostream>
#include <string>

namespace tinyco {
Scheduler::Scheduler() : coroutines_(), timers_(), cancelled_tasks_(), owner_(std::this_thread::get_id()) {}
Scheduler::~Scheduler() {
  for (auto& coroutine : coroutines_) {
    coroutine->Detach();
  }
  while (!timers_.empty()) {
    auto top = timers_.top();
    timers_.pop();
    top.coroutine->Detach();
  }
}
void Scheduler::RunOnce() {
  if (std::this_thread::get_id() != owner_) {
    throw std::logic_error("scheduler can only be run by the owner thread");
  }
  if (running_) {
    throw std::logic_error("scheduler is already running");
  }
  running_ = true;
  try {
    size_t count = coroutines_.size();
    for (size_t i = 0; i < count; i++) {
      auto coroutine = coroutines_.front();
      coroutines_.pop_front();
      if (coroutine->GetState() == Coroutine::State::Ready || coroutine->GetState() == Coroutine::State::Suspended) {
        try {
          coroutine->Resume();
        } catch (...) {
          if (coroutine->GetState() == Coroutine::State::Finished) {
            coroutine->Detach();
          }
          throw;
        }
        if (coroutine->GetState() == Coroutine::State::Finished) {
          coroutine->Detach();
        }
        if (coroutine->GetState() == Coroutine::State::Waiting) {
          timers_.push(Timer{coroutine, coroutine->GetDeadLine(), coroutine->GetCoId()});
        }
        if (coroutine->GetState() == Coroutine::State::Suspended) {
          coroutines_.push_back(coroutine);
        }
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
          timer.coroutine->SetState(Coroutine::State::Suspended);
          coroutines_.push_back(timer.coroutine);
        }
      }
    }
  } catch (...) {
    running_ = false;
    throw;
  }
  running_ = false;
}
void Scheduler::Run() {
  if (std::this_thread::get_id() != owner_) {
    throw std::logic_error("scheduler can only be run by the owner thread");
  }
  if (running_) {
    throw std::logic_error("scheduler is already running");
  }
  running_ = true;
  try {
    while (!coroutines_.empty() || !timers_.empty()) {
      if (!coroutines_.empty()) {
        auto coroutine = coroutines_.front();
        coroutines_.pop_front();
        if (coroutine->GetState() == Coroutine::State::Ready || coroutine->GetState() == Coroutine::State::Suspended) {
          try {
            coroutine->Resume();
          } catch (...) {
            if (coroutine->GetState() == Coroutine::State::Finished) {
              coroutine->Detach();
            }
            throw;
          }
          if (coroutine->GetState() == Coroutine::State::Finished) {
            coroutine->Detach();
          }
          if (coroutine->GetState() == Coroutine::State::Waiting) {
            timers_.push(Timer{coroutine, coroutine->GetDeadLine(), coroutine->GetCoId()});
          }
          if (coroutine->GetState() == Coroutine::State::Suspended) {
            coroutines_.push_back(coroutine);
          }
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
            timer.coroutine->SetState(Coroutine::State::Suspended);
            coroutines_.push_back(timer.coroutine);
          } else {
            if (coroutines_.empty()) {
              usleep(1000);
            }
          }
        }
      }
    }
  } catch (...) {
    running_ = false;
    throw;
  }
  running_ = false;
}
void Scheduler::Add(Coroutine& coroutine) {
  if (coroutine.scheduler_ != nullptr) {
    throw std::logic_error("coroutine already added");
  }
  if (std::this_thread::get_id() != owner_) {
    throw std::logic_error("coroutine not owned by this thread");
  }
  if (coroutine.GetOwner() != owner_) {
    throw std::logic_error("coroutine not owned by this thread");
  }
  if (coroutine.GetState() != Coroutine::State::Ready) {
    throw std::logic_error("coroutine not ready");
  }
  coroutine.scheduler_ = this;
  coroutines_.push_back(&coroutine);
}
void Scheduler::Cancel(Coroutine& coroutine) {
  if (coroutine.scheduler_ != this) {
    throw std::logic_error("coroutine not added to this scheduler");
  }
  if (coroutine.GetState() == Coroutine::State::Waiting) {
    cancelled_tasks_[coroutine.GetCoId()] = true;
    coroutine.SetState(Coroutine::State::Suspended);
  } else {
    auto last = std::remove(coroutines_.begin(), coroutines_.end(), &coroutine);
    coroutines_.erase(last, coroutines_.end());
  }
}

bool Scheduler::IsRunning() const { return running_; }
}  // namespace tinyco