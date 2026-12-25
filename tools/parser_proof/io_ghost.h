// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
// What the stubs of dcfs's calls (io_stubs.cc) keep for the harnesses of the
// functions that make them: the thread, the request and the file, as the calls
// have left them.
#ifndef TOOLS_PARSER_PROOF_IO_GHOST_H_
#define TOOLS_PARSER_PROOF_IO_GHOST_H_

#include <sys/types.h>

#include <cstddef>
#include <cstdint>
#include <span>

#include "absl/base/nullability.h"
#include "absl/status/status.h"

namespace dcfs {

struct IoGhost {
  // The thread: its fsuid, its fsgid, its one supplementary group, its umask
  // and its capabilities.
  uid_t fsuid = 0;
  gid_t fsgid = 0;
  gid_t group = 0;
  mode_t umask = 0;
  uint64_t effective = 0;
  uint64_t permitted = 0;
  // Whether a step of the switch to the caller was refused, whether the steps
  // are those back, and whether one of those was refused.
  bool refused = false;
  bool back = false;
  bool ending = false;
  // How often the body of the switch ran.
  int bodies = 0;

  // The request: who asks, what is to be written, and where.
  uid_t caller = 0;
  std::span<const char> data;
  off_t offset = 0;
  // The file: its size, how many of the bytes it has taken, and in how many
  // writes. After `most_writes` a run is not looked at further, or, if
  // `no_more`, a further one is wrong.
  off_t file_size = 0;
  size_t taken = 0;
  int writes = 0;
  int most_writes = 0;
  bool no_more = false;
  // Whether a write was asked for, and whether the calls are the body's of the
  // switch (run_as_caller_stub.cc).
  bool asked = false;
  bool as_caller = false;
};
// The stubs' own state is named proof_, which the module keeps (crux.bzl).
extern IoGhost g_io __asm__("proof_io_ghost");

void Check(bool condition, const void *absl_nonnull what);
void Assume(bool condition);
// Any answer, and any errno the kernel has.
bool Either(const void *absl_nonnull name);
uint32_t Any32(const void *absl_nonnull name);
uint64_t Any64(const void *absl_nonnull name);
absl::Status AnyErrno();

}  // namespace dcfs

#endif  // TOOLS_PARSER_PROOF_IO_GHOST_H_
