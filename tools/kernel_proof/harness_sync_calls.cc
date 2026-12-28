// SPDX-License-Identifier: GPL-2.0-only OR PolyForm-Noncommercial-1.0.0
// The stand-ins for the calls that write out (sync_calls.cc) against the
// kernel's own code of them (sync_glue.c), for crux-llvm.
//
// Proved, for fsync, fdatasync, syncfs and sync_file_range with any range and
// flags, by either of two descriptors of one file, from any state of the
// kernel's records of late errors that KeepsTo allows, whatever is to be
// written, and whatever each step below fails with, or finds that failed:
// - the kernel answers just what the stand-in does, and the records say the
//   same: the last error of the file and of the file system, whether anybody
//   was told of it, and which descriptor is owed one;
// - where fsync and fdatasync answer 0, all was written that they are for, the
//   writes that were under way were waited for, and the disk flushed after;
//   where syncfs does, every inode, then what the file system has besides, and
//   then its disk. On a read-only one it asks for nothing;
// - a late write that fails, and an open, do to the records what the stand-in
//   does;
// - the records keep to KeepsTo, so that this holds of every call after the
//   first. (They start so: all are 0.)
//
// Not covered:
// - a file system's own fsync and sync_fs (ext4, xfs and btrfs have theirs, NFS
//   too). This is the one that the kernel has for a simple file system
//   (fs/libfs.c), and any sync_fs. The rest is common to all;
// - that a page that is written, or fails to be, is one of the file's, and in
//   the range: the page cache is below the proof. That a write that failed is
//   recorded is the part of whoever writes (mapping_set_error);
// - do_dentry_open: the glue has a copy of its two lines about late errors;
// - 2^19 errors between two looks of a descriptor (sync_calls.h);
// - an inode whose times alone wait (lazytime); a file that is not a regular
//   one; other threads.

#include <cstddef>
#include <cstdint>

#include "tools/kernel_proof/sync_calls.h"
#include "tools/kernel_proof/sync_glue.h"

// The calls crux-llvm gives a program (bedrock/proof/crucible.h has them
// too, which is not GPL code).
extern "C" {
void crucible_assume(uint8_t condition, const void *_Nonnull file, int line);
void crucible_assert(uint8_t condition, const void *_Nonnull what, int line);
int32_t crucible_int32_t(const void *_Nonnull name);
int64_t crucible_int64_t(const void *_Nonnull name);
}

