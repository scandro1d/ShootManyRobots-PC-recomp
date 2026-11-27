// SMR shim implementations (host threads, XConfig answers).
// KernelState::EmulateCPInterruptDPC is implemented by the runtime (gpu/xenia_bridge.cpp).
#include "xenia/kernel/kernel_state.h"
#include "xenia/kernel/xthread.h"
#include "xenia/hid/input_system.h"

#include <windows.h>
#include <Xinput.h>
#pragma comment(lib, "xinput.lib")

namespace xe {
namespace kernel {

thread_local XThread* XThread::current_ = nullptr;

XHostThread::~XHostThread() {
  if (thread_) {
    threading::Wait(thread_.get(), false);
  }
}

X_STATUS XHostThread::Create() {
  threading::Thread::CreationParameters params;
  params.stack_size = stack_size_ ? std::max<size_t>(stack_size_, 1024 * 1024) : 1024 * 1024;
  thread_ = threading::Thread::Create(params, [this]() {
    current_ = this;
    if (!name_.empty()) {
      threading::set_name(name_);
    }
    host_fn_();
  });
  return thread_ ? X_STATUS_SUCCESS : X_STATUS_UNSUCCESSFUL;
}

X_STATUS XHostThread::Wait(uint32_t, X_KPROCESSOR_MODE, uint32_t, uint64_t*) {
  if (thread_) {
    threading::Wait(thread_.get(), false);
  }
  return X_STATUS_SUCCESS;
}

uint32_t ShimXConfig::ReadSettingRaw(X_CONFIG_CATEGORY category, uint16_t setting_id) const {
  // The console's 720p output; Xenia scales its render targets on top of this.
  if (category == XCONFIG_USER_CATEGORY && setting_id == XCONFIG_USER_AV_COMPOSITE_SCREENSZ) {
    return (1280u << 16) | 720u;
  }
  return 0;
}

}  // namespace kernel
}  // namespace xe

namespace xe {
namespace hid {

X_RESULT InputSystem::GetCapabilities(uint32_t user_index, uint32_t, X_INPUT_CAPABILITIES* out) {
  XINPUT_CAPABILITIES caps{};
  if (user_index >= 4 || XInputGetCapabilities(user_index, XINPUT_FLAG_GAMEPAD, &caps) != ERROR_SUCCESS) {
    return X_ERROR_DEVICE_NOT_CONNECTED;
  }
  *out = {};
  out->type = caps.Type;
  out->sub_type = caps.SubType;
  out->flags = caps.Flags;
  out->gamepad.buttons = caps.Gamepad.wButtons;
  out->vibration.left_motor_speed = caps.Vibration.wLeftMotorSpeed;
  out->vibration.right_motor_speed = caps.Vibration.wRightMotorSpeed;
  return X_ERROR_SUCCESS;
}

X_RESULT InputSystem::GetState(uint32_t user_index, uint32_t, X_INPUT_STATE* out) {
  XINPUT_STATE st{};
  if (user_index >= 4 || XInputGetState(user_index, &st) != ERROR_SUCCESS) {
    return X_ERROR_DEVICE_NOT_CONNECTED;
  }
  out->packet_number = st.dwPacketNumber;
  out->gamepad.buttons = st.Gamepad.wButtons;
  out->gamepad.left_trigger = st.Gamepad.bLeftTrigger;
  out->gamepad.right_trigger = st.Gamepad.bRightTrigger;
  out->gamepad.thumb_lx = st.Gamepad.sThumbLX;
  out->gamepad.thumb_ly = st.Gamepad.sThumbLY;
  out->gamepad.thumb_rx = st.Gamepad.sThumbRX;
  out->gamepad.thumb_ry = st.Gamepad.sThumbRY;
  return X_ERROR_SUCCESS;
}

}  // namespace hid
}  // namespace xe

// Xenia persists its settings file after a GPU device loss; this port does not use
// Xenia's config file, so there is nothing to save.
namespace config {
void SaveConfig() {}
}  // namespace config
