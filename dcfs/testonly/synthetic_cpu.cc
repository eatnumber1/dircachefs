// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
#include "dcfs/testonly/synthetic_cpu.h"

#include <cpuid.h>

#include <array>
#include <cstddef>
#include <cstdint>
#include <string>

#include "absl/strings/str_format.h"

namespace dcfs {

std::string SyntheticCpu() {
  constexpr uint32_t kFirstBrandLeaf = 0x80000002;
  constexpr uint32_t kBrandLeaves = 3;
  constexpr uint32_t kFeatureLeaf = 7;
  constexpr size_t kRegisters = 4;
  uint32_t a = 0;
  uint32_t b = 0;
  uint32_t c = 0;
  uint32_t d = 0;
  std::string brand;
  for (uint32_t leaf = 0; leaf < kBrandLeaves; ++leaf) {
    __get_cpuid(kFirstBrandLeaf + leaf, &a, &b, &c, &d);
    std::array<uint32_t, kRegisters> registers = {a, b, c, d};
    brand.append(reinterpret_cast<const char *>(registers.data()),
                 sizeof(registers));
  }
  brand.resize(brand.find('\0'));
  __get_cpuid(1, &a, &b, &c, &d);
  std::string leaf1 = absl::StrFormat("%x,%x,%x", a, c, d);
  __get_cpuid_count(kFeatureLeaf, 0, &a, &b, &c, &d);
  return absl::StrFormat("%s leaf1=%s leaf7=%x,%x,%x", brand, leaf1, b, c, d);
}

}  // namespace dcfs
