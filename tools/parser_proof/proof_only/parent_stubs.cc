// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
// The edge of dcfs for the proof of how it finds a directory's parent
// (harness_parent_of.cc): the open of the directory, the backing filesystem's
// calls, and the statements that read and write rows. Each stub is the contract
// of the function it is linked over: any answer that it may give, failures
// included, and its change of the ghost (parent_ghost.h).
//
// What is taken for true:
// - The directory that is asked about opens as its row says, or its row cannot
//   be read. The other ways that its open may go are harness_open_node.cc's:
//   each ends the request with an error, as a row that cannot be read does.
// - ".." of a directory is the one that it is in, on the same filesystem; there
//   two directories that are there have two inode numbers.
// - UpsertInode gives the row of the object that has the handle, inode number,
//   generation and birth time that it is given, or makes one, never the root's
//   (dcfs/metadata_cache.h; its statements are not run here). It may drop other
//   rows, stale ones of the same inode number, and one that it makes may be a
//   removed object's, back under its old nodeid: neither changes what is
//   proved.

#include <fcntl.h>
#include <linux/fs.h>
#include <linux/stat.h>
#include <sys/stat.h>

#include <cstdint>
#include <ctime>
#include <memory>
#include <optional>
#include <span>
#include <string_view>

#include "absl/base/nullability.h"
#include "absl/functional/function_ref.h"
#include "absl/status/status.h"
#include "absl/status/statusor.h"
#include "absl/time/time.h"
#include "bedrock/backing_syscalls.h"
#include "bedrock/fd.h"
#include "bedrock/ioctl_requests.h"  // IWYU pragma: keep
#include "bedrock/proof/crucible.h"
#include "bedrock/sqlite.h"
#include "dcfs/backing.h"
#include "dcfs/backing_filesystem.h"
#include "dcfs/context.h"
#include "dcfs/file_handle.h"
#include "dcfs/handle_identity.h"
#include "dcfs/interruption_point.h"
#include "dcfs/ioctl_allowing_o_path.h"
#include "dcfs/metadata_cache.h"
#include "dcfs/mount_fds.h"
#include "tools/parser_proof/io_ghost.h"
#include "tools/parser_proof/parent_ghost.h"
#include "tools/parser_proof/proof_only/raw_answer.h"

namespace dcfs {

ParentGhost g_parent;

namespace {

constexpr int kAskedFd = 100;
constexpr int kAboveFd = 101;
constexpr uint64_t kAskedIno = 21;
constexpr int kAskedHandleType = 2;
constexpr int kHandleType = 1;
constexpr uint8_t kHandleByte = 7;

// A descriptor is its number alone (bedrock/fd.h).
FileDescriptor Descriptor(int number) {
  FileDescriptor fd;
  static_assert(sizeof(fd) == sizeof(number));
  *reinterpret_cast<int *>(&fd) = number;
  return fd;
}
int NumberOf(const FileDescriptor &fd) {
  return *reinterpret_cast<const int *>(&fd);
}
void CheckIsAbove(const FileDescriptor &fd) {
  Check(NumberOf(fd) == kAboveFd, "another-directory");
}

// A call that may wait for a disk: none in a transaction.
void AsksTheBacking() {
  Check(!g_parent.in_transaction, "disk-in-a-transaction");
  g_parent.asked = true;
}
// What is for an open that goes another way.
void NotReached() { Check(false, "another-way-of-the-open"); }
// A statement about the row of the directory above.
void Writes(InodeId id) {
  Check(id == kFoundRow && g_parent.row.written, "another-row");
  Check(g_parent.in_transaction, "write-outside-a-transaction");
}

}  // namespace

// --- The backing filesystem -------------------------------------------------

absl::StatusOr<FileDescriptor> FileHandle::Open(const MountFds &, mode_t,
                                                int flags) const {
  AsksTheBacking();
  Check(handle_type == kAskedHandleType && (flags & O_DIRECTORY) != 0,
        "open-of-another");
  return Descriptor(kAskedFd);
}
absl::StatusOr<FileDescriptor> FileHandle::OpenQuietly(const MountFds &,
                                                       int) const {
  Check(handle_type != kAskedHandleType, "another-way-of-the-open");
  return AnyErrno();
}

}  // namespace dcfs

