// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
// The edge of dcfs for the proofs of the requests that answer with an entry
// (harness_link.cc), beside names_stubs.cc: the reads for the reply, the reply,
// and what dcfs notes of the object in memory. Each stub is the contract of the
// function it is linked over.
#include <linux/stat.h>
#include <sys/stat.h>

#include <cstddef>
#include <cstdint>
#include <ctime>
#include <string_view>
#include <variant>

#include "absl/base/nullability.h"
#include "absl/base/thread_annotations.h"
#include "absl/status/status.h"
#include "absl/status/status_macros.h"
#include "absl/status/statusor.h"
#include "absl/time/time.h"
#include "absl/types/optional_ref.h"
#include "bedrock/credentials.h"
#include "bedrock/fd.h"
#include "dcfs/backing.h"
#include "dcfs/context.h"
#include "dcfs/dir_cache_fs.h"
#include "dcfs/metadata_cache.h"
#include "dcfs/testonly/assert_may_wait_for_disk.h"
#include "fusewire/caller.h"
#include "fusewire/fuse_request.h"
#include "fusewire/fuse_wire.h"
#include "fusewire/proc_dir.h"
#include "ringwork/co.h"
#include "tools/parser_proof/io_ghost.h"
#include "tools/parser_proof/names_ghost.h"

