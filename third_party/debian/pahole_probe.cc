// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
// An object with DWARF for a struct, which host_tools_test gives pahole.
#include <cstdint>

namespace dcfs::debian {
namespace {

// The members differ in size, so the struct has padding for pahole to show.
struct ProbeStruct {
  char a;
  int64_t b;
  int16_t c;
};

// Kept in the object so the compiler keeps the struct's debug information.
[[gnu::used]] constexpr ProbeStruct kProbe{};

}  // namespace
}  // namespace dcfs::debian
