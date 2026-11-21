#include "tinyco/coroutine.hpp"
#include <sys/mman.h>
#include <sys/syscall.h>
#include <unistd.h>
#include <cstdint>
#include <cstdlib>
#include <cstring>
#include <iostream>
#include <limits>
#include <utility>
#include "tinyco/scheduler.hpp"
extern "C" void swap_context(void** from, void** to) asm("swap_context");
extern "C" void trampoline() asm("trampoline");
// 保存下现场到from，然后load一下之前的到to，把retptr塞上，然后ret
// from 在rdi, to在rsi

asm(R"(
.text
swap_context: 
# 存一下现在的现场
subq $8, %rsp # 跳一下，这个地方call压了个返回地址
fnstcw 4(%rsp) # 存一下ctrlword
stmxcsr (%rsp) # 存一下mxcsr
pushq %r15 # 几个caller save
pushq %r14
pushq %r13
pushq %r12
pushq %rbp
pushq %rbx

movq %rsp, (%rdi) # 把栈指针rsp存到from
movq (%rsi), %rsp # 把to存起来的那个拉出来到rsp

# 把to里面的东西读出来
# 和存的时候反过来
popq %rbx
popq %rbp
popq %r12
popq %r13
popq %r14
popq %r15
ldmxcsr (%rsp) # 恢复mxcsr
fldcw 4(%rsp) # 恢复ctrlword
addq $8, %rsp
# 这里有个call压的返回地址
ret)");