namespace dcfs {

// NOLINTBEGIN(misc-use-internal-linkage): the linker resolves the names that
// are given by `__asm__`.

// A read of an object that the kernel may store to: nothing is recorded.
absl::StatusOr<struct statx> StatNode(Context &, Request &, InodeId id) {
  Check(!g_names.in_flight && g_names.transactions == 0, "stat-early");
  size_t at = PlaceOf(id);
  Check(at < kObjects && !g_names.objects[at].open, "stat-inode");
  if (Either("stat") || !g_names.db.rows[at].present) {
    MayForget(id);
    return ToldOfTheUnnamed(AnyErrno());
  }
  return StatxOf(id);
}
absl::StatusOr<struct statx> ReadAttrsFromFd(Context &, Request &, InodeId id,
                                             const FileDescriptor &fd) {
  Check(!g_names.in_flight && g_names.transactions == 0, "stat-early");
  CheckIsOpen(id, fd);
  if (Either("stat-open")) return ToldOfTheUnnamed(AnyErrno());
  return StatxOf(id);
}

// A read of attributes that are not known. How it reads, by a descriptor that
// is held or not, is for harness_readlink.cc (ATTRIBUTES), and so is the wait:
// here any read may fail, and one that does not may be recorded, but of an
// object that is open, whose attributes are never recorded.
co::Co<absl::StatusOr<ReplyAttr>> DirCacheFS::ReadAttr(Request &request,
                                                       InodeId id,
                                                       ReplyAttr /*current*/) {
  AssertMayWaitForDisk();
  co_return [&]() ABSL_EXCLUSIVE_LOCKS_REQUIRED(
                kMayWaitForDisk) -> absl::StatusOr<ReplyAttr> {
    struct statx stx{};
    size_t at = PlaceOf(id);
    if (at < kObjects && g_names.objects[at].open) {
      Check(!g_names.in_flight && g_names.transactions == 0, "stat-early");
      if (Either("stat-open")) return ToldOfTheUnnamed(AnyErrno());
      stx = StatxOf(id);
    } else {
      absl::Status refreshed = RefreshAttrs(ctx_, request, id, &stx);
      if (stx.stx_mask == 0) return refreshed;
    }
    ASSIGN_OR_RETURN(CachedAttr row, RequireAttr(id));
    return WithStatxLogged(id, row, stx);
  }();
}

// The server's check of the caller, before anything is done.
absl::Status AccessAs(Context &, Request &, const Credentials &, InodeId id,
                      int, absl::optional_ref<const FileDescriptor>) {
  Check(!g_names.in_flight && !g_names.asked, "access-late");
  Check(id == kIds[g_names.directory[0]], "access-inode");
  if (Either("access")) {
    MayForget(id);
    return Told(AnyErrno());
  }
  return absl::OkStatus();
}

// A set of dcfs lets the object go. It has a name then, which it must know to
// have: without one, its row goes with its last lookup.
size_t EraseFromSet(const void *absl_nonnull set, const InodeId &id) __asm__(
    "_ZN4absl12lts_2026081718container_internal12raw_hash_setINS1_17"
    "FlatHashSetPolicyIlEEJEE5eraseIlEEmRKl");
size_t EraseFromSet(const void *absl_nonnull set, const InodeId &id) {
  if (g_names.replied || id != kIds[kDestination]) return 0;
  Check(g_names.done, "named-too-early");
  if (g_names.taken_from[0] == nullptr) {
    g_names.taken_from[0] = set;
  } else if (g_names.taken_from[0] != set) {
    g_names.taken_from[1] = set;
  }
  return Either("in-the-set") ? 1 : 0;
}
// (The refused deletes, which are a table: PendingDeletes::Drop.)
void DropRefused(const void *absl_nonnull deletes,
                 InodeId id) __asm__("_ZN4dcfs14PendingDeletes4DropEl");
void DropRefused(const void *absl_nonnull deletes, InodeId id) {
  EraseFromSet(deletes, id);
  if (id == kIds[kDestination]) {
    g_names.objects[kDestination].to_be_deleted = false;
  }
}

// A link of an object that has no row any more (DirCacheFS::removed_), which
// the harness has none of.
absl::Status
LinkRemoved(const void *absl_nonnull, Request &, FuseRequest &, InodeId, InodeId, std::string_view) __asm__(
    "_ZN4dcfs10DirCacheFS11LinkRemovedERNS_7RequestERNS_11FuseRequestEllNSt3"
    "__117basic_string_viewIcNS5_11char_traitsIcEEEE");
absl::Status LinkRemoved(const void *absl_nonnull, Request &, FuseRequest &,
                         InodeId, InodeId, std::string_view) {
  Check(false, "link-of-a-removed-object");
  return AnyErrno();
}

// Asked only with names in mountpoints=, of which the harness has none.
absl::StatusOr<bool> KnownOutside(Context &, InodeId) {
  Check(false, "outside-without-names");
  return AnyErrno();
}

// Whether the kernel may write to it with no request.
bool KernelMayWrite(const void *absl_nonnull, InodeId id) __asm__(
    "_ZNK4dcfs10DirCacheFS14KernelMayWriteEl");
bool KernelMayWrite(const void *absl_nonnull, InodeId id) {
  size_t at = PlaceOf(id);
  Check(at < kObjects, "other-inode");
  return g_names.objects[at].written;
}

bool OwnerMayChange(const void *absl_nonnull, Request &, const CachedAttr &) __asm__(
    "_ZNK4dcfs10DirCacheFS21OwnerMayShowOtherwiseERNS_7RequestERKNS_10Cached"
    "AttrE");
bool OwnerMayChange(const void *absl_nonnull, Request &, const CachedAttr &) {
  return g_names.owner_may_change;
}

// What dcfs says of a reply that it could not record, or whose times are none:
// warnings, on which nothing depends.
bool MayWarnUncached(Context &) { return Either("may-warn"); }
void AnswerUnrecorded(Context &, InodeId, std::string_view,
                      const absl::Status &) {}
void LogBadTimes(const void *absl_nonnull, InodeId, const ReplyAttr &) __asm__(
    "_ZN4dcfs10DirCacheFS11LogBadTimesElRKNS_9ReplyAttrE");
void LogBadTimes(const void *absl_nonnull, InodeId, const ReplyAttr &) {}

// The real one (dcfs/time_convert.cc), but for the text of its error.
absl::StatusOr<absl::Time> TimeOf(const struct timespec &ts) __asm__(
    "_ZN4dcfs12FromTimespecERK8timespec");
absl::StatusOr<absl::Time> TimeOf(const struct timespec &ts) {
  if (ts.tv_nsec < 0 || ts.tv_nsec >= int64_t{kNoTime}) {
    return absl::Status(absl::StatusCode::kInvalidArgument, "");
  }
  return absl::FromUnixSeconds(ts.tv_sec) + absl::Nanoseconds(ts.tv_nsec);
}

// The entry of a boundary's stub, or of a directory that dcfs is mounted over:
// the harness has none of either.
absl::StatusOr<EntryReply> StubEntry(
    const void *absl_nonnull, Request &,
    InodeId) __asm__("_ZN4dcfs10DirCacheFS9StubEntryERNS_7RequestEl");
absl::StatusOr<EntryReply> StubEntry(const void *absl_nonnull, Request &,
                                     InodeId) {
  Check(false, "entry-of-a-stub");
  return AnyErrno();
}
absl::StatusOr<EntryReply> MountpointEntry(
    const void *absl_nonnull, Request &,
    InodeId) __asm__("_ZN4dcfs10DirCacheFS15MountpointEntryERNS_7RequestEl");
absl::StatusOr<EntryReply> MountpointEntry(const void *absl_nonnull, Request &,
                                           InodeId) {
  Check(false, "entry-of-a-mountpoint");
  return AnyErrno();
}

absl::Status ReplyWithEntry(const EntryReply &entry) {
  Check(!g_names.replied, "a-second-reply");
  Check(!g_names.in_flight && g_names.transactions == 0, "reply-too-early");
  Check(g_names.done, "entry-of-nothing");
  InodeId id = static_cast<InodeId>(entry.nodeid);
  Check(id == (g_names.unnamed ? kIds[kDestination] : g_names.holds[0]),
        "entry-of-another");
  Check(!g_names.unnamed || g_names.member_of == 2, "not-a-member-yet");
  const Object &object = g_names.objects[kDestination];
  Check(S_ISDIR(entry.attr.st_mode) == object.is_dir, "entry-kind");
  if (entry.attr_timeout > absl::ZeroDuration()) {
    // The kernel answers from these for as long as nothing drops them.
    Check(!object.written, "kept-though-written-unseen");
    Check(!object.suspect, "kept-though-suspect");
    Check(!object.no_times, "kept-though-no-time");
    Check(!g_names.owner_may_change, "kept-though-another-owner");
    Check(
        entry.attr.st_size == kReadAfter && entry.attr.st_nlink == object.links,
        "entry-old");
  }
  g_names.replied = true;
  g_names.entry_replied = true;
  if (Either("reply")) return AnyErrno();
  g_names.entry_sent = true;
  return absl::OkStatus();
}

// NOLINTBEGIN(readability-convert-member-functions-to-static): members of a
// class of dcfs's own.
absl::Status FuseRequest::ReplyEntry(const EntryReply &entry) {
  return ReplyWithEntry(entry);
}
// NOLINTEND(readability-convert-member-functions-to-static)

// The kernel's count of its lookups: one more for each entry that it got.
using Lifetimes = DaemonLifetimes;
absl::StatusOr<Lifetimes::Effects>
CountLookup(Lifetimes &, Lifetimes::Input) __asm__(
    "_ZN4dcfs13LifetimeTableIN7bedrock14FileDescriptorENS_10CachedAttrEE4S"
    "tepENSt3__17variantIJNS4_12EntryRepliedENS4_17WritableOpenBeganENS4_1"
    "2RowGivenBackENS4_11RecordNamedENS4_12LastReleasedENS4_10HoldResultEN"
    "S4_7RetiredENS4_6ForgotENS4_11ForgotBatchENS4_13TmpfileUndoneENS4_9De"
    "stroyedEEEE");
absl::StatusOr<Lifetimes::Effects> CountLookup(Lifetimes &,
                                               Lifetimes::Input input) {
  Check(std::holds_alternative<Lifetimes::EntryReplied>(input), "lookup-kind");
  Check(g_names.entry_sent && !g_names.lookup_counted, "lookup-not-of-a-reply");
  g_names.lookup_counted = true;
  return Lifetimes::Effects{};
}

// The members of fusewire's Caller, linked over by name: this file opens no
// namespace of another project.
bool IsShownAProgram(const fusewire::Caller &, const ProcDir &) __asm__(
    "_ZNK8fusewire6Caller15IsShownAProgramERKN4dcfs7ProcDirE");
bool IsShownAProgram(const fusewire::Caller &, const ProcDir &) {
  Check(g_names.asked && (!g_names.in_flight || g_names.opens_what_it_makes),
        "ask-early");
  return g_names.by_a_program;
}

// NOLINTEND(misc-use-internal-linkage)

}  // namespace dcfs
