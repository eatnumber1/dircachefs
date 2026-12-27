// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
#include "fusewire/chown_calls.h"

#include <sys/syscall.h>

#include <algorithm>
#include <cstddef>
#include <cstdint>
#include <limits>

#include "bedrock/proc_status.h"

namespace dcfs {
namespace {

constexpr uint32_t kSameId = std::numeric_limits<uint32_t>::max();
constexpr ChownCall kNativeChownCalls[] = {
#ifdef SYS_chown
    {.number = SYS_chown, .owner_argument = 1, .same_id = kSameId},
    {.number = SYS_lchown, .owner_argument = 1, .same_id = kSameId},
#endif
    {.number = SYS_fchown, .owner_argument = 1, .same_id = kSameId},
    {.number = SYS_fchownat, .owner_argument = 2, .same_id = kSameId},
};

}  // namespace

bool IsAChownOfNobodyNew(const ProcSyscall &call) {
  auto is_call = [&](const ChownCall &chown) {
    auto is_same = [&](size_t argument) {
      return (call.args[argument] & chown.same_id) == chown.same_id;
    };
    return call.number == chown.number && is_same(chown.owner_argument) &&
           is_same(chown.owner_argument + 1);
  };
  return std::ranges::any_of(kNativeChownCalls, is_call) ||
         std::ranges::any_of(I386ChownCalls(), is_call);
}

}  // namespace dcfs
