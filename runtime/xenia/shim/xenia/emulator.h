// SMR shim: only the GPU's window-title code reaches the Emulator (for the audio
// backend's name); this port has no Xenia audio system.
#pragma once

#include "xenia/apu/audio_system.h"

namespace xe {

class Emulator {
 public:
  apu::AudioSystem* audio_system() const { return nullptr; }
};

}  // namespace xe
