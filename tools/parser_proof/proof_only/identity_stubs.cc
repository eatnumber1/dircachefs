// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
// The edge of dcfs for the proofs of what reaches an object by its row
// (harness_open_node.cc): the rows and names of the cache, the handles, and the
// backing filesystem's opens and reads. Each stub is the contract of the
// function it is linked over: any answer that it may give, failures included,
// and its change of the ghost (names_ghost.h, identity_ghost.h).
//
// What is taken for true of a backing filesystem that dcfs alone changes:
// - An object that is there has one handle, and while it is there that handle
//   reaches it, or an error, ESTALE too (an inode that cannot be read).
// - It is where the cache has its name, and so are the directories above it. So
//   its name is not absent, and does not lead to another.
// - It keeps its inode number, its generation and its birth time, though the
//   last two may go unread.
// One that is gone may have left its handle to another object: with another
// inode number, generation or birth time, or with none of them different, which
// nobody can tell.

#include <asm-generic/errno.h>
#include <fcntl.h>
#include <linux/stat.h>
#include <sys/stat.h>

#include <cerrno>
#include <cstddef>
#include <cstdint>
#include <ctime>
#include <memory>
#include <optional>
#include <string>
#include <string_view>
#include <utility>

#include "absl/base/nullability.h"
#include "absl/status/status.h"
#include "absl/status/statusor.h"
#include "absl/time/time.h"
#include "bedrock/backing_syscalls.h"
#include "bedrock/fd.h"
#include "bedrock/proof/crucible.h"
#include "bedrock/status.h"
#include "dcfs/backing.h"
#include "dcfs/context.h"
#include "dcfs/file_handle.h"
#include "dcfs/handle_identity.h"
#include "dcfs/metadata_cache.h"
#include "dcfs/mount_fds.h"
#include "ringwork/co.h"
#include "tools/parser_proof/identity_ghost.h"
#include "tools/parser_proof/io_ghost.h"
#include "tools/parser_proof/names_ghost.h"
#include "tools/parser_proof/proof_only/raw_answer.h"

