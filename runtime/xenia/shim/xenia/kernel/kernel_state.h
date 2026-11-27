// SMR shim: the slice of Xenia's KernelState that its GPU backend uses.
//
// The real KernelState is Xenia's whole HLE kernel; this port has its own kernel, so
// the GPU only gets what it asks for: title state, XConfig display resolution, and
// delivery of GPU interrupts to the title (implemented by the runtime).
#pragma once

#include <cstdint>

#include "xenia/kernel/user_module.h"
#include "xenia/kernel/xconfig.h"
#include "xenia/kernel/xthread.h"

namespace xe {
class Emulator;
class Memory;
namespace cpu {
class Processor;
}

namespace kernel {

// Minimal XConfig reader: the GPU only asks for the composite screen size.
class ShimXConfig {
 public:
  template <typename T>
  T ReadSetting(X_CONFIG_CATEGORY category, uint16_t setting_id) const {
    return T(ReadSettingRaw(category, setting_id));
  }
  uint32_t ReadSettingRaw(X_CONFIG_CATEGORY category, uint16_t setting_id) const;
};

class KernelState {
 public:
  KernelState(Memory* memory, cpu::Processor* processor, Emulator* emulator)
      : memory_(memory), processor_(processor), emulator_(emulator) {}
  virtual ~KernelState() = default;

  Memory* memory() const { return memory_; }
  cpu::Processor* processor() const { return processor_; }
  Emulator* emulator() const { return emulator_; }
  ShimXConfig* xconfig() { return &xconfig_; }

  bool is_title_open() const { return true; }
  uint32_t GetIdleProcess() const { return 0; }
  object_ref<UserModule> GetExecutableModule() const { return executable_module_; }

  // Runs the title's graphics interrupt callback (VdSetGraphicsInterruptCallback).
  // Implemented by the runtime: it queues the interrupt to its guest interrupt thread.
  void EmulateCPInterruptDPC(uint32_t interrupt_callback, uint32_t interrupt_callback_data,
                             uint32_t source, uint32_t cpu);

 private:
  Memory* memory_;
  cpu::Processor* processor_;
  Emulator* emulator_;
  ShimXConfig xconfig_;
  object_ref<UserModule> executable_module_ = std::make_shared<UserModule>();
};

}  // namespace kernel
}  // namespace xe
