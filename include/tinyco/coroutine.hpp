#pragma once
#include <cstdint>
#include <exception>
#include <functional>
#include <string>
#include <thread>
#include "cocontext.hpp"

namespace tinyco {
class Scheduler;
class CoCancel : public std::exception {
 private:
  std::string message;

 public:
  explicit CoCancel(const std::string& msg) : message(msg) {}

  const char* what() const noexcept override { return message.c_str(); }
};
class Coroutine {
 public:
  Coroutine(std::function<void()> entry, size_t stack_size = 65536);
  ~Coroutine();
  Coroutine(const Coroutine& other) = delete;
  Coroutine& operator=(const Coroutine& other) = delete;

  static std::unique_ptr<Coroutine> Create(std::function<void()> entry, size_t stack_size = 65536);
  void Resume();
  void Cancel();
  void Wake();
  static void Yield();
  static Coroutine* Current();
  static void SleepFor(std::chrono::milliseconds duration);
  static void Block();
  size_t StackSize() const;
  bool HasFinished() const;
  enum class State {
    Ready, // 新建的
    Running, // 在跑的
    Suspended, // 主动yield挂起
    Finished, // 跑完了
    Waiting, // wait计时器
    Blocked, // io block或者别的，反正等待wake拉起来
  };
  State GetState() const;
  void SetState(State state);
  void Detach() { scheduler_ = nullptr; }
  void SetCancelled();
  int32_t GetCoId() const;
  int32_t TimerId() const { return timer_id_; }
  std::thread::id GetOwner() const { return owner_; }

  Scheduler* scheduler_{nullptr};
  std::chrono::steady_clock::time_point GetDeadLine() const { return sleep_until_; }
  int32_t Result() const { return result_; }

  int32_t timer_id_{-1};
  int32_t co_id_{-1};

 private:
  std::function<void()> entry_;
  State state_;

  bool cancel_requested_{false};
  CoContext* ctx_;
  // 0 succ, <0 exception, 1 cancelled
  int32_t result_{0};

  std::thread::id owner_;

  std::chrono::steady_clock::time_point sleep_until_;
  static void Entry(void* Coroutine) noexcept;
  static thread_local Coroutine* current_;
};
}  // namespace tinyco