namespace dcfs {

Names g_names;
Identities g_identities;

namespace {

// NotFound, with no text.
absl::Status RowIsMissing() { return {absl::StatusCode::kNotFound, ""}; }

// A statement's failure is not NotFound, which dcfs takes for a row that is not
// there: the one code that would be
// (bedrock/sqlite.cc:Sqlite3ErrorCodeToCanonical), SQLITE_NOTFOUND, no
// statement returns. In sqlite3.c 3.53.4 it is the answer of file controls,
// test controls and virtual tables, of which dcfs has none, and of the
// planner's estimates; a statement takes it for OK (pager_end_transaction,
// databaseIsUnmoved, sqlite3PagerSync, sqlite3BtreeCopyFile,
// whereLoopAddBtreeIndex). The errno that a failure may carry, EIO or ENOMEM,
// is left out: nothing here asks for either.
absl::Status ReadFailed() {
  g_identities.failed = true;
  return {absl::StatusCode::kUnavailable, ""};
}

Row &RowOf(size_t level) { return g_names.db.rows[kWayUp[level]]; }
InodeId IdOf(size_t level) { return kIds[kWayUp[level]]; }

// The level of `id`, or of the root.
size_t LevelOrRoot(InodeId id) {
  size_t level = kRoot;
  for (size_t at = 0; at < kLevels; ++at) {
    if (IdOf(at) == id) level = at;
  }
  Check(level != kRoot || id == kRootInode, "other-inode");
  return level;
}
// The level of `id`, which is not the root's.
size_t LevelOf(InodeId id) {
  Check(id != kRootInode, "the-roots-row");
  return LevelOrRoot(id);
}

// The error of a call that asks the backing about `level`: ESTALE if it is one
// that says so, and anything else if not.
bool IsStale(size_t level) { return level < g_identities.stale; }
absl::Status ErrorOf(size_t level) {
  absl::Status stale = ErrnoToStatus(ESTALE, "");
  if (IsStale(level)) {
    if (level == g_identities.lowest) g_identities.said_stale = true;
    return stale;
  }
  absl::Status error = AnyErrno();
  Assume(CarriedErrno(error) != ESTALE);
  return error;
}
// Whether a call that asks about `level` fails.
bool Fails(size_t level, const void *absl_nonnull name) {
  if (g_identities.replaced && level == g_identities.stale) return false;
  return Either(name);
}
// Whether the way up goes on above `level`, so that what is asked of the cache
// on the way is answered.
bool GoesOnAbove(size_t level) { return level + 1 < g_identities.stale; }

// A descriptor is its number alone (bedrock/fd.h).
FileDescriptor Descriptor(int number) {
  FileDescriptor fd;
  static_assert(sizeof(fd) == sizeof(number));
  *reinterpret_cast<int *>(&fd) = number;
  return fd;
}

// A birth time as it lies in memory (absl/time/time.h): seconds, and quarters
// of a nanosecond. Of the arithmetic that makes one crux's terms grow without
// end, and each time has one such form.
absl::Time TimeOf(const Identity &is) {
  struct Parts {
    uint32_t seconds_low;
    uint32_t seconds_high;
    uint32_t quarters;
  };
  static_assert(sizeof(Parts) == sizeof(absl::Time));
  constexpr uint32_t kQuarters = 4;
  constexpr int kHalf = 32;
  uint64_t seconds = static_cast<uint64_t>(is.btime_seconds);
  absl::Time time;
  *reinterpret_cast<Parts *>(&time) = {
      .seconds_low = static_cast<uint32_t>(seconds),
      .seconds_high = static_cast<uint32_t>(seconds >> kHalf),
      .quarters = is.btime_nanoseconds * kQuarters};
  return time;
}

// Whose handle this is: its first byte says the level.
constexpr int kHandleType = 1;
FileHandle HandleOf(size_t level) {
  FileHandle handle;
  handle.handle_type = kHandleType;
  handle.bytes.push_back(static_cast<uint8_t>(level));
  return handle;
}
// That handle if `same`, or any other: made in one place, whichever it is, so
// that crux has one vector.
FileHandle HandleThatIs(bool same, size_t level) {
  FileHandle handle;
  handle.handle_type = static_cast<int>(Any32("handle-type"));
  handle.bytes.push_back(static_cast<uint8_t>(Any32("handle-byte")));
  Assume(same == (handle.handle_type == kHandleType &&
                  handle.bytes.front() == static_cast<uint8_t>(level)));
  return handle;
}

// What an open by the handle of `level` gives.
absl::StatusOr<FileDescriptor> OpenHandle(const FileHandle &handle) {
  Check(handle.handle_type == kHandleType && handle.bytes.size() == 1,
        "handle");
  size_t level = handle.bytes.front();
  Check(level < kLevels, "handle-of-no-row");
  if (Fails(level, "open-by-handle")) return ErrorOf(level);
  g_identities.opened = true;
  return Descriptor(DescriptorOf(level, Reaches::kByHandle));
}

// The level whose handle reaches what `fd` is of.
size_t LevelReached(const FileDescriptor &fd) {
  size_t level = kLevels;
  for (size_t at = 0; at < kLevels; ++at) {
    if (NumberOf(fd) == DescriptorOf(at, Reaches::kByHandle)) level = at;
  }
  Check(level < kLevels, "descriptor-of-no-row");
  return level;
}

// Whether `level`'s object is where its name says, in the directory `dir`, a
// descriptor of the one above it.
bool IsInItsDirectory(size_t level, const FileDescriptor &dir) {
  Check(NumberOf(dir) == DescriptorOf(level + 1, Reaches::kByHandle),
        "name-in-another-directory");
  if (level + 1 < kLevels && ReachesAnother(level + 1)) return false;
  return IsThere(level);
}
// The level that has this name.
size_t LevelNamed(std::string_view name) {
  Check(name.size() == 1, "name-of-no-row");
  size_t of = kLevels;
  for (size_t level = 0; level < kLevels; ++level) {
    if (name.front() == kTexts[level]) of = level;
  }
  Check(of < kLevels, "name-of-no-row");
  return of;
}

}  // namespace

int NumberOf(const FileDescriptor &fd) {
  return *reinterpret_cast<const int *>(&fd);
}

// NOLINTBEGIN(misc-use-internal-linkage): the linker resolves the names that
// are given by `__asm__`.
// The payloads are MayBeGone's and OfAStaleHandle's (dcfs/backing.cc).
void KeepPayload(void *absl_nonnull, std::string_view, const void *absl_nonnull) __asm__(
    "_ZN4absl12lts_2026081715status_internal9StatusRep10SetPayloadENSt3__"
    "117basic_string_viewIcNS3_11char_traitsIcEEEENS0_4CordE");
void KeepPayload(void *absl_nonnull, std::string_view type_url,
                 const void *absl_nonnull) {
  bool may_be_gone = type_url.ends_with("/may-be-gone");
  Check(may_be_gone || type_url.ends_with("/stale-handle"), "other-payload");
  (may_be_gone ? g_identities.said_may_be_gone
               : g_identities.said_of_a_stale_handle) = true;
}

// The set of the ids that the way up asked about (dcfs/backing.cc,
// GoneWithItsName; there is no other): its table is not run. The answer is
// absl's: where the id is, which nobody reads, and whether it is new.
struct Inserted {
  const void *absl_nullable control;
  const void *absl_nullable slot;
  bool is_new;
};
Inserted
InsertAsked(const void *absl_nonnull, const InodeId &id, const InodeId &) __asm__(
    "_ZNK4absl12lts_2026081718container_internal12raw_hash_setINS1_17"
    "FlatHashSetPolicyIlEEJEE19EmplaceDecomposableclIlJRKlEEENSt3__14pairINS5_"
    "8iteratorEbEERKT_DpOT0_");
Inserted InsertAsked(const void *absl_nonnull, const InodeId &id,
                     const InodeId &) {
  bool &asked = g_identities.asked[LevelOrRoot(id)];
  return {.control = nullptr,
          .slot = nullptr,
          .is_new = !std::exchange(asked, true)};
}

// NOLINTEND(misc-use-internal-linkage)

// --- The cache --------------------------------------------------------------

CacheFill BeginFill(const Context &) {
  g_identities.snapshot = Any64("snapshot");
  g_identities.opened = false;
  return {.seq = g_identities.snapshot};
}

// The time that a statx reports, if it does and it is one. (Which of them are
// is for metadata_cache_test.cc; a time that is none is as one not reported.)
std::optional<absl::Time> KnownBtime(const struct statx &stx) {
  if ((stx.stx_mask & STATX_BTIME) == 0) return std::nullopt;
  return TimeOf({.btime_seconds = stx.stx_btime.tv_sec,
                 .btime_nanoseconds = stx.stx_btime.tv_nsec});
}
// For a line of the log and an event, which nothing decides by.
struct timespec BtimeOrZero(std::optional<absl::Time>) { return {}; }
struct timespec BtimeOrZero(const CachedAttr &) { return {}; }

absl::StatusOr<AttrAndHandle> GetAttrAndHandle(Context &, InodeId id) {
  size_t level = LevelOf(id);
  if (!IsStale(level) && Fails(level, "get-row")) return ReadFailed();
  const Identity &row = g_identities.levels[level].row;
  AttrAndHandle answer;
  // A birth time that is not known: the bytes behind that are any, not unset.
  CrucibleHavocMemory(&answer.attr.btime, sizeof(answer.attr.btime));
  CrucibleHavocMemory(&answer.attr.times, sizeof(answer.attr.times));
  std::construct_at(&answer.attr.times, StatxTimeSet{});
  if (row.btime_known) {
    std::construct_at(&answer.attr.btime, TimeOf(row));
  } else {
    std::construct_at(&answer.attr.btime);
  }
  answer.attr.valid = RowOf(level).known;
  answer.attr.backing_ino = row.ino;
  answer.attr.backing_gen = row.gen;
  answer.attr.st.st_mode =
      level == g_identities.lowest ? Any32("mode") : S_IFDIR;
  answer.handle = HandleOf(level);
  if (!IsStale(level) && (!RowOf(level).present || Fails(level, "no-handle"))) {
    return RowIsMissing();
  }
  return answer;
}

absl::StatusOr<CachedAttr> GetAttr(Context &, InodeId id) {
  if (Either("get-attr")) return ReadFailed();
  size_t level = LevelOrRoot(id);
  if (level != kRoot && !RowOf(level).present) return RowIsMissing();
  return CachedAttr();
}

absl::StatusOr<std::optional<NamedIn>> PresentName(Context &, InodeId id) {
  size_t level = LevelOrRoot(id);
  // (After a failed read of the row it is not known that the row went:
  // IsBareEstale.) Nothing is looked at behind a wrong one, where crux would
  // find no end.
  bool row_gone_unknown =
      g_identities.failed && level != kRoot && !RowOf(level).present;
  // (Of one that IsGoneOnServer is asked about, dcfs heard ESTALE before.)
  bool needed = IsStale(level) || row_gone_unknown ||
                (g_identities.asks_again && level == g_identities.lowest) ||
                (g_identities.by_name && level == g_identities.lowest);
  Check(!g_identities.by_name || g_identities.asked_for_lost_names,
        "lost-names-not-asked-for");
  Check(needed, "name-asked-for-nothing");
  Assume(needed);
  if (!GoesOnAbove(level) && Either("present-name")) return ReadFailed();
  if (level == kRoot || !g_identities.levels[level].named) return std::nullopt;
  return NamedIn{.parent = level + 1 == kRoot ? kRootInode : IdOf(level + 1),
                 .name = std::string(1, kTexts[level])};
}

// What the cache knows of names after it is any (AnyWayUp). It fails if a
// signal ends the program that waits.
absl::Status AskForLostNames(Context &, Request &, InodeId id) {
  Check(LevelOrRoot(id) == g_identities.lowest, "lost-names-of-another");
  g_identities.asked_for_lost_names = true;
  if (!Either("caller-killed")) return absl::OkStatus();
  g_identities.caller_killed = true;
  return ErrnoToStatus(EINTR, "");
}

// The row goes, and what the database knows by it.
absl::Status InvalidateInode(Context &, InodeId id) {
  size_t level = LevelOf(id);
  g_identities.a_row_changed = true;
  if (Either("invalidate")) return ReadFailed();
  if (!RowOf(level).present) return RowIsMissing();
  Check(!IsThere(level), "row-of-an-object-that-is-there");
  RowOf(level).present = false;
  g_identities.levels[level].named = false;
  if (level != 0) g_identities.levels[level - 1].named = false;
  return absl::OkStatus();
}

absl::Status MarkAttrsUnknown(Context &, InodeId id) {
  g_identities.a_row_changed = true;
  if (Either("mark")) return ReadFailed();
  if (g_identities.lowest == kRoot) {
    Check(id == kRootInode, "other-inode");
    g_identities.root_known = false;
    return absl::OkStatus();
  }
  Row &row = RowOf(LevelOf(id));
  if (!row.present) return RowIsMissing();
  row.known = false;
  return absl::OkStatus();
}

// What the row says beside what was read (dcfs/backing.cc), for another proof.
absl::Status ReconcileAttrs(Context &, CacheFill snapshot, InodeId id,
                            const CachedAttr &, const struct statx &fresh) {
  Check(snapshot.seq == g_identities.snapshot && g_identities.opened,
        "snapshot-after-the-open");
  Check(fresh.stx_ino == g_identities.levels[LevelOf(id)].row.ino,
        "reconcile-another");
  if (Either("reconcile")) return ReadFailed();
  return absl::OkStatus();
}

// --- The backing filesystem -------------------------------------------------

absl::StatusOr<const FileDescriptor *absl_nonnull> MountFds::Get() const {
  if (Either("mount")) return RowIsMissing();
  return &source_;
}
absl::StatusOr<const FileDescriptor *absl_nonnull> MountFds::GetNoAtime()
    const {
  if (Either("mount")) return RowIsMissing();
  return &no_atime_;
}

absl::StatusOr<FileDescriptor> FileHandle::Open(const MountFds &, mode_t mode,
                                                int) const {
  if (bytes.front() != g_identities.lowest) Check(S_ISDIR(mode), "open-mode");
  return OpenHandle(*this);
}
absl::StatusOr<FileDescriptor> FileHandle::OpenQuietly(const MountFds &,
                                                       int) const {
  return OpenHandle(*this);
}
co::Co<absl::StatusOr<FileDescriptor>> FileHandle::CoOpenQuietly(
    const MountFds &, int) const {
  co_return OpenHandle(*this);
}

}  // namespace dcfs

