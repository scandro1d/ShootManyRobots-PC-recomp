// SMR shim: lets Xenia's ImGui overlay (the settings menu) read controllers through XInput
// for navigation. The game itself reads input through the runtime's XAM layer.
#pragma once

#include <cstdint>

#include "xenia/hid/input.h"
#include "xenia/xbox.h"

namespace xe {
namespace hid {

class InputSystem {
 public:
  X_RESULT GetCapabilities(uint32_t user_index, uint32_t flags, X_INPUT_CAPABILITIES* out);
  X_RESULT GetState(uint32_t user_index, uint32_t flags, X_INPUT_STATE* out);
};

}  // namespace hid
}  // namespace xe
