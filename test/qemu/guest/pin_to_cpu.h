// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
// Pins the calling thread to one CPU, for the guests that write markers
// from each CPU in turn.
#ifndef TEST_QEMU_GUEST_PIN_TO_CPU_H_
#define TEST_QEMU_GUEST_PIN_TO_CPU_H_

#include <sched.h>

#include <array>
#include <bit>
#include <cstddef>
#include <cstdint>

#include "absl/status/status.h"
#include "absl/strings/str_cat.h"
#include "bedrock/syscalls_process.h"

namespace dcfs {

// sched_setaffinity(2) of the calling thread to the one `cpu`. CPU_SET is a
// macro that indexes the mask's words by `cpu`, which -Wunsafe-buffer-usage
// refuses; the mask is built as the array of 64-bit words the system call
// documents (unsigned long on x86-64 Linux) and turned into a cpu_set_t. A
// `cpu` the mask cannot hold is an error.
inline absl::Status PinToCpu(int cpu) {
  constexpr size_t kWordBits = 8 * sizeof(uint64_t);
  static_assert(sizeof(cpu_set_t) % sizeof(uint64_t) == 0);
  std::array<uint64_t, sizeof(cpu_set_t) / sizeof(uint64_t)> words = {};
  if (cpu < 0 || static_cast<size_t>(cpu) >= words.size() * kWordBits) {
    return absl::InvalidArgumentError(
        absl::StrCat("cpu ", cpu, " does not fit the affinity mask"));
  }
  auto bit = static_cast<size_t>(cpu);
  words[bit / kWordBits] |= uint64_t{1} << (bit % kWordBits);
  return syscalls::sched_setaffinity(0, std::bit_cast<cpu_set_t>(words));
}

}  // namespace dcfs

#endif  // TEST_QEMU_GUEST_PIN_TO_CPU_H_
