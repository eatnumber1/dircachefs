// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
// What the proofs of dcfs's sync points (harness_commit.cc,
// harness_sync_backing.cc) assume of syncfs(2), and of the look at a file's
// late errors (the stubs BackingSyncfs and BackingUnheardError in
// durable_stubs.cc), against the stand-ins that are proved against the kernel's
// own code (KernelSyncfs, KernelSyncFileRange,
// tools/kernel_proof/sync_calls.h), for crux-llvm. One run a call
// (SYNCFS, or the look).
//
// Proved, whatever errors the descriptor is owed, whatever fails while the call
// writes, and on a filesystem that is read-only or not: what the stand-in
// answers and leaves is a thing that the stub may answer and leave. So what
// those proofs show for all that the stub does, they show for what the kernel
// does.
// - The stub, told what goes wrong (SyncChoice), fails where the stand-in does,
//   and not where it answers 0. That a late error is told, and once, is the
//   stub's own: it is not told to fail for that.
// - An error is an errno, and the stub may say any.
// - The descriptor is owed an error after in both or in neither.
// - The stub says that all metadata is on the disk only where the stand-in
//   answers 0 and has written, which is where every step of it was done.
// The stubs do more, which the stand-ins do not: the filesystem may stop, and
// be remounted, before any call.
//
// Not covered: what sync_calls.h assumes; a filesystem that an error has
// stopped; that a syncfs over NFS leaves commits on their way, which the stub
// has besides; fsync of the root, as the stand-in's is of a regular file; and
// that dcfs's wrappers make the right syscalls (bedrock/backing_syscalls.cc),
// of which this has the arguments by hand.

// SYNC_FILE_RANGE_*: include-cleaner attributes them to the last of these two.
#include <fcntl.h>  // IWYU pragma: keep
#include <linux/fs.h>

#include <cstddef>
#include <cstdint>
#include <limits>

#include "absl/base/nullability.h"
#include "absl/status/status.h"
#include "bedrock/backing_syscalls.h"
#include "bedrock/fd.h"
#include "tools/kernel_proof/sync_calls.h"
#include "tools/parser_proof/durable_ghost.h"
#include "tools/parser_proof/io_ghost.h"

namespace dcfs {
namespace {

// (As in io_stubs.cc, AnyErrno.)
constexpr int64_t kMaxErrno = 4095;
// dcfs's descriptor, of those of a SyncState.
constexpr size_t kOurs = 0;
// Which call the run is of.
#ifdef SYNCFS
constexpr bool kSyncfs = true;
#else
constexpr bool kSyncfs = false;
#endif

// An errno as a negative number, or 0.
int64_t AnyError(const void *absl_nonnull name) {
  auto error = static_cast<int32_t>(Any32(name));
  Assume(error <= 0 && error >= -kMaxErrno);
  return error;
}

LateErrors AnyLate() {
  LateErrors late = {.last = AnyError("last"),
                     .told = Either("told"),
                     .owed = {Either("owed"), Either("owed-another")}};
  // None is owed where there was none.
  Assume(late.last != 0 || (!late.owed[0] && !late.owed[1]));
  return late;
}

int64_t Kernel(SyncState &state, const WriteFate &fate) {
  if constexpr (kSyncfs) return KernelSyncfs(state, kOurs, fate);
  // bedrock/backing_syscalls.cc:BackingUnheardError
  return KernelSyncFileRange(state, kOurs,
                             std::numeric_limits<int64_t>::max() - 1, 1,
                             SYNC_FILE_RANGE_WAIT_BEFORE, fate, {});
}

// What the stub is told, and answers.
absl::Status Stub(const SyncState &before, const WriteFate &fate) {
  DurableGhost &g = g_durable;
  if constexpr (kSyncfs) {
    bool writes = !before.read_only;
    g.data_error = before.filesystem.owed[kOurs];
    g.choice = {.told = true,
                .write_fails = writes && fate.filesystem_error != 0,
                .fails = writes && fate.refusal != 0};
    return bedrock::BackingSyncfs(*g.root);
  }
  g.unheard = before.file.owed[kOurs];
  g.choice = {.told = true, .fails = fate.file_error != 0};
  return bedrock::BackingUnheardError(*g.root);
}

void Prove() {
  DurableGhost &g = g_durable;
  FileDescriptor root;
  AnySource(root);
  Assume(!g.lost);
  g.durable = false;

  SyncState before = {.file = AnyLate(),
                      .filesystem = AnyLate(),
                      .read_only = Either("read-only")};
  g.read_only = before.read_only;
  WriteFate fate = {.file_error = AnyError("file-error"),
                    .filesystem_error = AnyError("filesystem-error"),
                    .refusal = AnyError("refusal")};
  SyncState after = before;
  int64_t answer = Kernel(after, fate);
  Check(answer <= 0 && answer >= -kMaxErrno, "no-errno");

  absl::Status of_the_stub = Stub(before, fate);
  Check(of_the_stub.ok() == (answer == 0), "answer");
  if constexpr (kSyncfs) {
    Check(g.data_error == after.filesystem.owed[kOurs], "owed");
    if (g.durable) Check(answer == 0 && !before.read_only, "durable");
  } else {
    Check(g.unheard == after.file.owed[kOurs], "owed");
  }
#ifdef VACUITY_ACCEPT
  Check(answer != 0, "vacuity-accept");
#endif
#ifdef VACUITY_REFUSE
  Check(answer == 0, "vacuity-refuse");
#endif
}

}  // namespace
}  // namespace dcfs

int main() {
  dcfs::Prove();
  return 0;
}