namespace bedrock {

// The path of a descriptor in /proc: its number alone, as one byte.
std::string ProcFdPath(const FileDescriptor &fd) {
  return {static_cast<char>(dcfs::NumberOf(fd))};
}

// Of a descriptor again (ReopenFd), of the root, or of a name in a directory
// that is open.
absl::StatusOr<FileDescriptor> BackingOpenat(DirFd dir, std::string_view name,
                                             int flags, mode_t) {
  if (dir.descriptor() == nullptr) {
    size_t lowest = dcfs::g_identities.lowest;
    dcfs::Check(name.size() == 1, "openat-path");
    bool own = static_cast<unsigned char>(name.front()) ==
               dcfs::DescriptorOf(lowest, dcfs::Reaches::kByHandle);
    // Nothing is looked at behind a wrong one, where crux would find no end.
    dcfs::Check(own, "reopen-another");
    dcfs::Assume(own);
    if (dcfs::Either("reopen")) return dcfs::ErrorOf(lowest);
    dcfs::g_identities.opened = true;
    return dcfs::Descriptor(
        dcfs::DescriptorOf(lowest, dcfs::Reaches::kByHandle));
  }
  if (name == ".") {
    if (dcfs::IsStale(dcfs::kRoot) || dcfs::Either("open-root")) {
      return dcfs::ErrorOf(dcfs::kRoot);
    }
    return dcfs::Descriptor(
        dcfs::DescriptorOf(dcfs::kRoot, dcfs::Reaches::kByHandle));
  }
  if (dcfs::Either("openat")) return dcfs::AnyErrno();
  // What is there may be a FIFO, or a symlink: neither is opened.
  dcfs::Check((flags & O_PATH) != 0 && (flags & O_NOFOLLOW) != 0,
              "openat-flags");
  size_t level = dcfs::LevelNamed(name);
  bool of_the_handle = dcfs::IsInItsDirectory(level, *dir.descriptor()) ||
                       dcfs::Either("same-handle");
  return dcfs::Descriptor(
      dcfs::DescriptorOf(level, of_the_handle ? dcfs::Reaches::kByHandle
                                              : dcfs::Reaches::kByNameAlone));
}

}  // namespace bedrock

