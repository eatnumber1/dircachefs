// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
// The edge of dcfs for the proof of a TMPFILE (harness_tmpfile_row.cc), beside
// opening_stubs.cc: the open that makes the file, its registration with the
// kernel, and the sets and the table of dcfs that it goes into, with what takes
// it from them again.
#include <fcntl.h>
#include <sys/stat.h>

#include <cstddef>
#include <cstdint>
#include <optional>
#include <utility>

#include "absl/base/nullability.h"
#include "absl/status/status.h"
#include "absl/status/statusor.h"
#include "bedrock/credentials.h"
#include "bedrock/fd.h"
#include "dcfs/backing.h"
#include "dcfs/change_clock.h"
#include "dcfs/context.h"
#include "dcfs/metadata_cache.h"
#include "tools/parser_proof/io_ghost.h"
#include "tools/parser_proof/names_ghost.h"

// NOLINTBEGIN(misc-use-internal-linkage): the linker resolves the names that
// are given by `__asm__`.

namespace dcfs {

namespace {

Object &Made() { return g_names.objects[kDestination]; }

}  // namespace

// The file has no name, and nothing of its directory changes.
absl::StatusOr<FileDescriptor> TmpfileAt(Context &, Request &,
                                         const Credentials &caller,
                                         const FileDescriptor &, int flags,
                                         mode_t mode) {
  Check(g_names.unnamed && !g_names.asked, "a-second-make");
  Check(g_names.transactions == 0, "make-early");
  Check(caller.uid == g_names.caller, "make-caller");
  Check(mode == (S_IFREG | g_names.mode), "make-mode");
  Check(std::cmp_equal(flags, g_names.flags), "create-flags");
  g_names.asked = true;
  if (Either("make")) return RefusedSyscall();
  g_names.done = true;
  return FileDescriptor();
}

// The descriptor that all opens of the file share.
absl::StatusOr<FileDescriptor> ReopenFd(const FileDescriptor &, int flags) {
  Check(g_names.done && g_names.transactions == 0, "reopen-early");
  Check((flags & O_ACCMODE) == O_RDONLY, "shared-may-write");
  if (Either("reopen")) return RefusedSyscall();
  return FileDescriptor();
}

// std::optional<BackingId> as it lies in memory.
struct RawBackingId {
  const void *absl_nullable device = nullptr;
  int32_t value = kBackingId;
  bool moved_from = false;
};
struct RawRegistration {
  RawBackingId id;
  bool engaged = false;
};
RawRegistration
Register(const void *absl_nonnull, const FileDescriptor &) __asm__(
    "_ZN4dcfs20PassthroughRegistrar8RegisterERKN7bedrock14FileDescriptorE");
RawRegistration Register(const void *absl_nonnull, const FileDescriptor &) {
  Check(g_names.done && !g_names.passthrough, "register-early");
  g_names.passthrough = Either("passthrough");
  return {.id = {}, .engaged = g_names.passthrough};
}
// Of one that was not moved: the registration ends.
BackingId::~BackingId() {
  if (!moved_from_) g_names.passthrough = false;
}

// The table of the shared files gets this one, in memory that its slot fits,
// or loses it.
constexpr size_t kSlotBytes = 64;
struct PreparedFile {
  void *absl_nonnull slot;
  bool inserted;
};
namespace {
alignas(std::max_align_t) char g_file_slot[kSlotBytes];
}  // namespace
PreparedFile PrepareFile(const void *absl_nonnull, const InodeId &id) __asm__(
    "_ZN4absl12lts_2026081718container_internal12raw_hash_setINS1_17FlatHashMa"
    "pPolicyIlN4dcfs4HeldINS4_11BackingFileEEEEEJEE22find_or_prepare"
    "_insertIlEENSt3__14pairIPNS1_13map_slot_typeIlS7_EEbEERKT_");
PreparedFile PrepareFile(const void *absl_nonnull, const InodeId &id) {
  Check(id == kIds[kDestination] && !Made().open, "open-inode");
  Made().open = true;
  return {.slot = &g_file_slot, .inserted = true};
}
struct FileIterator {
  const void *absl_nullable control;
  const void *absl_nullable slot;
};
void EraseFile(const void *absl_nonnull, FileIterator found) __asm__(
    "_ZN4absl12lts_2026081718container_internal12raw_hash_setINS1_17FlatHashMa"
    "pPolicyIlN4dcfs4HeldINS4_11BackingFileEEEEEJEE5eraseENS9_8"
    "iteratorE");
void EraseFile(const void *absl_nonnull, FileIterator found) {
  Check(found.control != nullptr && Made().open, "close-inode");
  Made().open = false;
  g_names.passthrough = false;
}

// The sets of the files that are open and of those that have no name, which the
// file is in before a program has it.
PreparedFile PrepareMember(const void *absl_nonnull, const InodeId &id) __asm__(
    "_ZN4absl12lts_2026081718container_internal12raw_hash_setINS1_17FlatHa"
    "shSetPolicyIlEEJEE22find_or_prepare_insertIlEENSt3__14pairIPlbEERKT_");
PreparedFile PrepareMember(const void *absl_nonnull, const InodeId &id) {
  static InodeId member;
  // (The set of the boundaries that were told of.)
  if (id == kBoundary) return {.slot = &member, .inserted = true};
  Check(id == kIds[kDestination] && Made().open, "member-inode");
  ++g_names.member_of;
  return {.slot = &member, .inserted = true};
}

// The end of what BeginWriting (opening_stubs.cc) began, though that failed.
void EndWrites(Context &, InodeId id) {
  Check(id == kIds[kDestination] && Made().open, "end-writing-early");
  Made().held = false;
  g_names.undoing = true;
  g_names.failed = false;
}
std::optional<FileDescriptor> TakeWritten(
    const void *absl_nonnull, const AnswerMark &,
    InodeId id) __asm__("_ZN4dcfs12WrittenFiles4TakeERKNS_10AnswerMarkEl");
std::optional<FileDescriptor> TakeWritten(const void *absl_nonnull,
                                          const AnswerMark &, InodeId id) {
  Check(id == kIds[kDestination], "take-inode");
  return std::nullopt;
}

// As the other, whose caller has something to do in its transaction.
absl::Status DeleteInode(Context &ctx, InodeId id) {
  return ctx.db.Transaction([&] { return DeleteInode(ctx, id, [] {}); });
}

}  // namespace dcfs

// NOLINTEND(misc-use-internal-linkage)
