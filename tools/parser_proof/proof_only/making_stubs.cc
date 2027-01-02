// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
// The edge of dcfs for the proofs of the requests that make an object
// (harness_make.cc), beside names_stubs.cc and entry_stubs.cc: the syscalls,
// the probe of the new object, and the statements that record it. Each stub is
// the contract of the function it is linked over.
//
// Its xattrs are none, or cannot be read; and nothing says what the handle is:
// dcfs only passes it on.
#include <fcntl.h>
#include <linux/stat.h>
#include <sys/stat.h>

#include <cerrno>
#include <cstddef>
#include <cstdint>
#include <optional>
#include <span>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

#include "absl/base/nullability.h"
#include "absl/status/status.h"
#include "absl/status/statusor.h"
#include "absl/time/time.h"
#include "bedrock/backing_syscalls.h"
#include "bedrock/credentials.h"
#include "bedrock/fd.h"
#include "bedrock/status.h"
#include "dcfs/backing.h"
#include "dcfs/backing_filesystem.h"
#include "dcfs/context.h"
#include "dcfs/metadata_cache.h"
#include "tools/parser_proof/io_ghost.h"
#include "tools/parser_proof/names_ghost.h"
#include "tools/parser_proof/proof_only/raw_answer.h"

// NOLINTBEGIN(misc-use-internal-linkage): the linker resolves the names that
// are given by `__asm__`.

namespace dcfs {

namespace {

Object &Made() { return g_names.objects[kDestination]; }
Row &MadeRow() { return g_names.db.rows[kDestination]; }

}  // namespace

// It may do all that the kernel's mkdirat, mknodat and symlinkat do
// (harness_name_steps.cc).
absl::Status MakeObject(const Mutation &mutation, const Credentials &caller,
                        std::string_view name) {
  CheckIsUnder(mutation, {kIds[g_names.directory[0]]});
  Check(caller.uid == g_names.caller, "make-caller");
  Check(name == "a", "make-name");
  Check(g_names.transactions == 0 && g_names.in_flight, "make-early");
  Check(!g_names.asked, "a-second-make");
  g_names.asked = true;
  g_names.done = !g_names.fails;
  if (g_names.done || g_names.changes_though_it_fails) {
    Assume(g_names.holds[0] == 0);
    g_names.holds[0] = kIds[kDestination];
    Changes(g_names.directory[0]);
    // (By its "..".)
    if (Made().is_dir) ++g_names.objects[g_names.directory[0]].links;
    Made().links = 1;
    Made().dirty = true;
  }
  CheckTheNamesAreTrue();
  if (!g_names.done) return RefusedSyscall();
  return absl::OkStatus();
}

namespace {

// Whether the run is one in which this read of the new object fails.
bool ProbeFails(Probe probe) { return g_names.failing_probe == probe; }

// Before each read of the new object.
void CheckMayProbe() {
  Check(g_names.done && g_names.transactions == 0, "probe-early");
}

// A statement about the new object's row, or its failure.
absl::Status OfTheMade(InodeId id, const void *absl_nonnull name) {
  CheckMayRun();
  Check(id == kIds[kDestination] && g_names.transactions > 0, "made-inode");
  if (Fails(name)) return FailedStatement();
  if (!MadeRow().present) return NoRow();
  return absl::OkStatus();
}

}  // namespace

absl::Status MkdirAt(Context &, Request &, const Mutation &mutation,
                     const Credentials &caller, const FileDescriptor &,
                     std::string_view name, mode_t mode) {
  Check(Made().is_dir, "make-kind");
  Check(mode == g_names.mode, "make-mode");
  return MakeObject(mutation, caller, name);
}
absl::Status MknodAt(Context &, Request &, const Mutation &mutation,
                     const Credentials &caller, const FileDescriptor &,
                     std::string_view name, mode_t mode, dev_t rdev) {
  Check(!Made().is_dir && !Made().is_symlink, "make-kind");
  Check(mode == (S_IFREG | g_names.mode), "make-mode");
  Check(rdev == g_names.device, "make-device");
  return MakeObject(mutation, caller, name);
}
absl::Status SymlinkAt(Context &, Request &, const Mutation &mutation,
                       const Credentials &caller, const FileDescriptor &,
                       std::string_view name, std::string_view target) {
  Check(Made().is_symlink && target == "t", "make-kind");
  return MakeObject(mutation, caller, name);
}

}  // namespace dcfs