asm(R"(
.text
trampoline:
movq %r12, %rdi
call *%r13

)");
namespace tinyco {
/* low
0               64
+----------------+
| rbx            |
| rbp            |
| r12            |
| r13            |
| r14            |
| r15            |
| rsp            |
| rip            |
| mscsr| x87     |
+----------------+
high
实际上是反过来的从高到低
*/
struct Context {
  uint64_t rbx;
  uint64_t rbp;
  uint64_t r12;
  uint64_t r13;
  uint64_t r14;
  uint64_t r15;
  uint32_t mxcsr;
  uint16_t x87;
  uint16_t padding;
  uint64_t return_adress;
};
thread_local Coroutine* Coroutine::current_ = nullptr;
// int32_t Coroutine::g_co_id_ = 0;

Coroutine* Coroutine::Current() { return current_; }
Coroutine::Coroutine(std::function<void()> entry, size_t stack_size)
    : entry_(std::move(entry)), owner_(std::this_thread::get_id()) {
  if (!entry_) {
    throw std::invalid_argument("entry is null");
  }
  if (stack_size < 65536) {
    throw std::invalid_argument("stack size too small");
  }
  ctx_ = new CoContext();
  const long page_size_result = ::sysconf(_SC_PAGESIZE);
  const size_t page_size = page_size_result == -1 ? 4096 : page_size_result;
  const size_t max_size = std::numeric_limits<size_t>::max();
  if (stack_size > max_size - (page_size - 1)) {
    throw std::length_error("coroutine stack size overflows");
  }
  ctx_->stack_size_ = (stack_size + page_size - 1) / page_size * page_size;
  ctx_->map_size_ = ctx_->stack_size_ + page_size;
  if (ctx_->stack_size_ > max_size - page_size) {
    throw std::length_error("coroutine stack size overflows");
  }
  ctx_->mapping_addr_ = ::mmap(nullptr, ctx_->map_size_, PROT_READ | PROT_WRITE, MAP_PRIVATE | MAP_ANONYMOUS, -1, 0);
  if (ctx_->mapping_addr_ == MAP_FAILED) {
    throw std::bad_alloc();
  }
  auto res = ::mprotect(ctx_->mapping_addr_, page_size, PROT_NONE);
  if (res == -1) {
    ::munmap(ctx_->mapping_addr_, ctx_->map_size_);
    throw std::system_error(EACCES, std::system_category());
  }
  auto tmp_mapping_addr_ = reinterpret_cast<uint8_t*>(ctx_->mapping_addr_);
  auto top = tmp_mapping_addr_ + ctx_->map_size_;  // 翻过来
  tinyco::Context context{};
  __asm__ volatile("stmxcsr %0" : "=m"(context.mxcsr));
  __asm__ volatile("fnstcw %0" : "=m"(context.x87));
  context.r12 = reinterpret_cast<uint64_t>(this);
  context.r13 = reinterpret_cast<uint64_t>(&Coroutine::Entry);
  context.return_adress = reinterpret_cast<uint64_t>(&trampoline);
  ctx_->stack_ = reinterpret_cast<void*>(top - sizeof(context));  // 栈顶,塞进去context
  std::memcpy(ctx_->stack_, &context, sizeof(context));

  state_ = State::Ready;
  scheduler_ = nullptr;
}

void Coroutine::Resume() {
  if (std::this_thread::get_id() != owner_) {
    throw std::logic_error("cross-thread resume");
  }
  if (state_ == State::Ready || state_ == State::Suspended) {
    state_ = State::Running;
    auto prev = current_;
    current_ = this;
    swap_context(&ctx_->caller_stack_, &ctx_->stack_);
    current_ = prev;
  } else {
    throw std::logic_error("resume not runable");
  }
}
void Coroutine::Entry(void* co) noexcept {
  Coroutine* self = reinterpret_cast<Coroutine*>(co);
  try {
    self->entry_();
  } catch (const CoCancel& co_cancel) {
    self->cancel_requested_ = false;
    self->result_ = 1;
  } catch (...) {
    self->result_ = -1;
  }

  self->entry_ = nullptr;
  self->state_ = State::Finished;

  swap_context(&self->ctx_->stack_, &self->ctx_->caller_stack_);
  std::terminate();
}

void Coroutine::Yield() {
  Coroutine* cur_ = current_;
  if (cur_ == nullptr) {
    throw std::logic_error("yield not in coroutine");
  }
  if (current_->state_ == State::Running) {
    current_->state_ = State::Suspended;
  }
  swap_context(&cur_->ctx_->stack_, &cur_->ctx_->caller_stack_);
  if (cur_->cancel_requested_) {
    cur_->state_ = Coroutine::State::Finished;
    throw CoCancel("co cancelled");
  }
}

bool Coroutine::HasFinished() const { return state_ == State::Finished; }

Coroutine::~Coroutine() {
  if (owner_ != std::this_thread::get_id() || state_ == State::Running || state_ == State::Suspended ||
      state_ == State::Waiting) {
    std::terminate();
  }
  if (scheduler_ == nullptr) {
    delete ctx_;
  }
}

size_t Coroutine::StackSize() const { return ctx_->stack_size_; }
Coroutine::State Coroutine::GetState() const { return state_; }
void Coroutine::SetState(State state) { state_ = state; }
int32_t Coroutine::GetCoId() const { return co_id_; }
// 这个感觉可以去掉，不带scheduler的cancel好像没必要
void Coroutine::Cancel() {
  if (owner_ != std::this_thread::get_id()) {
    throw std::logic_error("cross-thread cancel");
  }
  switch (state_) {
    case State::Ready:
      entry_ = nullptr;
      state_ = State::Finished;
      // if (this->scheduler_ != nullptr) {
      //   this->scheduler_->Cancel(this->co_id_);
      // }
      break;
    case State::Suspended:
      cancel_requested_ = true;
      // if (this->scheduler_ != nullptr) {
      //   this->scheduler_->Cancel(this->co_id_);
      // } else {
      Resume();
      // }
      break;
    case State::Running:
      cancel_requested_ = true;
      break;
    case State::Waiting:
      cancel_requested_ = true;
      // if (this->scheduler_ != nullptr) {
      //   this->scheduler_->Cancel(this->co_id_);
      // } else {
      Resume();
      // }
      break;
    case State::Finished:
      break;
    default:
      break;
  }
}
void Coroutine::SleepFor(std::chrono::milliseconds duration) {
  if (current_ == nullptr) {
    throw std::logic_error("sleep not in coroutine");
  }
  if (current_->scheduler_ == nullptr) {
    throw std::logic_error("sleep not in scheduler");
  }
  if (!current_->scheduler_->IsRunning()) {
    throw std::logic_error("sleep not in running scheduler");
  }
  if (duration < std::chrono::milliseconds::zero()) {
    throw std::invalid_argument("duration is negative");
  }
  if (duration == std::chrono::milliseconds::zero()) {
    return;
  }
  auto deadline = std::chrono::steady_clock::now() + duration;
  current_->state_ = State::Waiting;
  current_->sleep_until_ = deadline;
  Yield();
}

std::unique_ptr<Coroutine> Coroutine::Create(std::function<void()> entry, size_t stack_size) {
  return std::make_unique<Coroutine>(std::move(entry), stack_size);
}

void Coroutine::SetCancelled() { cancel_requested_ = true; }
}  // namespace tinyco
