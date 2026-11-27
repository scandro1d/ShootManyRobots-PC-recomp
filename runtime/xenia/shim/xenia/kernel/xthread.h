// SMR shim: stands in for Xenia's kernel thread objects inside the GPU/UI code.
//
// Xenia's GPU runs its command processor and frame limiter on XHostThreads. In this
// port those are plain host threads (xe::threading::Thread); nothing here touches
// guest state.
#pragma once

#include <cstdint>
#include <functional>
#include <memory>
#include <string>

#include "xenia/base/threading.h"
#include "xenia/xbox.h"

namespace xe {
namespace kernel {

class KernelState;

enum class X_KPROCESSOR_MODE : uint32_t { KernelMode = 0, UserMode = 1 };

template <typename T>
using object_ref = std::shared_ptr<T>;

class XThread {
 public:
  virtual ~XThread() = default;

  // True when the calling host thread is the one running `thread`.
  static bool IsInThread(XThread* thread) { return thread && current_ == thread; }

  threading::Thread* thread() const { return thread_.get(); }

 protected:
  static thread_local XThread* current_;
  std::unique_ptr<threading::Thread> thread_;
};

class XHostThread : public XThread {
 public:
  XHostThread(KernelState* kernel_state, uint32_t stack_size, uint32_t creation_flags,
              std::function<int()> host_fn, uint32_t guest_process = 0)
      : stack_size_(stack_size), host_fn_(std::move(host_fn)) {}
  ~XHostThread() override;

  void set_name(const std::string& name) { name_ = name; }
  void set_can_debugger_suspend(bool) {}

  X_STATUS Create();
  // Joins the thread (all callers pass an infinite timeout).
  X_STATUS Wait(uint32_t wait_reason, X_KPROCESSOR_MODE processor_mode, uint32_t alertable,
                uint64_t* timeout);

 private:
  uint32_t stack_size_;
  std::function<int()> host_fn_;
  std::string name_;
};

}  // namespace kernel
}  // namespace xe