namespace dcfs {

absl::StatusOr<FileHandle> FileHandle::FromFd(const FileDescriptor &fd) {
  if (Either("handle-of-fd")) return AnyErrno();
  size_t of = 0;
  bool same = false;
  for (size_t level = 0; level < kLevels; ++level) {
    bool by_handle = NumberOf(fd) == DescriptorOf(level, Reaches::kByHandle);
    bool by_name = NumberOf(fd) == DescriptorOf(level, Reaches::kByNameAlone);
    if (by_handle || by_name) of = level;
    same = same || by_handle;
  }
  return HandleThatIs(same, of);
}

absl::StatusOr<FileHandle> FileHandle::FromDirEntry(const FileDescriptor &dir,
                                                    std::string_view name) {
  size_t level = LevelNamed(name);
  bool there = IsInItsDirectory(level, dir);
  Check(!g_identities.asks_again || g_identities.asked_again[level + 1],
        "believed-the-client");
  if (Either("handle-of-entry")) {
    absl::Status error = AnyErrno();
    Assume(!there || CarriedErrno(error) != ENOENT);
    return error;
  }
  return HandleThatIs(there || Either("same-handle"), level);
}

// NOLINTBEGIN(misc-use-internal-linkage): a stand-in, linked by its name.
// absl::StatusOr<struct statx> as it lies in memory (io_stubs.cc, RawStat).
struct RawStatx {
  uintptr_t status;
  struct statx value;
};
RawStatx AnyStatx(DirFd, std::string_view, int, unsigned int) __asm__(
    "_ZN7bedrock12BackingStatxENS_5DirFdENSt3__117basic_string_viewIcNS1_11ch"
    "ar_traitsIcEEEEij");
RawStatx AnyStatx(DirFd fd, std::string_view path, int flags, unsigned int) {
  int asks = g_identities.asks_again ? AT_STATX_FORCE_SYNC : 0;
  Check(path.empty() && flags == (AT_EMPTY_PATH | asks), "statx-of-a-path");
  int through = NumberOf(*fd.descriptor());
  if (through == DescriptorOf(kRoot, Reaches::kByHandle)) {
    RawStatx root = {.status = Inlined(0), .value = {}};
    root.value.stx_uid = static_cast<uint32_t>(through);
    g_identities.asked_again[kRoot] = true;
    if (Either("statx-root")) root.status = Inlined(ErrorOf(kRoot));
    return root;
  }
  size_t level = LevelReached(*fd.descriptor());
  g_identities.asked_again[level] = true;
  const Level &of = g_identities.levels[level];
  bool another = ReachesAnother(level);
  Identity is = another ? of.another : of.row;
  // The row may lack a birth time that the object has, and any time be there
  // where none is reported.
  bool reported = another ? is.btime_known : Either("birth-time-reported");
  bool any_time = !another && (!is.btime_known || !reported);
  RawStatx raw = {.status = Inlined(0), .value = {}};
  // What it was read through, for StatNode's answer.
  raw.value.stx_uid = static_cast<uint32_t>(through);
  // (That of a symlink's target, read below.)
  raw.value.stx_size = 1;
  raw.value.stx_ino = is.ino;
  raw.value.stx_mode = static_cast<uint16_t>(Any32("mode"));
  raw.value.stx_btime.tv_sec =
      any_time ? static_cast<int64_t>(Any64("seconds")) : is.btime_seconds;
  raw.value.stx_btime.tv_nsec =
      any_time ? Any32("nanoseconds") : is.btime_nanoseconds;
  raw.value.stx_mask = reported ? STATX_BTIME : 0;
  // (Else IdentityResolved sees that a stale one is not reached.)
  bool is_stale = g_identities.asks_again && IsStale(level);
  if (is_stale || Fails(level, "statx")) raw.status = Inlined(ErrorOf(level));
  return raw;
}

// (BackingReadlinkat, whose room is a char * by the shape of its syscall.) An
// ESTALE of its own is left out: it is told as it is.
absl::StatusOr<size_t>
ReadTarget(DirFd fd, std::string_view path, signed char *absl_nonnull buf, size_t size) __asm__(
    "_ZN7bedrock17BackingReadlinkatENS_5DirFdENSt3__117basic_string_viewIcNS1_1"
    "1char_traitsIcEEEEPcm");
absl::StatusOr<size_t> ReadTarget(DirFd fd, std::string_view path,
                                  signed char *absl_nonnull buf, size_t size) {
  Check(path.empty() && size > 1, "readlink");
  g_identities.read_through = NumberOf(*fd.descriptor());
  if (Either("readlink")) {
    absl::Status error = AnyErrno();
    Assume(CarriedErrno(error) != ESTALE);
    return error;
  }
  *buf = 'a';
  return 1;
}
// NOLINTEND(misc-use-internal-linkage)

// 0 where it cannot be read.
absl::StatusOr<uint64_t> ReadGeneration(const FileDescriptor &fd, mode_t) {
  size_t level = LevelReached(fd);
  if (IsStale(level) || Fails(level, "read-generation")) return ErrorOf(level);
  const Level &of = g_identities.levels[level];
  if (ReachesAnother(level)) return of.another.gen;
  return Either("generation-read") ? of.row.gen : 0;
}

// (Of a handle that holds it.)
absl::StatusOr<HandleIdentity> ReadHandle(HandleFormat,
                                          const FileHandle &handle) {
  return HandleIdentity{.generation =
                            g_identities.levels[handle.bytes.front()].row.gen};
}

co::Co<absl::StatusOr<uint64_t>> CoReadGeneration(const FileDescriptor &fd,
                                                  mode_t mode) {
  co_return ReadGeneration(fd, mode);
}

}  // namespace dcfs

