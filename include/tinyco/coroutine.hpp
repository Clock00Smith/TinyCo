#pragma once
#include <functional>
#include <cstdint>

namespace tinyco {
class Coroutine {
 public:
  Coroutine(std::function<void()> entry, int32_t stack_size = 65536);
  ~Coroutine();
  void Resume();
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

  void* stack_;
  void* caller_stack_;
  void* mapping_addr_;

  static void Entry(void* Coroutine) noexcept;
  static Coroutine *current_;
  static int32_t g_co_id_;

};
}  // namespace tinyco