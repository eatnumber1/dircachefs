// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
#ifndef BEDROCK_CAPABILITY_SET_H_
#define BEDROCK_CAPABILITY_SET_H_

#include <cstdint>

namespace bedrock {

// A set of capabilities (CAP_FSETID, ...; capabilities(7)), as a thread's
// effective, permitted or inheritable set. The kernel keeps one as a
// kernel_cap_t, bit n for capability n (include/linux/capability.h:24 (Linux
// v7.3-rc7)), and gives it out in that layout: in hex in /proc/<pid>/status,
// in two 32-bit words through capget(2).
// Pinned: StatusFactsTest.AStatusShowsUidsGroupsAndCapabilities
class CapabilitySet {
 public:
  constexpr CapabilitySet() = default;

  // The set whose kernel_cap_t is `bits`, and back.
  static constexpr CapabilitySet FromKernel(uint64_t bits) {
    CapabilitySet set;
    set.bits_ = bits;
    return set;
  }
  constexpr uint64_t ToKernel() const { return bits_; }

  // `cap` is a CAP_* constant of <linux/capability.h>: at most CAP_LAST_CAP,
  // which is below 64.
  constexpr bool Has(int cap) const { return ((bits_ >> cap) & 1) != 0; }
  constexpr void Add(int cap) { bits_ |= uint64_t{1} << cap; }
  constexpr void Remove(int cap) { bits_ &= ~(uint64_t{1} << cap); }

 private:
  uint64_t bits_ = 0;
};

}  // namespace bedrock

// Code in namespace dcfs writes these names unqualified.
namespace dcfs {
// NOLINTNEXTLINE(google-build-using-namespace): they moved out of dcfs.
using namespace bedrock;
}  // namespace dcfs

#endif  // BEDROCK_CAPABILITY_SET_H_
