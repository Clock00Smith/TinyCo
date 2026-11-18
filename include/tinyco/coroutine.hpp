#pragma once
#include <cstdint>
#include <exception>
#include <functional>
#include <string>
#include <thread>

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

  static Coroutine* Create(std::function<void()> entry, size_t stack_size = 65536);
  void Resume();
  void Cancel();
  static void Yield();
  static Coroutine* Current();
  static void SleepFor(std::chrono::milliseconds duration);
  size_t StackSize() const;
  bool HasFinished() const;
  enum class State {
    Ready,
    Running,
    Suspended,
    Finished,
    Waiting,
  };
  State GetState() const;
  void SetState(State state);
  void Detach() {scheduler_ = nullptr;}
  int32_t GetCoId() const;
  std::thread::id GetOwner() const { return owner_; }

  Scheduler* scheduler_{nullptr};
  std::chrono::steady_clock::time_point GetDeadLine() const { return sleep_until_; }

 private:
  std::function<void()> entry_;
  State state_;

  size_t stack_size_;
  size_t map_size_;
  int32_t co_id_;
  bool cancel_requested_{false};

  void* stack_;
  void* caller_stack_;
  void* mapping_addr_;
  std::thread::id owner_;

  std::exception_ptr exception_;
  std::chrono::steady_clock::time_point sleep_until_;
  static void Entry(void* Coroutine) noexcept;
  static thread_local Coroutine* current_;
  static int32_t g_co_id_;
};
}  // namespace tinyco