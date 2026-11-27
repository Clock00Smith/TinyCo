#pragma once
#include <cstddef>
#include <vector>

namespace tinyco {
struct CoStack {
  void* mapping_addr_;
  void* stack_;  // 可用区低端（mapping + 一个 guard page）
  size_t map_size_;
  size_t stack_size_;
};

class StackPool {
 public:
  static constexpr size_t kPooledStackSize = 65536;
  static constexpr size_t kMaxCapacity = 256;

  static StackPool& GetInstance();
  ~StackPool();

  CoStack* Acquire(size_t stack_size);
  void Release(CoStack* stack);

  // cap = 0 关闭；> 0 时把容量设为 cap 并预热 cap 个栈。
  void SetCapacityAndPrepare(size_t cap);

  void DrainAll();

  size_t Cached() const { return free_stacks_.size(); }
  size_t CachedBytes() const;

 private:
  StackPool() = default;
  StackPool(const StackPool&) = delete;
  StackPool& operator=(const StackPool&) = delete;

  CoStack* CreateCoStack(size_t stack_size);
  void Destroy(CoStack* stack);

  size_t cap_{0};
  std::vector<CoStack*> free_stacks_;
};
}  // namespace tinyco
