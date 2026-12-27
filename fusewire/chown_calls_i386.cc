// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
#include <cstdint>
#include <limits>
#include <span>

#include "fusewire/chown_calls.h"

#ifdef __x86_64__
#include <asm/unistd_32.h>
#endif

namespace dcfs {

std::span<const ChownCall> I386ChownCalls() {
#ifdef __x86_64__
  // The calls of 16-bit ids, which the kernel widens, and those of 32-bit ones.
  constexpr uint32_t kSameId16 = std::numeric_limits<uint16_t>::max();
  constexpr uint32_t kSameId = std::numeric_limits<uint32_t>::max();
  static constexpr ChownCall kCalls[] = {
      {.number = __NR_chown, .owner_argument = 1, .same_id = kSameId16},
      {.number = __NR_lchown, .owner_argument = 1, .same_id = kSameId16},
      {.number = __NR_fchown, .owner_argument = 1, .same_id = kSameId16},
      {.number = __NR_chown32, .owner_argument = 1, .same_id = kSameId},
      {.number = __NR_lchown32, .owner_argument = 1, .same_id = kSameId},
      {.number = __NR_fchown32, .owner_argument = 1, .same_id = kSameId},
      {.number = __NR_fchownat, .owner_argument = 2, .same_id = kSameId},
  };
  return kCalls;
#else
  return {};
#endif
}

}  // namespace dcfs
