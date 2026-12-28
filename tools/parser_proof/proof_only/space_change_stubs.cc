// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
// The edge of dcfs for the proof of fallocate and copy_file_range: the calls,
// which answer and leave what the stand-ins that are proved against the kernel
// do (tools/kernel_proof/space_calls.h), and the switch to the caller, as
// //tools/parser_proof:run_as_caller_proof_test has it.
#include <linux/capability.h>
#include <sys/types.h>

#include <cstddef>
#include <cstdint>

#include "absl/functional/function_ref.h"
#include "absl/status/status.h"
#include "absl/status/statusor.h"
#include "bedrock/backing_syscalls.h"
#include "bedrock/capability_set.h"
#include "bedrock/credentials.h"
#include "bedrock/fd.h"
#include "bedrock/status.h"
#include "dcfs/as_caller.h"
#include "tools/kernel_proof/space_calls.h"
#include "tools/parser_proof/io_ghost.h"
#include "tools/parser_proof/space_change_ghost.h"

namespace dcfs {

SpaceWorld g_space_world;

namespace {

void CheckMayChange(const FileDescriptor &fd) {
  Check(&fd == g_space_world.to, "another-file");
  Check(g_space_world.as_caller, "changed-as-the-daemon");
  Check(g_space_world.calls == 0, "changed-twice");
  ++g_space_world.calls;
}

}  // namespace

absl::Status RunAsCaller(const Credentials &caller, CapabilitySet required,
                         RootCapabilities root,
                         absl::FunctionRef<void()> body) {
  Check(!g_space_world.as_caller, "switch-in-a-switch");
  Check(caller.uid == g_space_world.caller, "another-caller");
  // The kernel's FUSE side had the privileges removed that a write removes
  // (harness_attribute_change.cc), or the caller keeps them.
  Check(required.Has(CAP_FSETID), "removes-privileges");
  Check(root == RootCapabilities::kTheDaemons, "another-kind-of-root");
  g_space_world.as_caller = true;
  body();
  g_space_world.as_caller = false;
  return absl::OkStatus();
}

}  // namespace dcfs

namespace bedrock {

absl::Status BackingFallocate(const FileDescriptor &fd, int mode, off_t offset,
                              off_t len) {
  dcfs::SpaceWorld &world = dcfs::g_space_world;
  dcfs::CheckMayChange(fd);
  world.mode = mode;
  world.offset = offset;
  world.length = len;
  int64_t answer = dcfs::KernelFallocate(world.out, world.allocator, mode,
                                         offset, len, world.allocated);
  if (answer < 0) return ErrnoToStatus(static_cast<int>(-answer), "");
  return absl::OkStatus();
}

absl::StatusOr<size_t> BackingCopyFileRange(const FileDescriptor &fd_in,
                                            off_t off_in,
                                            const FileDescriptor &fd_out,
                                            off_t off_out, size_t len,
                                            unsigned int flags) {
  dcfs::SpaceWorld &world = dcfs::g_space_world;
  dcfs::Check(&fd_in == world.from, "from-another-file");
  dcfs::CheckMayChange(fd_out);
  int64_t answer = dcfs::KernelCopyFileRange(
      world.in, world.out, world.where, world.way, dcfs::kNoSizeLimit,
      {.from = off_in, .to = off_out, .count = len, .flags = flags}, world.fate,
      world.done);
  if (answer < 0) return ErrnoToStatus(static_cast<int>(-answer), "");
  return static_cast<size_t>(answer);
}

}  // namespace bedrock
