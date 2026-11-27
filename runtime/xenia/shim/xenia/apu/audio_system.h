// SMR shim: placeholder for Xenia's AudioSystem (this port has its own audio).
#pragma once

#include <string>

namespace xe {
namespace apu {

class AudioSystem {
 public:
  std::string name() const { return "SMR"; }
};

}  // namespace apu
}  // namespace xe