namespace bedrock {

// The probe. An object that is gone again went behind dcfs's back.
absl::StatusOr<FileDescriptor> BackingOpenat(DirFd, std::string_view path, int,
                                             mode_t) {
  dcfs::CheckMayProbe();
  dcfs::Check(path == "a" && dcfs::g_names.in_flight, "probe-name");
  if (dcfs::ProbeFails(dcfs::Probe::kGoneAgain)) {
    dcfs::g_names.holds[0] = 0;
    dcfs::Made().links = 0;
    return ErrnoToStatus(ENOENT, "");
  }
  if (dcfs::ProbeFails(dcfs::Probe::kOpen)) {
    absl::Status failed = dcfs::AnyErrno();
    dcfs::Assume(CarriedErrno(failed) != ENOENT);
    return failed;
  }
  return FileDescriptor();
}

// (A statx of a descriptor never says that there is no such name.)
absl::StatusOr<struct statx> BackingStatx(DirFd, std::string_view path, int,
                                          unsigned int) {
  dcfs::CheckMayProbe();
  dcfs::Check(path.empty(), "probe-path");
  if (dcfs::ProbeFails(dcfs::Probe::kStatx)) {
    absl::Status failed = dcfs::AnyErrno();
    dcfs::Assume(CarriedErrno(failed) != ENOENT);
    return dcfs::ToldOfTheUnnamed(failed);
  }
  return dcfs::StatxOf(dcfs::kIds[dcfs::kDestination]);
}

}  // namespace bedrock

namespace dcfs {

// absl::StatusOr<FileHandle> as it lies in memory.
struct RawHandle {
  uintptr_t status = 1;
  int type = 0;
  std::vector<uint8_t> bytes;
};
RawHandle HandleOf(const FileDescriptor &) __asm__(
    "_ZN4dcfs10FileHandle6FromFdERKN7bedrock14FileDescriptorE");
RawHandle HandleOf(const FileDescriptor &) {
  CheckMayProbe();
  RawHandle handle;
  if (ProbeFails(Probe::kHandle)) {
    handle.status = Inlined(ToldOfTheUnnamed(AnyErrno()));
  }
  return handle;
}
absl::StatusOr<FileDescriptor> OpenByHandle(
    const void *absl_nonnull, const void *absl_nonnull,
    int) __asm__("_ZNK4dcfs10FileHandle11OpenQuietlyERKNS_8MountFdsEi");
absl::StatusOr<FileDescriptor> OpenByHandle(const void *absl_nonnull,
                                            const void *absl_nonnull, int) {
  CheckMayProbe();
  if (ProbeFails(Probe::kOpenByHandle)) return AnyErrno();
  return FileDescriptor();
}

// The inode's generation, which dcfs only passes on too.
absl::StatusOr<uint64_t> ReadGeneration(const FileDescriptor &, mode_t) {
  CheckMayProbe();
  if (ProbeFails(Probe::kGeneration)) {
    return ToldOfTheUnnamed(AnyErrno());
  }
  return 0;
}
}  // namespace dcfs

