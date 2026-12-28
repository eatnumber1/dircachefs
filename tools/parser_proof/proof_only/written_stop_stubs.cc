// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
// What the proof of the end of the written files' holds at a stop
// (harness_written_stop.cc) needs beside open_stubs.cc and forget_stubs.cc: the
// question whether a file is open. Each stub is the contract of the function it
// is linked over: any answer that it may give, failures included.

#include <string_view>

#include "absl/status/status.h"
#include "absl/status/statusor.h"
#include "dcfs/backing.h"
#include "dcfs/context.h"
#include "dcfs/metadata_cache.h"
#include "tools/parser_proof/io_ghost.h"
#include "tools/parser_proof/open_ghost.h"
#include "tools/parser_proof/written_stop_ghost.h"

namespace dcfs {

WrittenStopGhost g_written_stop;

// NOLINTBEGIN(misc-use-internal-linkage): the linker resolves the names that
// are given by `__asm__`.

// The open that asks fails, or the lease does.
absl::StatusOr<bool> NoneLeft(const int &path_fd) __asm__(
    "_ZN4dcfs14NoOpenFileLeftERKN7bedrock14FileDescriptorE");
absl::StatusOr<bool> NoneLeft(const int &path_fd) {
  CheckIsOpen(path_fd);
  ++g_written_stop.asked;
  if (OpenFails("ask-who-has-it")) {
    g_written_stop.ask_failed = true;
    return AnyErrno();
  }
  g_written_stop.none_left = Either("none-left");
  return g_written_stop.none_left;
}

// NOLINTEND(misc-use-internal-linkage)

void WarnUncached(Context &, InodeId id, const absl::Status &status,
                  std::string_view) {
  Check(id == g_open.id, "warned-of-another");
  if (status.ok()) return;
  ++g_written_stop.warned;
}

}  // namespace dcfs
