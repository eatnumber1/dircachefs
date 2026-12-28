// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
// What the stub of ioctl(2) (backing_id_stubs.cc) keeps for the harness of a
// passthrough registration.
#ifndef TOOLS_PARSER_PROOF_BACKING_ID_GHOST_H_
#define TOOLS_PARSER_PROOF_BACKING_ID_GHOST_H_

#include <cstdint>

namespace dcfs {

inline constexpr int kDeviceFd = 1;
inline constexpr int kBackingFd = 2;

struct BackingIdGhost {
  int opens = 0;
  int closes = 0;
  // The id that the kernel gave.
  int32_t id = 0;
  // The failure of the last call as it lies in memory (raw_answer.h, Inlined),
  // if it failed.
  uintptr_t failed = 0;
};
// The stubs' own state is named proof_, which the module keeps (crux.bzl).
extern BackingIdGhost g_backing_id __asm__("proof_backing_id_ghost");

}  // namespace dcfs

#endif  // TOOLS_PARSER_PROOF_BACKING_ID_GHOST_H_