namespace bedrock {

// NOLINTNEXTLINE(modernize-use-string-view): the type the program calls it by
std::string ProcFdPath(const FileDescriptor &) { return "p"; }

// The target, "t", or more than the symlink reported. (BackingReadlinkat and
// BackingListxattr, whose room is a char * by the shape of their syscalls.)
absl::StatusOr<size_t>
ReadTarget(DirFd, std::string_view, signed char *absl_nonnull buf, size_t size) __asm__(
    "_ZN7bedrock17BackingReadlinkatENS_5DirFdENSt3__117basic_string_viewIcNS1_1"
    "1char_traitsIcEEEEPcm");
absl::StatusOr<size_t> ReadTarget(DirFd, std::string_view,
                                  signed char *absl_nonnull buf, size_t size) {
  dcfs::CheckMayProbe();
  dcfs::Check(dcfs::Made().is_symlink && size > 1, "read-target");
  if (dcfs::ProbeFails(dcfs::Probe::kReadTarget)) return dcfs::AnyErrno();
  *buf = 't';
  return dcfs::Either("target-grew") ? size : 1;
}

absl::StatusOr<size_t>
ListNoNames(std::string_view, signed char *absl_nullable, size_t) __asm__(
    "_ZN7bedrock16BackingListxattrENSt3__117basic_string_viewIcN"
    "S0_11char_traitsIcEEEEPcm");
absl::StatusOr<size_t> ListNoNames(std::string_view, signed char *absl_nullable,
                                   size_t) {
  dcfs::CheckMayProbe();
  if (dcfs::ProbeFails(dcfs::Probe::kXattrs)) {
    return dcfs::ToldOfTheUnnamed(dcfs::AnyErrno());
  }
  return 0;
}

}  // namespace bedrock