namespace bedrock {

absl::StatusOr<FileDescriptor> BackingOpenat(DirFd dir, std::string_view name,
                                             int flags, mode_t) {
  dcfs::AsksTheBacking();
  // What dcfs reads of the directory above, it reads from here on.
  dcfs::g_parent.read_after = dcfs::g_parent.snapshots;
  dcfs::Check(dcfs::NumberOf(*dir.descriptor()) == dcfs::kAskedFd &&
                  (flags & O_DIRECTORY) != 0,
              "openat-in-another");
  dcfs::Check(name == "..", "not-the-parent");
  if (dcfs::Either("openat")) return dcfs::AnyErrno();
  return dcfs::Descriptor(dcfs::kAboveFd);
}

}  // namespace bedrock

namespace dcfs {

absl::StatusOr<FileHandle> FileHandle::FromFd(const FileDescriptor &fd) {
  AsksTheBacking();
  CheckIsAbove(fd);
  if (Either("handle")) return AnyErrno();
  FileHandle handle;
  handle.handle_type = kHandleType;
  handle.bytes.push_back(kHandleByte);
  return handle;
}

absl::StatusOr<uint64_t> ReadGeneration(const FileDescriptor &fd, mode_t mode) {
  AsksTheBacking();
  CheckIsAbove(fd);
  Check(S_ISDIR(mode), "generation-mode");
  if (Either("generation")) return AnyErrno();
  return g_parent.gen;
}

// (Of a handle that holds it.)
absl::StatusOr<HandleIdentity> ReadHandle(HandleFormat,
                                          const FileHandle &handle) {
  Check(g_parent.derived, "generation-in-no-handle");
  Check(handle.handle_type == kHandleType && handle.bytes.size() == 1 &&
            handle.bytes.front() == kHandleByte,
        "generation-of-another");
  return HandleIdentity{.generation = static_cast<uint32_t>(g_parent.gen)};
}

template <>
absl::Status IoctlAllowingOPath<FS_IOC_GETFLAGS>(const FileDescriptor &fd,
                                                 int *absl_nonnull arg) {
  AsksTheBacking();
  CheckIsAbove(fd);
  Check(g_parent.has_casefold_directories, "flags-that-it-has-not");
  if (Either("flags")) return AnyErrno();
  g_parent.told_flags = true;
  *arg = g_parent.flags;
  return absl::OkStatus();
}

// NOLINTBEGIN(misc-use-internal-linkage): the linker resolves the names that
// are given by `__asm__`.
// absl::StatusOr<struct statx> as it lies in memory (io_stubs.cc, RawStat).
struct RawStatx {
  uintptr_t status;
  struct statx value;
};
RawStatx AnyStatx(DirFd, std::string_view, int, unsigned int) __asm__(
    "_ZN7bedrock12BackingStatxENS_5DirFdENSt3__117basic_string_viewIcNS1_11ch"
    "ar_traitsIcEEEEij");
RawStatx AnyStatx(DirFd fd, std::string_view path, int flags, unsigned int) {
  AsksTheBacking();
  Check(path.empty() && flags == AT_EMPTY_PATH, "statx-of-a-path");
  RawStatx raw = {.status = Inlined(0), .value = {}};
  if (NumberOf(*fd.descriptor()) == kAskedFd) {
    raw.value.stx_ino = kAskedIno;
    raw.value.stx_mode = S_IFDIR;
    return raw;
  }
  CheckIsAbove(*fd.descriptor());
  raw.value.stx_ino = g_parent.ino;
  raw.value.stx_attributes = g_parent.attributes;
  raw.value.stx_mode = S_IFDIR;
  if (Either("statx")) raw.status = Inlined(AnyErrno());
  return raw;
}

// The errno of an error that dcfs makes, which nothing here reads.
void KeepPayload(void *absl_nonnull, std::string_view, const void *absl_nonnull) __asm__(
    "_ZN4absl12lts_2026081715status_internal9StatusRep10SetPayloadENSt3__"
    "117basic_string_viewIcNS3_11char_traitsIcEEEENS0_4CordE");
void KeepPayload(void *absl_nonnull, std::string_view,
                 const void *absl_nonnull) {}

// --- The cache --------------------------------------------------------------

// All or nothing: BEGIN, `body` and COMMIT may fail, and a failure leaves the
// row as it was. A power cut may leave the database as it is at the commit.
absl::Status
AnyTransaction(sqlite3::Connection &, absl::FunctionRef<absl::Status()> body, sqlite3::Durability) __asm__(
    "_ZN7bedrock7sqlite310Connection11TransactionEN4absl12lts_2026081711"
    "FunctionRefIFNS3_6StatusEvEEENS0_10DurabilityE");
absl::Status AnyTransaction(sqlite3::Connection &,
                            absl::FunctionRef<absl::Status()> body,
                            sqlite3::Durability) {
  Check(!g_parent.in_transaction, "nested");
  if (Either("begin")) return AnyErrno();
  g_parent.in_transaction = true;
  absl::Status status = body();
  g_parent.in_transaction = false;
  if (!status.ok()) {
    g_parent.row = {};
    return status;
  }
  const ParentRow &row = g_parent.row;
  Check(row.written && row.is_directory, "committed-though-incomplete");
  Check(!row.made || row.dirty, "a-new-row-not-dirty");
  Check(!row.known || !g_parent.overlapped, "known-though-overlapped");
  Check(!row.known || !g_parent.unseen, "known-though-stored-to");
  Check(!row.known || g_parent.times_are_times, "known-without-times");
  if (Either("commit")) {
    g_parent.row = {};
    return AnyErrno();
  }
  return absl::OkStatus();
}
// NOLINTEND(misc-use-internal-linkage)

absl::Status CheckInterrupted(Context &, const Request &, InterruptionPoint) {
  Check(g_parent.snapshots == 0 && !g_parent.asked, "interrupted-late");
  if (!Either("interrupted")) return absl::OkStatus();
  g_parent.interrupted = true;
  return AnyErrno();
}

absl::StatusOr<std::optional<InodeId>> CachedParentOf(Context &, InodeId dir) {
  Check(dir == kAsked, "parent-of-another");
  if (Either("cached-parent")) return AnyErrno();
  if (!g_parent.has_row) return absl::Status(absl::StatusCode::kNotFound, "");
  if (!g_parent.named) return std::nullopt;
  return kCachedParent;
}

// Numbered as they are taken: dcfs takes one, and its open of the directory
// another.
CacheFill BeginFill(const Context &) {
  ++g_parent.snapshots;
  return {.seq = g_parent.snapshots};
}

absl::StatusOr<AttrAndHandle> GetAttrAndHandle(Context &, InodeId id) {
  Check(id == kAsked, "open-of-another");
  // No errno of the kernel's (bedrock/sqlite.cc:Sqlite3ErrorCodeToCanonical).
  if (Either("get-row")) {
    return absl::Status(absl::StatusCode::kUnavailable, "");
  }
  AttrAndHandle row;
  // No birth time and no times: the bytes behind that are any, not unset.
  CrucibleHavocMemory(&row.attr.btime, sizeof(row.attr.btime));
  CrucibleHavocMemory(&row.attr.times, sizeof(row.attr.times));
  std::construct_at(&row.attr.btime);
  std::construct_at(&row.attr.times);
  row.attr.valid = true;
  row.attr.backing_ino = kAskedIno;
  row.attr.st.st_mode = S_IFDIR;
  row.handle.handle_type = kAskedHandleType;
  return row;
}
absl::Status ReconcileAttrs(Context &, CacheFill, InodeId id,
                            const CachedAttr &, const struct statx &) {
  Check(id == kAsked, "open-of-another");
  return absl::OkStatus();
}
std::optional<absl::Time> KnownBtime(const struct statx &) {
  return std::nullopt;
}
struct timespec BtimeOrZero(std::optional<absl::Time>) { return {}; }
struct timespec BtimeOrZero(const CachedAttr &) { return {}; }
absl::StatusOr<std::optional<NamedIn>> PresentName(Context &, InodeId) {
  NotReached();
  return std::nullopt;
}
absl::StatusOr<FileHandle> FileHandle::FromDirEntry(const FileDescriptor &,
                                                    std::string_view) {
  NotReached();
  return AnyErrno();
}
absl::Status InvalidateInode(Context &, InodeId) {
  NotReached();
  return AnyErrno();
}

absl::StatusOr<CachedAttr> GetAttr(Context &, InodeId id) {
  Check(id == kRootInode, "attributes-of-another");
  if (Either("get-attr")) return AnyErrno();
  CachedAttr attr;
  attr.backing_ino = g_parent.root_ino;
  return attr;
}

// Whichever row it is, what the statx said is written to it as current.
absl::StatusOr<UpsertResult> UpsertInode(Context &, CacheFill,
                                         const FileHandle &handle,
                                         const struct statx &stx, uint64_t gen,
                                         StatOnDisk on_disk, Born born) {
  Check(g_parent.in_transaction, "write-outside-a-transaction");
  Check(!g_parent.is_the_root, "another-row-of-the-root");
  Check(handle.handle_type == kHandleType && handle.bytes.size() == 1 &&
            handle.bytes.front() == kHandleByte && stx.stx_ino == g_parent.ino,
        "row-of-another");
  Check(gen == g_parent.gen, "row-with-another-generation");
  Check(born == Born::kAnywhere, "born-here");
  Check(on_disk == StatOnDisk::kNotKnownToDiffer, "a-directory-with-data");
  if (Either("upsert")) return AnyErrno();
  bool made = Either("made");
  g_parent.row = {.written = true, .made = made, .known = true};
  return UpsertResult{.id = kFoundRow, .fuse_gen = 1, .created = made};
}

bool CanFill(const Context &, CacheFill snapshot, InodeId id) {
  Writes(id);
  // A change that ended before the snapshot, though after a read, is not seen.
  Check(snapshot.seq != 0 && snapshot.seq <= g_parent.read_after,
        "snapshot-after-the-read");
  g_parent.snapshot = snapshot.seq;
  return !g_parent.overlapped;
}
bool MayStoreUnseen(const Context &, InodeId id, mode_t mode) {
  Writes(id);
  Check(S_ISDIR(mode), "unseen-mode");
  return g_parent.unseen;
}
bool StatxTimesAreTimes(const struct statx &stx) {
  Check(stx.stx_ino == g_parent.ino, "times-of-another");
  return g_parent.times_are_times;
}

absl::Status MarkAttrsUnknown(Context &, InodeId id) {
  Writes(id);
  if (Either("mark-unknown")) return AnyErrno();
  g_parent.row.known = false;
  return absl::OkStatus();
}
absl::Status MarkDirty(Context &, std::span<const InodeId> ids,
                       DirtyNeeds needs) {
  Check(ids.size() == 1 && needs == DirtyNeeds::kChanged, "dirty-needs");
  Writes(ids.front());
  if (Either("mark-dirty")) return AnyErrno();
  g_parent.row.dirty = true;
  return absl::OkStatus();
}
absl::Status EnsureDirectory(Context &, InodeId dir) {
  Writes(dir);
  if (Either("ensure-directory")) return AnyErrno();
  g_parent.row.is_directory = true;
  return absl::OkStatus();
}

}  // namespace dcfs