namespace dcfs {
namespace {

static_assert(sizeof(KernelProofErrors::file_seen) ==
              kSyncDescriptors * sizeof(uint32_t));

enum class Call : uint32_t {
  kFsync,
  kFdatasync,
  kSyncfs,
  kSyncFileRange,
  kWriteFails,
  kOpens,
};
constexpr Call kCall = Call::CALL;

void Assume(bool condition) {
  crucible_assume(static_cast<uint8_t>(condition), __FILE__, 0);
}
void Check(bool condition, const void *_Nonnull what) {
  crucible_assert(static_cast<uint8_t>(condition), what, 0);
}
uint32_t Any32(const void *_Nonnull name) {
  return static_cast<uint32_t>(crucible_int32_t(name));
}

// && and || without a branch: crux asks the solver of each branch whether it
// can be taken, which takes far longer than all else here.
bool Both(bool a, bool b) { return (uint32_t{a} & uint32_t{b}) != 0; }
bool Either(bool a, bool b) { return (uint32_t{a} | uint32_t{b}) != 0; }

// A record of errors: the errno in its low 12 bits, then whether anybody was
// told, then how many were told of before it. A descriptor's is what the record
// was when it last looked.
//
// lib/errseq.c: ERRNO_MASK
constexpr uint32_t kErrno = 0xfff;
// lib/errseq.c: ERRSEQ_SEEN
constexpr uint32_t kTold = 0x1000;
// lib/errseq.c: ERRSEQ_CTR_INC is 1 << 13.
constexpr uint32_t kCountShift = 13;
// More than any call can record: the longest, syncfs, has 6 steps, and each
// records one error.
constexpr uint32_t kMostRecorded = 16;
constexpr uint32_t kMostMissed = (UINT32_MAX >> kCountShift) - kMostRecorded;

// How many errors more `now` counts than `seen`. The count starts again after
// its last, so this is modulo its size.
uint32_t Missed(uint32_t now, uint32_t seen) {
  return ((now & ~(kErrno | kTold)) - (seen & ~(kErrno | kTold))) >>
         kCountShift;
}

// Whether a descriptor may have seen `seen` where the record is `now`: nothing,
// or an error that is told from then on. A later one counts more.
bool MayHaveSeen(uint32_t now, uint32_t seen) {
  bool nothing = seen == 0;
  bool told = (seen & kTold) != 0;
  bool an_error = (seen & kErrno) != 0;
  bool no_later = seen == now;
  bool earlier = Both(now != 0, Missed(now, seen) != 0);
  return Either(nothing, Both(Both(told, an_error), Either(no_later, earlier)));
}

bool KeepsTo(uint32_t now, const uint32_t (&seen)[kSyncDescriptors]) {
  bool nothing = now == 0;
  bool an_error = (now & kErrno) != 0;
  return Both(Either(nothing, an_error),
              Both(MayHaveSeen(now, seen[0]), MayHaveSeen(now, seen[1])));
}

// Whether the count cannot come round to what a descriptor saw in one call.
// (Nothing seen is no count: no record of an error is 0.)
bool MissedFew(uint32_t now, const uint32_t (&seen)[kSyncDescriptors]) {
  return Both(Either(seen[0] == 0, Missed(now, seen[0]) < kMostMissed),
              Either(seen[1] == 0, Missed(now, seen[1]) < kMostMissed));
}

LateErrors ErrorsOf(uint32_t now, const uint32_t (&seen)[kSyncDescriptors]) {
  return {.last = -int64_t{now & kErrno},
          .told = (now & kTold) != 0,
          .owed = {seen[0] != now, seen[1] != now}};
}

SyncState StateOf(const KernelProofErrors &errors, bool read_only) {
  return {.file = ErrorsOf(errors.of_file, errors.file_seen),
          .filesystem = ErrorsOf(errors.of_filesystem, errors.filesystem_seen),
          .read_only = read_only};
}

bool Same(const LateErrors &a, const LateErrors &b) {
  bool last = a.last == b.last;
  bool told = a.told == b.told;
  bool first_owed = a.owed[0] == b.owed[0];
  bool second_owed = a.owed[1] == b.owed[1];
  return Both(Both(last, told), Both(first_owed, second_owed));
}

KernelProofErrors AnyErrors() {
  KernelProofErrors any = {
      .of_file = Any32("of-file"),
      .of_filesystem = Any32("of-filesystem"),
      .file_seen = {Any32("file-seen"), Any32("file-seen")},
      .filesystem_seen = {Any32("filesystem-seen"), Any32("filesystem-seen")}};
  Assume(KeepsTo(any.of_file, any.file_seen));
  Assume(KeepsTo(any.of_filesystem, any.filesystem_seen));
  Assume(MissedFew(any.of_file, any.file_seen));
  Assume(MissedFew(any.of_filesystem, any.filesystem_seen));
  return any;
}

struct Arguments {
  size_t descriptor;
  int64_t offset;
  int64_t length;
  uint32_t flags;
};

// crux does not get through a look at the kernel's table of descriptors with a
// number that is not known. So there is a call for each, and clang, which would
// make them one, is told not to.
[[gnu::noinline]] int64_t OfTheKernel(int64_t descriptor,
                                      const Arguments &with) {
  switch (kCall) {
    case Call::kFsync:
      return kernel_proof_fsync(descriptor);
    case Call::kFdatasync:
      return kernel_proof_fdatasync(descriptor);
    case Call::kSyncfs:
      return kernel_proof_syncfs(descriptor);
    case Call::kSyncFileRange:
      return kernel_proof_sync_file_range(descriptor, with.offset, with.length,
                                          with.flags);
    case Call::kWriteFails:
      kernel_proof_write();
      return 0;
    case Call::kOpens:
      kernel_proof_open(descriptor);
      return 0;
  }
  __builtin_unreachable();
}

WriteFate FateOf(const KernelProofFate &fate) {
  return {.file_error = fate.file_error,
          .filesystem_error = fate.filesystem_error,
          .refusal = fate.refusal};
}

// What goes wrong in a syncfs of a read-only file system: nothing can, so the
// stand-in is to take no notice of it.
WriteFate AnyFate() {
  return {.file_error = crucible_int64_t("unasked-file-error"),
          .filesystem_error = crucible_int64_t("unasked-filesystem-error"),
          .refusal = crucible_int64_t("unasked-refusal")};
}

int64_t OfTheStandIn(SyncState &state, const Arguments &with,
                     const KernelProofFates &fates) {
  WriteFate first = FateOf(fates.first);
  WriteFate second = FateOf(fates.second);
  switch (kCall) {
    case Call::kFsync:
    case Call::kFdatasync:
      return KernelFsync(state, with.descriptor, first, second,
                         FateOf(fates.third));
    case Call::kSyncfs:
      return KernelSyncfs(state, with.descriptor,
                          state.read_only ? AnyFate() : first);
    case Call::kSyncFileRange:
      return KernelSyncFileRange(state, with.descriptor, with.offset,
                                 with.length, with.flags, first, second);
    case Call::kWriteFails:
      KernelWriteFails(state, first);
      return 0;
    case Call::kOpens:
      KernelOpens(state, with.descriptor);
      return 0;
  }
  __builtin_unreachable();
}

// Whether all that the call is for is written, once it answers 0.
bool Written(bool read_only) {
  switch (kCall) {
    case Call::kFsync:
      return kernel_proof_file_written() != 0;
    case Call::kFdatasync:
      return kernel_proof_data_written() != 0;
    case Call::kSyncfs:
      return Either(read_only, kernel_proof_filesystem_written() != 0);
    case Call::kSyncFileRange:
    case Call::kWriteFails:
    case Call::kOpens:
      return true;
  }
  __builtin_unreachable();
}

void Prove() {
  KernelProofErrors before = AnyErrors();
  bool read_only = (Any32("read-only") & 1) != 0;
  Arguments with = {.descriptor = Any32("descriptor") & 1,
                    .offset = crucible_int64_t("offset"),
                    .length = crucible_int64_t("length"),
                    .flags = Any32("flags")};
  kernel_proof_begin(&before, static_cast<int32_t>(read_only));

  int64_t answer = 0;
  if (with.descriptor == 0) {
    [[clang::nomerge]] answer = OfTheKernel(0, with);
  } else {
    [[clang::nomerge]] answer = OfTheKernel(1, with);
  }
  KernelProofErrors after = {};
  kernel_proof_read(&after);

  KernelProofFates fates = {};
  kernel_proof_fates(&fates);

  SyncState state = StateOf(before, read_only);
  int64_t of_the_stand_in = OfTheStandIn(state, with, fates);
  SyncState now = StateOf(after, read_only);
  Check(answer == of_the_stand_in, "answer");
  Check(Same(now.file, state.file), "errors-of-the-file");
  Check(Same(now.filesystem, state.filesystem), "errors-of-the-filesystem");
  bool file_keeps_to_it = KeepsTo(after.of_file, after.file_seen);
  bool filesystem_keeps_to_it =
      KeepsTo(after.of_filesystem, after.filesystem_seen);
  Check(Both(file_keeps_to_it, filesystem_keeps_to_it), "records-keep-to-it");
  Check(Either(answer != 0, Written(read_only)), "written");
  if (kCall == Call::kSyncfs) {
    Check(Either(!read_only, fates.asked == 0), "read-only-asked");
  }
#ifdef VACUITY
  // A run that finds each of these reaches the end of a call that found nothing
  // wrong, that told of an error from before it, and that failed itself.
  bool failed_write = false;
  int64_t refusal = 0;
  for (const KernelProofFate *part :
       {&fates.first, &fates.second, &fates.third}) {
    failed_write = Either(failed_write, part->filesystem_error != 0);
    refusal = refusal != 0 ? refusal : part->refusal;
  }
  if (answer == 0) Check(false, "vacuity-done");
  if (answer != 0 && !failed_write && refusal == 0) {
    Check(false, "vacuity-told");
  }
  if (answer != 0 && answer == refusal) Check(false, "vacuity-refused");
  if (failed_write) Check(false, "vacuity-failed-write");
#endif
}

}  // namespace
}  // namespace dcfs

int main() {
  dcfs::Prove();
  return 0;
}
