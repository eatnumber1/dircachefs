// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
// What the proofs of a create and of an unnamed file (harness_create.cc,
// harness_tmpfile.cc) need beside open_stubs.cc: the making of the file, its
// row, its entry and the reply. Each stub is the contract of the function it is
// linked over: any answer that it may give, failures included.
#include <linux/stat.h>
#include <sys/stat.h>

#include <cstdint>
#include <optional>
#include <string_view>
#include <utility>

#include "absl/base/nullability.h"
#include "absl/functional/function_ref.h"
#include "absl/status/status.h"
#include "absl/status/statusor.h"
#include "absl/types/optional_ref.h"
#include "bedrock/credentials.h"
#include "bedrock/fd.h"
#include "dcfs/backing.h"
#include "dcfs/context.h"
#include "dcfs/dir_cache_fs.h"
#include "dcfs/interruption_point.h"
#include "dcfs/metadata_cache.h"
#include "fusewire/fuse_request.h"
#include "fusewire/fuse_wire.h"
#include "fusewire/proc_dir.h"
#include "tools/parser_proof/io_ghost.h"
#include "tools/parser_proof/make_ghost.h"
#include "tools/parser_proof/open_ghost.h"
#include "tools/parser_proof/proof_only/raw_answer.h"

namespace dcfs {

MakeGhost g_make;

namespace {

template <typename T>
Raw<T> Answer(const void *absl_nonnull name, const T &value) {
  if (OpenFails(name)) return {Inlined(AnyErrno()), value};
  return {Inlined(0), value};
}

// The new file has its row, and no hold's yet (but that of an open one that a
// link behind dcfs gave the name).
NewChild Made(uint64_t links) {
  g_make.made = true;
  if (!g_open.exists) {
    // A new row is a mutation's (RecordChild).
    g_open.exists = true;
    g_open.mutation_row = true;
    g_open.links_there = g_open.links = links;
    MayRecordAttrs();
    Committed(false);
  }
  return {.id = g_open.id, .stx = AnyStatx()};
}

EntryReply Entry(InodeId id) {
  Check(id == g_open.id, "entry-inode");
  Check(g_open.held ||
            (g_make.only_reads && (g_open.mark_gone || g_make.needs_no_row)),
        "entry-before-the-hold");
  EntryReply entry;
  entry.nodeid = static_cast<uint64_t>(id);
  entry.attr.st_mode = S_IFREG;
  return entry;
}

}  // namespace

// NOLINTBEGIN(misc-use-internal-linkage): the linker resolves the names that
// are given by `__asm__`. (`void *`: DirCacheFS, whose members these are.)
Raw<NewChild>
MakeChild(void *absl_nonnull, Request &, InodeId, std::string_view, absl::FunctionRef<absl::Status(const FileDescriptor &)>, const FuseRequest *absl_nullable, bool) __asm__(
    "_ZN4dcfs10DirCacheFS11CreateChildERNS_7RequestElNSt3__117basic_string_v"
    "iewIcNS3_11char_traitsIcEEEEN4absl12lts_2026081711FunctionRefIFNS9_6Sta"
    "tusERKN7bedrock14FileDescriptorEEEEPKNS_11FuseRequestEb");
Raw<NewChild> MakeChild(void *absl_nonnull, Request &, InodeId,
                        std::string_view,
                        absl::FunctionRef<absl::Status(const FileDescriptor &)>,
                        const FuseRequest *absl_nullable, bool writable) {
  g_make.said_writable = writable;
  if (OpenFails("create")) {
    return {Inlined(AnyErrno()), {}};
  }
  return {Inlined(0), Made(/*links=*/1)};
}
Raw<CachedAttr> RowOfParent(void *absl_nonnull, InodeId) __asm__(
    "_ZN4dcfs10DirCacheFS11RequireAttrEl");
Raw<CachedAttr> RowOfParent(void *absl_nonnull, InodeId) {
  return Answer("no-parent", CachedAttr{});
}
// The file's own row, which is there: its delete was refused.
Raw<CachedAttr> OwnRow(Context &,
                       InodeId id) __asm__("_ZN4dcfs7GetAttrERNS_7ContextEl");
Raw<CachedAttr> OwnRow(Context &, InodeId id) {
  Check(id == g_open.id, "row-inode");
  CachedAttr row;
  row.fuse_gen = Any32("generation");
  if (OpenFails("own-row")) {
    g_make.generation = -1;
    return {Inlined(AnyDatabaseError()), row};
  }
  g_make.generation = int64_t{row.fuse_gen};
  return {Inlined(0), row};
}
Raw<EntryReply>
EntryOfCreate(void *absl_nonnull, Request &, InodeId id, const struct statx &, absl::optional_ref<const struct statx>) __asm__(
    "_ZN4dcfs10DirCacheFS16EntryAfterPhase2ERNS_7RequestElRK5statxN4absl12lt"
    "s_2026081712optional_refIS4_EE");
Raw<EntryReply> EntryOfCreate(void *absl_nonnull, Request &, InodeId id,
                              const struct statx &,
                              absl::optional_ref<const struct statx>) {
  return Answer("entry", Entry(id));
}
Raw<EntryReply>
EntryOfTmpfile(void *absl_nonnull, Request &, InodeId id, std::optional<InterruptionPoint>) __asm__(
    "_ZN4dcfs10DirCacheFS8EntryForERNS_7RequestElNSt3__18optionalINS_17Inter"
    "ruptionPointEEE");
Raw<EntryReply> EntryOfTmpfile(void *absl_nonnull, Request &, InodeId id,
                               std::optional<InterruptionPoint>) {
  return Answer("entry", Entry(id));
}
// absl::StatusOr<FileDescriptor> (open_stubs.cc, RawFd).
RawFd OpenParent(Context &, Request &, InodeId,
                 int) __asm__("_ZN4dcfs8OpenNodeERNS_7ContextERNS_7RequestEli");
RawFd OpenParent(Context &, Request &, InodeId, int) {
  return NewFd("open-parent");
}
RawFd MakeUnnamed(Context &, Request &, const Credentials &, const int &parent, int, uint32_t) __asm__(
    "_ZN4dcfs9TmpfileAtERNS_7ContextERNS_"
    "7RequestERKN7bedrock11CredentialsERKNS4_"
    "14FileDescriptorEij");
RawFd MakeUnnamed(Context &, Request &, const Credentials &, const int &parent,
                  int, uint32_t) {
  CheckIsOpen(parent);
  return NewFd("make-unnamed");
}
Raw<NewChild> RecordUnnamed(Context &, Request &, const int &fd) __asm__(
    "_ZN4dcfs13RecordTmpfileERNS_7ContextERNS_"
    "7RequestERKN7bedrock14FileDescriptor"
    "E");
Raw<NewChild> RecordUnnamed(Context &, Request &, const int &fd) {
  CheckIsOpen(fd);
  g_make.said_writable = true;
  if (OpenFails("record-unnamed")) {
    return {Inlined(AnyErrno()), {}};
  }
  return {Inlined(0), Made(/*links=*/0)};
}
// NOLINTEND(misc-use-internal-linkage)

// The row goes, and with it its hold's (ON DELETE CASCADE). It is there: only
// the undoing of an unnamed file that has its row deletes one here. So a
// refused delete is the database's failure, and never the NotFound of a row
// that is gone already (RequireInode's).
absl::Status DeleteInode(Context &, InodeId id) {
  Check(id == g_open.id, "delete-inode");
  Check(!g_open.kernel.registered, "deleted-while-open");
  if (OpenFails("delete")) {
    g_make.delete_refused = true;
    return AnyDatabaseError();
  }
  g_make.deleted = true;
  DropRows();
  Committed(false);
  return absl::OkStatus();
}

// The kernel has a lookup of each inode that a reply names
// (LifetimeTable::EntryReplied).
template <>
absl::StatusOr<DaemonLifetimes::Effects> DaemonLifetimes::Step(Input input) {
  EntryReplied replied = std::get<EntryReplied>(input);
  Check(replied.id == g_open.id, "replied-inode");
  ++lookups_[replied.id];
  return Effects{};
}

// NOLINTBEGIN(readability-convert-member-functions-to-static): members of a
// class of dcfs's own.
absl::StatusOr<Credentials> FuseRequest::Caller(const ProcDir &) const {
  if (OpenFails("caller")) return AnyErrno();
  return Credentials{.uid = 0, .gid = 0, .groups = {}, .capabilities = {}};
}
absl::Status FuseRequest::ReplyCreate(const EntryReply &entry,
                                      const OpenReply &open) {
  Check(std::cmp_equal(entry.nodeid, g_open.id), "reply-inode");
  // The kernel may write from the reply on.
  Check(!g_make.said_writable || g_open.marked, "replied-before-the-mark");
  return ReplyOpen(open);
}
// NOLINTEND(readability-convert-member-functions-to-static)

}  // namespace dcfs
