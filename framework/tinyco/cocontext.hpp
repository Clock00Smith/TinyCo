#pragma once
#include <string>
#include <sys/mman.h>
#include "stack_pool.hpp"
namespace tinyco {
class CoContext {
 public:
  CoContext() {}
  ~CoContext() {
    StackPool::GetInstance().Release(costack_);
  }

 public:
  void *stack_;
  void *caller_stack_;
  void *mapping_addr_;

  size_t stack_size_;
  size_t map_size_;
  CoStack *costack_{nullptr};
};
}  // namespace tinyco