// A coroutine's answer as the others.
namespace dcfs {

// NOLINTBEGIN(misc-use-internal-linkage): the linker resolves the names.

co::Co<absl::StatusOr<bedrock::FileDescriptor>>
OpenedAt(bedrock::DirFd dirfd, std::string_view path, int flags) __asm__(
    "_ZN2co8syscalls6openatEN7bedrock5DirFdENSt3__117basic_string_viewIcNS3_"
    "11char_traitsIcEEEEi");
co::Co<absl::StatusOr<bedrock::FileDescriptor>> OpenedAt(bedrock::DirFd dirfd,
                                                         std::string_view path,
                                                         int flags) {
  co_return bedrock::BackingOpenat(dirfd, path, flags);
}
co::Co<absl::StatusOr<struct statx>>
StatOfIt(bedrock::DirFd dirfd, std::string_view path, int flags, unsigned int mask) __asm__(
    "_ZN2co8syscalls5statxEN7bedrock5DirFdENSt3__117basic_string_viewIcNS3_"
    "11char_traitsIcEEEEij");
co::Co<absl::StatusOr<struct statx>> StatOfIt(bedrock::DirFd dirfd,
                                              std::string_view path, int flags,
                                              unsigned int mask) {
  co_return bedrock::BackingStatx(dirfd, path, flags, mask);
}
co::Co<absl::StatusOr<size_t>>
TargetOfIt(bedrock::DirFd dirfd, std::string_view path, void *absl_nonnull buf, size_t size) __asm__(
    "_ZN2co8syscalls10readlinkatEN7bedrock5DirFdENSt3__117basic_string_"
    "viewIcNS3_11char_traitsIcEEEEPvm");
co::Co<absl::StatusOr<size_t>> TargetOfIt(bedrock::DirFd dirfd,
                                          std::string_view path,
                                          void *absl_nonnull buf, size_t size) {
  co_return bedrock::BackingReadlinkat(dirfd, path, static_cast<char *>(buf),
                                       size);
}
// NOLINTEND(misc-use-internal-linkage)

}  // namespace dcfs
