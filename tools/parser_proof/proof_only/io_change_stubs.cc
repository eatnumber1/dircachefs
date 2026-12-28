// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
// The edge of dcfs for the proof of a read and a write of a file: the calls,
// which answer and leave what the stand-ins that are proved against the kernel
// do (tools/kernel_proof/io_calls.h), and the switch to the caller, as
// //tools/parser_proof:run_as_caller_proof_test has it.
#include <linux/capability.h>
#include <sys/stat.h>
#include <sys/types.h>

// include-cleaner attributes struct iovec to bits/types/struct_iovec.h.
#include <bits/types/struct_iovec.h>

#include <cstddef>
#include <cstdint>
#include <span>

#include "absl/base/nullability.h"
#include "absl/functional/function_ref.h"
#include "absl/status/status.h"
#include "absl/status/statusor.h"
#include "bedrock/backing_syscalls.h"
#include "bedrock/capability_set.h"
#include "bedrock/credentials.h"
#include "bedrock/fd.h"
#include "bedrock/span_of.h"
#include "bedrock/status.h"
#include "dcfs/as_caller.h"
#include "tools/kernel_proof/io_calls.h"
#include "tools/parser_proof/io_change_ghost.h"
#include "tools/parser_proof/io_ghost.h"
#include "tools/parser_proof/proof_only/raw_answer.h"

namespace dcfs {

IoWorld g_io_world;

namespace {

void CheckIsTheFile(const FileDescriptor &fd) {
  Check(&fd == g_io_world.given, "another-file");
}

absl::StatusOr<size_t> CountOf(int64_t answer) {
  if (answer < 0) return ErrnoToStatus(static_cast<int>(-answer), "");
  if (answer > 0) ++g_io_world.moves;
  return static_cast<size_t>(answer);
}

void CheckMayWrite(const FileDescriptor &fd, const void *absl_nonnull from,
                   size_t count) {
  CheckIsTheFile(fd);
  Check(g_io_world.as_caller, "written-as-the-daemon");
  Check(from == g_io_world.data.data(), "other-bytes");
  Check(count == g_io_world.data.size(), "another-count");
  Check(g_io_world.moves == 0, "written-twice");
}

}  // namespace

absl::Status RunAsCaller(const Credentials &caller, CapabilitySet required,
                         RootCapabilities root,
                         absl::FunctionRef<void()> body) {
  Check(!g_io_world.as_caller, "switch-in-a-switch");
  Check(caller.uid == g_io_world.caller, "another-caller");
  // The kernel's FUSE side had the privileges removed that a write removes
  // (harness_attribute_change.cc), or the caller keeps them.
  Check(required.Has(CAP_FSETID), "removes-privileges");
  Check(root == RootCapabilities::kTheDaemons, "another-kind-of-root");
  g_io_world.as_caller = true;
  body();
  g_io_world.as_caller = false;
  return absl::OkStatus();
}

// NOLINTBEGIN(misc-use-internal-linkage): the linker resolves the name.

// absl::StatusOr<struct stat> as it lies in memory.
struct RawSize {
  uintptr_t status;
  struct stat value;
};
RawSize SizeOf(const FileDescriptor &fd) __asm__(
    "_ZN7bedrock12BackingFstatERKNS_14FileDescriptorE");
RawSize SizeOf(const FileDescriptor &fd) {
  CheckIsTheFile(fd);
  RawSize raw = {.status = Inlined(0), .value = {}};
  raw.value.st_size = g_io_world.file.size;
  return raw;
}
// NOLINTEND(misc-use-internal-linkage)

}  // namespace dcfs

namespace bedrock {

absl::StatusOr<size_t> BackingPwritev2(const FileDescriptor &fd,
                                       std::span<const struct iovec> iov,
                                       off_t offset, int flags) {
  dcfs::IoWorld &world = dcfs::g_io_world;
  dcfs::Check(iov.size() == 1, "another-count");
  const struct iovec &all = iov.front();
  dcfs::CheckMayWrite(fd, all.iov_base, all.iov_len);
  return dcfs::CountOf(dcfs::KernelPwritev2(
      world.file, dcfs::kNoSizeLimit, all.iov_len, offset,
      static_cast<uint32_t>(flags), world.fate, world.done));
}

absl::StatusOr<size_t> BackingPwrite(const FileDescriptor &fd,
                                     const void *absl_nonnull buf, size_t count,
                                     off_t offset) {
  dcfs::IoWorld &world = dcfs::g_io_world;
  dcfs::CheckMayWrite(fd, buf, count);
  return dcfs::CountOf(dcfs::KernelPwrite(world.file, dcfs::kNoSizeLimit, count,
                                          offset, world.fate, world.done));
}

// Each call may give another part of what is there, but something.
absl::StatusOr<size_t> BackingPread(const FileDescriptor &fd,
                                    void *absl_nonnull buf, size_t count,
                                    off_t offset) {
  dcfs::IoWorld &world = dcfs::g_io_world;
  dcfs::CheckIsTheFile(fd);
  dcfs::Check(world.moves < int{dcfs::kMostToRead}, "read-too-often");
  // (It ends the loop for crux.)
  dcfs::Assume(world.moves < int{dcfs::kMostToRead});
  world.fate.taken = dcfs::Any64("given");
  dcfs::Assume(world.fate.taken != 0);
  absl::StatusOr<size_t> given = dcfs::CountOf(
      dcfs::KernelPread(world.file, count, offset, world.fate, world.done));
  // (Which bytes is not looked at.)
  std::span<char> to = SpanOf(static_cast<char *>(buf), count);
  for (size_t i = 0; i < dcfs::kMostToRead && i < world.done.bytes; ++i) {
    to[i] = '\0';
  }
  return given;
}

}  // namespace bedrock
