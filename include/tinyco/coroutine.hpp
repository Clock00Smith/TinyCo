#pragma once
#include <cstdint>
#include <exception>
#include <functional>
#include <thread>
#include <string>

namespace tinyco {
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
  void Resume();
  void Cancel();
  static void Yield();
  static Coroutine* Current();
  int32_t StackSize() const;
  bool HasFinished() const;
  enum class State {
    Ready,
    Running,
    Suspended,
    Finished,
  };
  State GetState() const;

 private:
  std::function<void()> entry_;
  State state_;

  int32_t stack_size_;
  int32_t map_size_;
  int32_t co_id_;
  bool cancel_requested_{false};

  void* stack_;
  void* caller_stack_;
  void* mapping_addr_;
  std::thread::id owner_;

  std::exception_ptr exception_;

  static void Entry(void* Coroutine) noexcept;
  static thread_local Coroutine* current_;
  static int32_t g_co_id_;
};
}  // namespace tinyco