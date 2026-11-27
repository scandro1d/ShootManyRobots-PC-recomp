// SMR shim: the executable module as seen by Xenia's GPU code (title id only).
#pragma once

#include <cstdint>

namespace xe {
namespace kernel {

class UserModule {
 public:
  uint32_t title_id() const { return 0x584111FB; } // Shoot Many Robots
};

}  // namespace kernel
}  // namespace xe