namespace dcfs {
// Nothing here is decided by the time.
struct RawReading {
  absl::Time time;
  int error_number;
};
RawReading ClockNow() __asm__("_ZN7bedrock12FileClockNowEv");
RawReading ClockNow() { return {.time = absl::UnixEpoch(), .error_number = 0}; }
void NoteIfRootIsRefused(Context &, const absl::Status &) {}

// The row that another request made of the object meanwhile, if one did.
absl::StatusOr<std::optional<InodeId>>
RowOfTheObject(Context &, const void *absl_nonnull, uint64_t, const struct statx &) __asm__(
    "_ZN4dcfs18RowOfBackingObjectERNS_7ContextERKNS_10FileHandleEmRK5stat"
    "x");
absl::StatusOr<std::optional<InodeId>> RowOfTheObject(Context &,
                                                      const void *absl_nonnull,
                                                      uint64_t,
                                                      const struct statx &) {
  if (ProbeFails(Probe::kFindRow)) return AnyErrno();
  if (!g_names.target_cached && Either("no-row-yet")) return std::nullopt;
  return kIds[kDestination];
}
absl::StatusOr<std::string> CachedReadlink(Context &, InodeId id) {
  Check(id == kIds[kDestination], "made-inode");
  if (ProbeFails(Probe::kCachedTarget)) return AnyErrno();
  if (!g_names.target_cached) return NoRow();
  return std::string("t");
}

// Whether a fill of the object since `snapshot` is its own.
bool CanFill(const Context &, CacheFill, InodeId id) {
  Check(id == kIds[kDestination] && g_names.transactions > 0, "made-inode");
  return Made().owned;
}
bool MayBePunched(const Context &, InodeId) { return Either("punched"); }

// The object's row, with what the statx said; another request may have made it
// first, and it is then one that a sync point may have cleaned. What the kernel
// may store to has its hold by who opened it, or by ReinstateInode.
absl::StatusOr<UpsertResult>
UpsertRow(Context &, CacheFill, const void *absl_nonnull, const struct statx &stx, uint64_t, StatOnDisk on_disk, Born born) __asm__(
    "_ZN4dcfs11UpsertInodeERNS_7ContextENS_9CacheFillERKNS_"
    "10FileHandleERK5statxmNS_10StatOnDiskENS_4BornE");
absl::StatusOr<UpsertResult> UpsertRow(Context &, CacheFill,
                                       const void *absl_nonnull,
                                       const struct statx &stx, uint64_t,
                                       StatOnDisk on_disk, Born born) {
  CheckMayRun();
  // (What dcfs makes is dirty, and a failed write of it is known.)
  Check(on_disk == StatOnDisk::kNotKnownToDiffer, "asked-of-a-new-object");
  // (Else its attributes are not the kernel's to keep.)
  Check(g_names.unnamed || born == Born::kHere, "made-elsewhere");
  Check(g_names.transactions > 0 && !MadeRow().present, "upsert-early");
  Check(stx.stx_ino == static_cast<uint64_t>(kIds[kDestination]),
        "attributes-of-another");
  if (Fails("upsert")) return FailedStatement();
  bool created = Either("created");
  MadeRow() = {.present = true,
               .known = !Made().no_times,
               .fresh = true,
               .links = stx.stx_nlink,
               .without_times = Made().no_times,
               .born = created,
               .overlapped = !Made().owned,
               .held = Made().unseen,
               .held_written = Made().written};
  g_names.db.dirty_rows[kDestination].dirty =
      !created && Either("dirty-by-another");
  if (Made().no_times) Made().unread = true;
  return UpsertResult{
      .id = kIds[kDestination], .fuse_gen = 1, .created = created};
}
// The set of the rows whose mark is durable (DirtyState::durable) gets an entry
// of the new row: what absl's table answers for a key that it has not.
struct Prepared {
  void *absl_nonnull slot;
  bool inserted;
};
struct {
  InodeId id;
  DirtyNeeds needs;
} g_known_dirty;
Prepared PrepareInsert(const void *absl_nonnull, const InodeId &id) __asm__(
    "_ZN4absl12lts_2026081718container_internal12raw_hash_setINS1_17FlatHashMa"
    "pPolicyIlN4dcfs10DirtyNeedsEEEJEE22find_or_prepare_insertIlEENSt3__14pai"
    "rIPNS1_13map_slot_typeIlS5_EEbEERKT_");
Prepared PrepareInsert(const void *absl_nonnull, const InodeId &id) {
  Check(id == kIds[kDestination] && g_names.transactions == 0, "known-early");
  g_names.known_dirty = true;
  return {.slot = &g_known_dirty, .inserted = true};
}
DirtyNeeds NotedNeeds() { return g_known_dirty.needs; }
DirtyNeeds NeedsOfTheMade() {
  bool writable = (g_names.flags & O_ACCMODE) != O_RDONLY;
  return writable ? DirtyNeeds::kWritten : DirtyNeeds::kCreated;
}

absl::Status MarkDirty(Context &, std::span<const InodeId> ids,
                       DirtyNeeds needs) {
  Check(ids.size() == 1 && needs == NeedsOfTheMade(), "dirty-needs");
  absl::Status marked = OfTheMade(ids[0], "mark-dirty");
  if (!marked.ok()) return marked;
  g_names.db.dirty_rows[kDestination] = {.dirty = true};
  return marked;
}
// It records something only with names in mountpoints=, of which the
// harness has none.
absl::Status RecordNamed(Context &, CacheFill, InodeId id,
                         const struct statx &) {
  CheckMayRun();
  Check(id == kIds[kDestination] && g_names.transactions > 0, "made-inode");
  return absl::OkStatus();
}
absl::Status EnsureDirectory(Context &, InodeId dir) {
  Check(Made().is_dir, "directory-kind");
  return OfTheMade(dir, "ensure-directory");
}
// Nothing is in it, if nobody else has had it.
absl::Status MarkDirComplete(Context &, InodeId dir, bool complete) {
  Check(Made().is_dir && complete && Made().owned, "complete-though-another");
  return OfTheMade(dir, "mark-complete");
}
absl::Status SetSymlink(Context &, InodeId id, std::string_view target) {
  Check(Made().is_symlink && Made().owned && target == "t", "other-target");
  return OfTheMade(id, "set-symlink");
}
absl::Status ReplaceXattrs(
    Context &, InodeId id,
    std::span<const std::pair<std::string, std::string>> xattrs) {
  Check(Made().owned && xattrs.empty(), "other-xattrs");
  return OfTheMade(id, "replace-xattrs");
}
absl::Status MarkXattrsUnknown(Context &, InodeId id) {
  return OfTheMade(id, "xattrs-unknown");
}

}  // namespace dcfs

// NOLINTEND(misc-use-internal-linkage)
