// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
// The edge of dcfs for the proof of a CREATE (harness_make.cc), beside
// making_stubs.cc: its syscall, what dcfs has in memory of an open file, and
// the reply. How an open is counted, held and given back (//dcfs:dir_cache_fs,
// CountCreatedOpen, BeginWriting, GiveBackFailedOpen) is not followed: each
// does what it says, or fails. (harness_open_file.cc is of the last two.)
#include <fcntl.h>
#include <sys/stat.h>

#include <cstddef>
#include <cstdint>
#include <optional>
#include <string_view>
#include <utility>

#include "absl/base/nullability.h"
#include "absl/status/status.h"
#include "absl/status/statusor.h"
#include "bedrock/credentials.h"
#include "bedrock/fd.h"
#include "dcfs/backing.h"
#include "dcfs/change_clock.h"
#include "dcfs/context.h"
#include "dcfs/fuse_request.h"
#include "dcfs/metadata_cache.h"
#include "fusewire/fuse_wire.h"
#include "tools/parser_proof/io_ghost.h"
#include "tools/parser_proof/names_ghost.h"
#include "tools/parser_proof/proof_only/raw_answer.h"

// NOLINTBEGIN(misc-use-internal-linkage): the linker resolves the names that
// are given by `__asm__`.

namespace dcfs {

namespace {

Object &Made() { return g_names.objects[kDestination]; }

}  // namespace

// It may do all that the kernel's openat with O_CREAT does where the name held
// nothing (harness_name_steps.cc).
absl::StatusOr<FileDescriptor> CreateAt(
    Context &, Request &, const Mutation &mutation, const Credentials &caller,
    const FileDescriptor &, std::string_view name, int flags, mode_t mode) {
  Check(mode == (S_IFREG | g_names.mode), "make-mode");
  Check(!Made().is_dir && !Made().is_symlink, "make-kind");
  Check(std::cmp_equal(flags, g_names.flags), "create-flags");
  absl::Status made = MakeObject(mutation, caller, name);
  if (!made.ok()) return made;
  return FileDescriptor();
}

// Asked only of a file that something behind dcfs made, which is not covered:
// nothing is there that can be opened.
absl::StatusOr<FileDescriptor> OpenFileAt(Context &, Request &,
                                          const Mutation &mutation,
                                          const Credentials &caller,
                                          const FileDescriptor &,
                                          std::string_view name, int flags,
                                          bool kill_suidgid) {
  CheckIsUnder(mutation, {kIds[g_names.directory[0]]});
  Check(g_names.asked && !g_names.done && !g_names.by_a_program,
        "open-what-is-there");
  Check(caller.uid == g_names.caller && name == "a", "open-another");
  Check(std::cmp_equal(flags, g_names.flags) && (flags & O_EXCL) == 0,
        "open-what-is-there-flags");
  Check(kill_suidgid == g_names.kill_suidgid, "open-what-is-there-kill");
  return RefusedSyscall();
}

// absl::StatusOr<std::optional<int32_t>> as it lies in memory. (The destructor
// has it returned as that is: in memory, not in registers.)
struct RawCounted {
  uintptr_t status = 1;
  std::optional<int32_t> backing_id;
  RawCounted() = default;
  RawCounted(const RawCounted &) = default;
  RawCounted(RawCounted &&) = default;
  RawCounted &operator=(const RawCounted &) = default;
  RawCounted &operator=(RawCounted &&) = default;
  // NOLINTNEXTLINE(modernize-use-equals-default): it must not be trivial.
  ~RawCounted() {}
};
RawCounted
CountOpen(const void *absl_nonnull, Request &, InodeId id, int flags, bool joins) __asm__(
    "_ZN4dcfs10DirCacheFS16CountCreatedOpenERNS_7Request"
    "Elib");
RawCounted CountOpen(const void *absl_nonnull, Request &, InodeId id, int flags,
                     bool joins) {
  Check(id == kIds[kDestination] && !joins, "open-inode");
  Check(std::cmp_equal(flags, g_names.flags), "open-flags");
  Check(!g_names.in_flight && g_names.transactions == 0, "open-early");
  Check(!Made().open, "a-second-open");
  RawCounted counted;
  // The file is opened by its handle.
  if (Either("open-made") || !g_names.db.rows[kDestination].present) {
    MayForget(id);
    counted.status = Inlined(AnyErrno());
    return counted;
  }
  if (Either("passthrough")) counted.backing_id = kBackingId;
  g_names.passthrough = counted.backing_id.has_value();
  Made().open = true;
  return counted;
}

namespace {

// The database says that it knows nothing of the new file for as long as it is
// open. (dcfs/dir_cache_fs_opens.cc, HoldCreatedOpen, asks one or the other of
// the two below, and is so small that the compiler puts it into Create.)
absl::Status Hold(InodeId id, bool writable) {
  Check(id == kIds[kDestination] && Made().open && !Made().held, "hold-inode");
  Check(writable == ((g_names.flags & O_ACCMODE) != O_RDONLY), "hold-writable");
  Check(!g_names.in_flight && g_names.transactions == 0, "hold-early");
  // The kernel gets the file to store to with the reply, not before.
  // An open for reading may go on without its record, which leaves the row.
  // What fails may still be on the disk.
  bool fails = Fails("hold");
  bool unrecorded = !fails && !writable && Either("unrecorded");
  NamesDatabase before = g_names.db;
  Row &row = g_names.db.rows[kDestination];
  row.known = false;
  row.held = true;
  row.held_written = row.held_written || writable;
  if (fails || unrecorded) {
    FailedCommit(before);
  } else {
    Committed(false);
  }
  if (fails) return ToldOfTheUnnamed(AnyErrno());
  Made().unseen = true;
  Made().written = Made().written || writable;
  Made().held = true;
  g_names.ever_held = true;
  Made().unrecorded = unrecorded;
  CheckTheNamesAreTrue();
  return absl::OkStatus();
}

}  // namespace

// Proved with the open (harness_open_file.cc). It joins the hold of a file that
// was open already, which is not covered.
absl::Status
HoldToRead(const void *absl_nonnull, const AnswerMark &, InodeId id, bool joins) __asm__(
    "_ZN4dcfs9FileHolds14HoldForReadingERKNS_10AnswerMarkElb");
absl::Status HoldToRead(const void *absl_nonnull, const AnswerMark &,
                        InodeId id, bool joins) {
  Check(!joins, "joined");
  return Hold(id, false);
}

absl::Status
BeginToWrite(const void *absl_nonnull, const AnswerMark &, InodeId id) __asm__(
    "_ZN4dcfs10DirCacheFS12BeginWritingERKNS_10AnswerMarkEl");
absl::Status BeginToWrite(const void *absl_nonnull, const AnswerMark &,
                          InodeId id) {
  return Hold(id, true);
}

// (`row`: a DirCacheFS::HoldRow, kMaybeWritten.)
void GiveBackOpen(const void *absl_nonnull, Request &, const AnswerMark &, InodeId id, bool writable, int row) __asm__(
    "_ZN4dcfs10DirCacheFS18GiveBackFailedOpenERNS_7RequestERKNS_10AnswerMarkEl"
    "bNS0_7HoldRowE");
void GiveBackOpen(const void *absl_nonnull, Request &, const AnswerMark &,
                  InodeId id, bool writable, int row) {
  Check(id == kIds[kDestination] && Made().open, "give-back-inode");
  Check(writable == ((g_names.flags & O_ACCMODE) != O_RDONLY),
        "give-back-writable");
  Check(row == 1, "give-back-hold");
  Made().open = false;
  Made().held = false;
}

uint64_t SampleWriteError(const Context &, InodeId) { return 0; }

// The table of the opens gets this one, in memory that its value fits.
constexpr size_t kOpenFileBytes = 128;
struct PreparedOpen {
  void *absl_nonnull slot;
  bool inserted;
};
namespace {
alignas(std::max_align_t) char g_open_file[kOpenFileBytes];
}  // namespace
PreparedOpen
PrepareOpen(const void *absl_nonnull, const uint64_t &handle) __asm__(
    "_ZN4absl12lts_2026081718container_internal12raw_hash_setINS1_17FlatHa"
    "shMapPolicyImN4dcfs8OpenFileEEEJEE22find_or_prepare_inser"
    "tImEENSt3__14pairIPNS1_13map_slot_typeImS5_EEbEERKT_");
PreparedOpen PrepareOpen(const void *absl_nonnull, const uint64_t &handle) {
  Check(Made().held && handle != 0, "handle-early");
  g_names.handle = handle;
  return {.slot = &g_open_file, .inserted = true};
}

// NOLINTBEGIN(readability-convert-member-functions-to-static): a member of a
// class of dcfs's own.
absl::Status FuseRequest::ReplyCreate(const EntryReply &entry,
                                      const OpenReply &open) {
  Check(open.fh != 0 && open.fh == g_names.handle, "reply-handle");
  Check(Made().open && Made().held, "reply-not-open");
  Check(open.backing_id.has_value() == g_names.passthrough, "reply-backing");
  if (g_names.passthrough) {
    Check(open.backing_id == kBackingId, "reply-backing-id");
  }
  return ReplyWithEntry(entry);
}
// NOLINTEND(readability-convert-member-functions-to-static)

}  // namespace dcfs

// NOLINTEND(misc-use-internal-linkage)
