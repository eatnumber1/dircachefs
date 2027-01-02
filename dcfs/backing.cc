// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
#include "dcfs/backing.h"

// include-cleaner attributes struct iovec to this header, not <sys/uio.h>.
#include <asm-generic/errno.h>
#include <bits/types/struct_iovec.h>
#include <fcntl.h>
#include <linux/capability.h>  // CAP_FSETID
#include <linux/falloc.h>
#include <linux/fs.h>
#include <linux/fuse.h>    // FS_IOC_GETVERSION, FSLABEL_MAX
#include <linux/limits.h>  // PATH_MAX, XATTR_*
#include <linux/stat.h>
// include-cleaner looks for SEEK_SET in <stdio.h>, not <cstdio>.
// NOLINTNEXTLINE(modernize-deprecated-headers): the macro's header
#include <stdio.h>
#include <sys/inotify.h>
#include <sys/stat.h>
#include <sys/statfs.h>
#include <sys/statvfs.h>
#include <sys/types.h>
#include <sys/uio.h>  // RWF_NOAPPEND
#include <sys/utsname.h>

#include <algorithm>
#include <array>
#include <atomic>
#include <bit>
#include <cerrno>
#include <cstddef>
#include <cstdint>
#include <cstdlib>
#include <ctime>
#include <iterator>
#include <limits>
#include <memory>
#include <optional>
#include <ranges>
#include <span>
#include <string>
#include <string_view>
#include <type_traits>
#include <utility>
#include <vector>

#include "absl/algorithm/container.h"
#include "absl/base/nullability.h"
#include "absl/base/thread_annotations.h"
#include "absl/cleanup/cleanup.h"
#include "absl/container/btree_map.h"
#include "absl/container/btree_set.h"
#include "absl/container/fixed_array.h"
#include "absl/container/flat_hash_map.h"
#include "absl/container/flat_hash_set.h"
#include "absl/functional/function_ref.h"
#include "absl/log/log.h"
#include "absl/log/vlog_is_on.h"
#include "absl/random/distributions.h"
#include "absl/status/status.h"
#include "absl/status/status_macros.h"
#include "absl/status/statusor.h"
#include "absl/strings/ascii.h"
#include "absl/strings/cord.h"
#include "absl/strings/escaping.h"
#include "absl/strings/match.h"
#include "absl/strings/numbers.h"
#include "absl/strings/str_cat.h"
#include "absl/strings/str_format.h"
#include "absl/strings/str_join.h"
#include "absl/strings/str_split.h"
#include "absl/strings/strip.h"
#include "absl/time/time.h"
#include "absl/types/optional_ref.h"
#include "absl/types/source_location.h"
#include "bedrock/backing_syscalls.h"
#include "bedrock/capability_set.h"
#include "bedrock/clock_reading.h"
#include "bedrock/credentials.h"
#include "bedrock/dirents.h"
#include "bedrock/escape.h"
#include "bedrock/fd.h"
#include "bedrock/ioctl_fuse_backing_open.h"  // IWYU pragma: keep
#include "bedrock/ioctl_requests.h"           // IWYU pragma: keep
#include "bedrock/proc_status.h"
#include "bedrock/ret_check.h"
#include "bedrock/span_of.h"
#include "bedrock/sqlite.h"
#include "bedrock/status.h"
#include "bedrock/syscalls.h"
#include "bedrock/termination_signals.h"
#include "dcfs/as_caller.h"
#include "dcfs/backing_filesystem.h"
#include "dcfs/cache.h"
#include "dcfs/cache_mark.h"
#include "dcfs/change_clock.h"
#include "dcfs/context.h"
#include "dcfs/device_id.h"
#include "dcfs/disk_wait.h"
#include "dcfs/file_handle.h"
#include "dcfs/handle_identity.h"
#include "dcfs/hidden_files.h"
#include "dcfs/hidden_name_notes.h"
#include "dcfs/hidden_names.h"
#include "dcfs/inline_io.h"
#include "dcfs/interrupted_readings.h"
#include "dcfs/interruption_point.h"
#include "dcfs/interrupts.h"
#include "dcfs/ioctl_allowing_o_path.h"
#include "dcfs/listing_part.h"
#include "dcfs/metadata_cache.h"
#include "dcfs/migrate.h"
#include "dcfs/mount_fds.h"
#include "dcfs/mount_flags.h"
#include "dcfs/nfs4_acl.h"
#include "dcfs/protocol_events.h"
#include "dcfs/silly_renames.h"
#include "dcfs/subvolume.h"
#include "dcfs/time_convert.h"
#include "dcfs/time_ticks.h"
#include "dcfs/unmapped_mount.h"
#include "dcfs/written_files.h"
#include "dcfs/xfs_generation.h"
#include "fusewire/fuse_wire.h"
#include "fusewire/proc_dir.h"
#include "ringwork/co.h"
#include "ringwork/status_macros.h"
#include "ringwork/syscalls.h"

namespace dcfs {
namespace {

// Everything the cache stores about an inode's attributes.
constexpr unsigned int kAttrMask = STATX_BASIC_STATS | STATX_BTIME;
// A directory's device, all that IsBoundary compares, and its attribute flags
// and type (WhyNamesCannotBeKept): statx has no mask bit for the first two, and
// fills stx_dev_major, stx_dev_minor and stx_attributes always (statx(2)), and
// so the type of an inode (fs/stat.c:generic_fillattr, Linux v6.18).
// Read, not pinned: without the type a refused directory would be served.
constexpr unsigned int kDeviceMask = 0;

int ErrnoOf(const absl::Status &status) { return CarriedErrno(status); }

// The runtime invariant checks' hook (ProtocolEvents::BackingCall). Called
// right before every backing syscall made by a function of this file that
// holds a Context, and before every call such a function makes into code
// without one that makes backing syscalls (this file's descriptor-only
// helpers, AsCaller, FileHandle, IdentifySource), with no database access in
// between: the point where "no transaction spans a backing syscall" must
// hold. Code without a Context cannot open a transaction, so nothing it
// does in between can break it. `what` names the call for the message.
void BackingCall(Context &ctx, Request &request, std::string_view what,
                 absl::SourceLocation site = absl::SourceLocation::current())
    ABSL_EXCLUSIVE_LOCKS_REQUIRED(kMayWaitForDisk) {
  ctx.NoteBackingCall(request, what);
  ctx.events->BackingCall(ctx, what, site);
}

// --- Helpers over the plain syscalls:: wrappers -----------------------------
//
// syscalls.h holds one thin wrapper per syscall; what composes calls lives
// here.

// Target of symlink `fd`, as readlink(2)'s example does: one readlinkat into
// `size + 1` bytes so a full buffer means it grew (ERANGE). The kernel puts no
// cap on target length (readlink_copy, fs/namei.c:6402, Linux v7.3-rc7).
// Procfs and sysfs links report size 0 (fs/proc/self.c:36-53,
// fs/proc/base.c:2660, fs/kernfs/inode.c:221 set no i_size), where PATH_MAX is
// used: procfs returns at most PATH_MAX-1 bytes (do_proc_readlink,
// fs/proc/base.c:1824-1828) and sysfs fits one page (fs/kernfs/symlink.c:137),
// so the buffer never fills on 4 KiB pages.
// Pinned: BackingCallsFactsTest.ReadlinkOfTheLinkIsDPathAtMostPathMaxMinusOne
// Pinned: SymlinkFactsTest.ReadlinkTruncatesAndVirtualLinksReportZeroSize
size_t RoomForTarget(uint64_t size) { return size == 0 ? PATH_MAX : size + 1; }

// What one readlinkat read into all of `buf`, for a symlink of `size` bytes.
absl::StatusOr<std::string> WholeTarget(const absl::FixedArray<char> &buf,
                                        size_t length, uint64_t size) {
  if (length == buf.size()) {
    return ProducedErrnoToStatus(
        ERANGE, size == 0
                    ? "readlinkat: the target of a link that reports no size "
                      "does not fit PATH_MAX"
                    : absl::StrCat("readlinkat: the target is longer than the ",
                                   size, " bytes its symlink reported"));
  }
  return std::string(buf.data(), length);
}

co::Co<absl::StatusOr<std::string>> ReadLinkAt(const FileDescriptor &fd,
                                               uint64_t size)
    ABSL_EXCLUSIVE_LOCKS_REQUIRED(kMayWaitForDisk) {
  absl::FixedArray<char> buf(RoomForTarget(size));
  CO_ASSIGN_OR_RETURN(size_t length, co_await co::syscalls::readlinkat(
                                         fd, "", buf.data(), buf.size()));
  co_return WholeTarget(buf, length, size);
}

// ReadLinkAt of the symlink of `handle`, for dcfs itself, which reads it before
// a program asks or in place of one: the source's access time stays as it is,
// since the row keeps the programs' (TouchAtime). A readlinkat has no flag for
// that but the mount's (fs/inode.c:atime_needs_update, Linux v6.18).
// Pinned: CloneFactsTest.ACloneMadeNoatimeAloneMovesNoAccessTime.
absl::StatusOr<std::string> ReadTarget(const Context &ctx,
                                       const FileHandle &handle,
                                       uint64_t size) {
  ASSIGN_OR_RETURN(FileDescriptor fd,
                   handle.OpenQuietly(ctx.mounts, O_PATH | O_NOFOLLOW));
  absl::FixedArray<char> buf(RoomForTarget(size));
  ASSIGN_OR_RETURN(size_t length,
                   BackingReadlinkat(fd, "", buf.data(), buf.size()));
  return WholeTarget(buf, length, size);
}

// FS_IOC_GETVERSION: the inode generation of the file `fd` (not O_PATH)
// refers to.
absl::StatusOr<uint32_t> GetInodeGeneration(const FileDescriptor &fd) {
  uint32_t generation = 0;
  RETURN_IF_ERROR(BackingIoctl<FS_IOC_GETVERSION>(fd, &generation).status());
  return generation;
}

// The listxattr(2)/getxattr(2)/setxattr(2)/removexattr(2) calls on
// "/proc/self/fd/<fd>" -- the path-following variants. The magic link
// resolves to exactly the object `fd` refers to, even when that object is
// itself a symlink (it is not followed further), so these work on an O_PATH
// fd for any file type: unlike flistxattr and fgetxattr they need neither a
// non-O_PATH fd nor an open() of the object, which for a FIFO or device
// could block or have side effects. setxattr and removexattr are the write
// side, used for symlinks and other special files, which fsetxattr(2)/
// fremovexattr(2) cannot reach directly (they need a non-O_PATH fd) and
// which reopening for one could block on or have a side effect on.

// Splits a listxattr(2) result: NUL-terminated names, back to back.
std::vector<std::string> SplitXattrList(std::string_view buf) {
  std::vector<std::string> result;
  size_t pos = 0;
  while (pos < buf.size()) {
    size_t end = buf.find('\0', pos);
    if (end == std::string_view::npos) end = buf.size();
    result.emplace_back(buf.substr(pos, end - pos));
    pos = end + 1;
  }
  return result;
}

// Whether `status` says the filesystem has no xattrs at all: ENOTSUP, which
// glibc defines as EOPNOTSUPP on Linux (bits/errno.h: `# define ENOTSUP
// EOPNOTSUPP`), so one comparison is both.
bool IsXattrUnsupported(const absl::Status &status) {
  return ErrnoOf(status) == ENOTSUP;
}

// One listxattr(2) on the object `fd` refers to, into a buffer of `size` bytes
// (0: only the length of the list). The list is not a snapshot: names added
// between two calls make a read sized by the first ERANGE (listxattr(2)), and
// the program asks again; dcfs asks again for no one (docs/style.md 1.12).
absl::StatusOr<XattrBytes> ListXattrOPath(const FileDescriptor &fd,
                                          size_t size) {
  const std::string path = ProcFdPath(fd);
  if (size == 0) {
    ASSIGN_OR_RETURN(size_t length, BackingListxattr(path, nullptr, 0));
    return XattrBytes{.length = length};
  }
  absl::FixedArray<char> buf(size);
  ASSIGN_OR_RETURN(size_t length,
                   BackingListxattr(path, buf.data(), buf.size()));
  return XattrBytes{.length = length, .bytes = std::string(buf.data(), length)};
}

// As ListXattrOPath, for the value of xattr `name` (getxattr(2)).
absl::StatusOr<XattrBytes> GetXattrOPath(const FileDescriptor &fd,
                                         std::string_view name, size_t size) {
  const std::string path = ProcFdPath(fd);
  if (size == 0) {
    ASSIGN_OR_RETURN(size_t length, BackingGetxattr(path, name, nullptr, 0));
    return XattrBytes{.length = length};
  }
  absl::FixedArray<char> buf(size);
  ASSIGN_OR_RETURN(size_t length,
                   BackingGetxattr(path, name, buf.data(), buf.size()));
  return XattrBytes{.length = length, .bytes = std::string(buf.data(), length)};
}

// The names of all of `fd`'s xattrs, where dcfs itself needs them whole (to
// record them): sized once and read once. A list that grew in between is
// ERANGE, as for any program (listxattr(2)), and is the caller's to answer
// for: a client's request is never asked this (it offers its own size).
absl::StatusOr<std::vector<std::string>> ListXattrNamesWhole(
    const FileDescriptor &fd) {
  ASSIGN_OR_RETURN(XattrBytes sized, ListXattrOPath(fd, 0));
  if (sized.length == 0) return std::vector<std::string>();
  ASSIGN_OR_RETURN(XattrBytes list, ListXattrOPath(fd, sized.length));
  return SplitXattrList(list.bytes);
}

// chosen: room for some twenty names.
constexpr size_t kUsualListBytes = 1024;

// The same in one call if the list fits the usual room.
absl::StatusOr<std::vector<std::string>> ListXattrNamesAtOnce(
    const FileDescriptor &fd) {
  absl::StatusOr<XattrBytes> list = ListXattrOPath(fd, kUsualListBytes);
  if (ErrnoOf(list.status()) == ERANGE) return ListXattrNamesWhole(fd);
  RETURN_IF_ERROR(list.status());
  return SplitXattrList(list->bytes);
}

// As ListXattrNamesWhole, for one value.
absl::StatusOr<std::string> GetXattrWhole(const FileDescriptor &fd,
                                          std::string_view name) {
  ASSIGN_OR_RETURN(XattrBytes sized, GetXattrOPath(fd, name, 0));
  if (sized.length == 0) return std::string();
  ASSIGN_OR_RETURN(XattrBytes value, GetXattrOPath(fd, name, sized.length));
  return std::move(value.bytes);
}

// GetXattrOPath and GetXattrWhole for a coroutine.
co::Co<absl::StatusOr<XattrBytes>> CoGetXattr(const FileDescriptor &fd,
                                              std::string_view name,
                                              size_t size)
    ABSL_EXCLUSIVE_LOCKS_REQUIRED(kMayWaitForDisk) {
  std::string path = ProcFdPath(fd);
  if (size == 0) {
    CO_ASSIGN_OR_RETURN(
        size_t length, co_await co::syscalls::getxattr(path, name, nullptr, 0));
    co_return XattrBytes{.length = length};
  }
  absl::FixedArray<char> buf(size);
  CO_ASSIGN_OR_RETURN(size_t length, co_await co::syscalls::getxattr(
                                         path, name, buf.data(), buf.size()));
  co_return XattrBytes{.length = length,
                       .bytes = std::string(buf.data(), length)};
}
co::Co<absl::StatusOr<std::string>> CoGetXattrWhole(const FileDescriptor &fd,
                                                    std::string_view name)
    ABSL_EXCLUSIVE_LOCKS_REQUIRED(kMayWaitForDisk) {
  CO_ASSIGN_OR_RETURN(XattrBytes sized, co_await CoGetXattr(fd, name, 0));
  if (sized.length == 0) co_return std::string();
  CO_ASSIGN_OR_RETURN(XattrBytes value,
                      co_await CoGetXattr(fd, name, sized.length));
  co_return std::move(value.bytes);
}

// ListXattrOPath, ListXattrNamesWhole and ListXattrNamesAtOnce for one.
co::Co<absl::StatusOr<XattrBytes>> CoListXattr(const FileDescriptor &fd,
                                               size_t size)
    ABSL_EXCLUSIVE_LOCKS_REQUIRED(kMayWaitForDisk) {
  std::string path = ProcFdPath(fd);
  if (size == 0) {
    CO_ASSIGN_OR_RETURN(size_t length,
                        co_await co::syscalls::listxattr(path, nullptr, 0));
    co_return XattrBytes{.length = length};
  }
  absl::FixedArray<char> buf(size);
  CO_ASSIGN_OR_RETURN(size_t length, co_await co::syscalls::listxattr(
                                         path, buf.data(), buf.size()));
  if (length == 0) co_return XattrBytes();
  co_return XattrBytes{.length = length,
                       .bytes = std::string(buf.data(), length)};
}
co::Co<absl::StatusOr<std::vector<std::string>>> CoListXattrNamesWhole(
    const FileDescriptor &fd) ABSL_EXCLUSIVE_LOCKS_REQUIRED(kMayWaitForDisk) {
  CO_ASSIGN_OR_RETURN(XattrBytes sized, co_await CoListXattr(fd, 0));
  if (sized.length == 0) co_return std::vector<std::string>();
  CO_ASSIGN_OR_RETURN(XattrBytes list, co_await CoListXattr(fd, sized.length));
  co_return SplitXattrList(list.bytes);
}
co::Co<absl::StatusOr<std::vector<std::string>>> CoListXattrNamesAtOnce(
    const FileDescriptor &fd) ABSL_EXCLUSIVE_LOCKS_REQUIRED(kMayWaitForDisk) {
  absl::StatusOr<XattrBytes> list = co_await CoListXattr(fd, kUsualListBytes);
  if (ErrnoOf(list.status()) == ERANGE) {
    co_return co_await CoListXattrNamesWhole(fd);
  }
  CO_RETURN_IF_ERROR(list.status());
  co_return SplitXattrList(list->bytes);
}

absl::Status SetXattrOPath(const Mutation &, const FileDescriptor &fd,
                           std::string_view name,
                           std::span<const uint8_t> value, int flags) {
  return BackingSetxattr(ProcFdPath(fd), name, value, flags);
}

absl::Status RemoveXattrOPath(const Mutation &, const FileDescriptor &fd,
                              std::string_view name) {
  return BackingRemovexattr(ProcFdPath(fd), name);
}

// The chmod and the set of the times of `fd`'s object, a node of any type, `fd`
// O_PATH or not: by an empty path, which no walk precedes, whose directories
// would be judged for the caller. (/proc/self/fd/N begins at the daemon's own
// root, which may be closed to the caller.)
// Pinned: BackingCallsFactsTest.AnEmptyPathIsTheObjectWhateverItsNamesAre
// Pinned: BackingCallsFactsTest.AnEmptyPathAsksNothingOfTheRoot
absl::Status FchmodOPath(const Mutation &, const FileDescriptor &fd,
                         mode_t mode) {
  return BackingFchmodat2(fd, "", mode, AT_EMPTY_PATH);
}

absl::Status FutimensOPath(const Mutation &, const FileDescriptor &fd,
                           const struct timespec times[2]) {
  return BackingUtimensat(fd, "", times, AT_EMPTY_PATH);
}

// Whether `child` is an automount point: a directory where the filesystem
// mounts another one when a path is walked through it, as an NFS client does
// where the server has another export (fs/nfs/inode.c:nfs_fhget, Linux v6.12
// and v6.18). The kernel cannot mount there on dcfs's clone of SOURCE, and an
// open of the directory itself, other than O_PATH, is a WARN.
// Pinned: NfsFactsTest.ACloneOfAnNfsMountAndOfItsAutomountedChild
bool IsAutomountPoint(const struct statx &child) {
  return (child.stx_attributes & STATX_ATTR_AUTOMOUNT) != 0;
}

}  // namespace

bool IsBoundary(const struct statx &parent, const struct statx &child) {
  return S_ISDIR(child.stx_mode) &&
         (child.stx_dev_major != parent.stx_dev_major ||
          child.stx_dev_minor != parent.stx_dev_minor ||
          IsAutomountPoint(child));
}

absl::StatusOr<std::optional<std::string_view>> WhyNamesCannotBeKept(
    const BackingFilesystem &filesystem, const FileDescriptor &fd,
    const struct statx &stx) {
  if (!S_ISDIR(stx.stx_mode)) return std::nullopt;
  if ((stx.stx_attributes & STATX_ATTR_ENCRYPTED) != 0) return "encrypted";
  if (!filesystem.has_casefold_directories) return std::nullopt;
  int flags = 0;
  absl::Status asked = IoctlAllowingOPath<FS_IOC_GETFLAGS>(fd, &flags);
  switch (ErrnoOf(asked)) {
    case 0:
      break;
    // A filesystem without these flags has no such directories.
    case ENOTTY:
    case EOPNOTSUPP:
    case ENOSYS:
    // Nor can one that dcfs may not open be listed.
    case EACCES:
    case EPERM:
      return std::nullopt;
    default:
      return asked;
  }
  if ((flags & FS_CASEFOLD_FL) != 0) return "case-insensitive";
  return std::nullopt;
}

namespace {

// ENOTSUP if dcfs cannot keep the names in the directory `fd`, which the
// status calls `what`.
absl::Status RefuseIfNamesCannotBeKept(const BackingFilesystem &filesystem,
                                       const FileDescriptor &fd,
                                       const struct statx &stx,
                                       std::string_view what)
    ABSL_EXCLUSIVE_LOCKS_REQUIRED(kMayWaitForDisk) {
  ASSIGN_OR_RETURN(std::optional<std::string_view> why,
                   WhyNamesCannotBeKept(filesystem, fd, stx));
  if (!why.has_value()) return absl::OkStatus();
  return ProducedErrnoToStatus(
      ENOTSUP,
      absl::StrCat(what, " is ", *why,
                   ": the names in such a directory are not always the same, "
                   "so dcfs cannot cache them and does not serve it"));
}

// The root is reached through the source mount fd, which InitRoot made an
// fd on the root itself: that needs no handle decoding, and since the fd
// pins the object it cannot have been replaced, so there is nothing to
// verify.
absl::StatusOr<FileDescriptor> OpenRoot(Context &ctx, Request &request,
                                        int flags, bool quietly = false)
    ABSL_EXCLUSIVE_LOCKS_REQUIRED(kMayWaitForDisk) {
  ASSIGN_OR_RETURN(const FileDescriptor *mount_fd,
                   quietly ? ctx.mounts.GetNoAtime() : ctx.mounts.Get());
  BackingCall(ctx, request, "openat");
  return BackingOpenat(*mount_fd, ".", flags);
}

// Forgets `id` after the backing layer found it gone. Already being gone
// from the cache is fine: this is only ever cleanup on an error path.
absl::Status ForgetStale(Context &ctx, InodeId id) {
  absl::Status status = InvalidateInode(ctx, id);
  if (absl::IsNotFound(status)) status = absl::OkStatus();
  return status;
}

// Whether a dead mount may write `id` on the backing alone: kept for a dead
// connection (Context::dead_held; formal/dcfs_atime.tla, CapFillable).
bool DeadMountMayWrite(const Context &ctx, InodeId id) {
  return ctx.dead_held.contains(id);
}

}  // namespace

bool IsSuspect(const Context &ctx, InodeId id) {
  return ctx.hidden_files.has_value() && ctx.hidden_files->IsSuspect(id);
}

bool MayHaveNameOfClient(const Context &ctx, std::string_view name) {
  return ctx.hidden_files.has_value() &&
         absl::StartsWith(name, kSillyNamePrefix);
}

bool MayStoreUnseen(const Context &ctx, InodeId id, mode_t mode) {
  return (ctx.open_files != nullptr && ctx.open_files->contains(id)) ||
         (ctx.open_for_write != nullptr && ctx.open_for_write->contains(id)) ||
         (ctx.written != nullptr && ctx.written->Contains(id)) ||
         (ctx.removed != nullptr && ctx.removed->Reinstated(id)) ||
         (ctx.files_unseen && S_ISREG(mode)) || ctx.dead_held.contains(id) ||
         IsSuspect(ctx, id);
}

namespace {

// Where the cache missed removals (HiddenNameNotes::Before): whether the client
// may have a name of its own in directory `dir`, as no listing has shown yet
// that it has none.
absl::StatusOr<bool> MissedRemovalsIn(Context &ctx, InodeId dir) {
  if (!ctx.hidden_files.has_value() ||
      !ctx.hidden_files->before().cache_missed_removals) {
    return false;
  }
  ASSIGN_OR_RETURN(bool listed, IsDirComplete(ctx, dir));
  return !listed;
}

// Whether `stx`, read of `id`, may be out of date at any moment: by what the
// kernel stores (MayStoreUnseen), or where the cache missed removals by a
// client that removes a name of its own, which a file with several names may
// have anywhere.
absl::StatusOr<bool> MayChangeUnseen(Context &ctx, InodeId id,
                                     const struct statx &stx) {
  if (MayStoreUnseen(ctx, id, stx.stx_mode)) return true;
  if (S_ISDIR(stx.stx_mode)) return MissedRemovalsIn(ctx, id);
  return stx.stx_nlink > 1 && ctx.hidden_files.has_value() &&
         ctx.hidden_files->before().cache_missed_removals;
}

// Records `stx` as `id`'s attributes -- current, unless the kernel may
// store to `id` unseen (MayStoreUnseen: then stored but still marked
// unknown, in the same transaction: the kernel may write through the
// passthrough fd or a mapping at any moment, so the values are stale as
// soon as they are read; docs/design.md,
// "Attributes while a file is open for writing").
//
// Also kept unknown when the link count is 0 (an unlinked file dcfs still
// holds open): such a row only lives until the last close deletes it
// (DirCacheFS::Release), and a crash in between must leave it unknown --
// re-read by handle, so ESTALE -- rather than serve nlink 0 as current
// (audit F8).
//
// The caller must already have established it may write (a fill's
// CanFill, a mutation's Owns), in the same transaction.
absl::Status WriteAttrs(Context &ctx, InodeId id, const struct statx &stx) {
  return ctx.db.Transaction([&]() -> absl::Status {
    RETURN_IF_ERROR(UpdateAttr(ctx, id, stx));
    ASSIGN_OR_RETURN(bool may_change, MayChangeUnseen(ctx, id, stx));
    if (may_change || stx.stx_nlink == 0) {
      RETURN_IF_ERROR(MarkAttrsUnknown(ctx, id));
    }
    return absl::OkStatus();
  });
}

// WriteAttrs as a fill that took `snapshot` (see CanFill): records
// nothing if a mutation of `id` began, ended or is in flight since.
absl::Status FillAttrs(Context &ctx, CacheFill snapshot, InodeId id,
                       const struct statx &stx) {
  bool recorded = false;
  RETURN_IF_ERROR(ctx.db.Transaction([&]() -> absl::Status {
    if (!CanFill(ctx, snapshot, id)) {
      VLOG(1) << "inode " << id
              << ": not caching attributes read concurrently with a "
                 "mutation of it";
      return absl::OkStatus();
    }
    // A statx whose times are not times leaves the row unknown (UpdateAttr):
    // the same outcome as a fill that could not record.
    recorded = StatxTimesAreTimes(stx);
    return WriteAttrs(ctx, id, stx);
  }));
  // Model: the fill that ends a getattr, readdirplus or mutation.
  ctx.events->AttrsFilled(ctx, id, recorded);
  return absl::OkStatus();
}

// What a probe's statx says the name holds, for the protocol events. The
// birth time is P2's decision (KnownBtime): 0,0 and unknown when the statx
// does not report it, whatever the field holds.
NameProbe ProbeOf(const struct statx &stx) {
  std::optional<absl::Time> btime = KnownBtime(stx);
  struct timespec btime_ts = BtimeOrZero(btime);
  return {.kind = NameProbe::Kind::kPresent,
          .ino = stx.stx_ino,
          .btime_known = btime.has_value(),
          .btime_sec = btime_ts.tv_sec,
          .btime_nsec = static_cast<uint32_t>(btime_ts.tv_nsec)};
}

std::string FormatTime(int64_t sec, uint32_t nsec) {
  return absl::StrFormat("%d.%09u", sec, nsec);
}

// The same, of a time: its nanoseconds are under a second (BtimeOrZero's, of
// an absl::Time).
std::string FormatTime(const struct timespec &ts) {
  return FormatTime(ts.tv_sec, static_cast<uint32_t>(ts.tv_nsec));
}

// The one xattr whose set changes the mode: the backing filesystem sets the
// permission bits from it, and clears setgid for a caller outside the file's
// group without CAP_FSETID over it (fs/posix_acl.c:posix_acl_update_mode,
// fs/inode.c:in_group_or_capable (Linux v7.3-rc7)). On NFS it is dcfs's own,
// made of the server's list (AclOf).
// Pinned: BackingCallsFactsTest.AnAccessAclSetsTheModeAsAChmodDoes
constexpr std::string_view kAclAccessXattr = "system.posix_acl_access";
constexpr std::string_view kAclDefaultXattr = "system.posix_acl_default";

// Whether `status`, of something done as root, says that the server refuses
// root (root_squash).
bool SaysRootIsRefused(const Context &ctx, const absl::Status &status) {
  return ctx.filesystem.checks_the_requester && ErrnoOf(status) == EACCES;
}

// Whether `status` says the object has no such xattr: ENODATA, or
// ENOTSUP/EOPNOTSUPP, a filesystem without xattrs (as XattrsOf).
bool IsNoSuchXattr(const absl::Status &status) {
  return ErrnoOf(status) == ENODATA || IsXattrUnsupported(status);
}

constexpr char kNfs4Acl[] = "system.nfs4_acl";

// The server's ACL of `fd`'s object as system.nfs4_acl has it, in one call if
// it fits the usual room: empty where the server has none.
absl::StatusOr<std::string> Nfs4AclOf(const FileDescriptor &fd) {
  // chosen: room for some fifty ACEs.
  constexpr size_t kUsualBytes = 2048;
  absl::StatusOr<XattrBytes> acl = GetXattrOPath(fd, kNfs4Acl, kUsualBytes);
  if (ErrnoOf(acl.status()) == ERANGE) return GetXattrWhole(fd, kNfs4Acl);
  if (IsNoSuchXattr(acl.status())) return "";
  RETURN_IF_ERROR(acl.status());
  return std::move(acl->bytes);
}

// The same as the POSIX ACL that dcfs records, of an object of type `mode`. The
// kernel is given it where the mode does not say as much (ModeSaysAll).
absl::StatusOr<std::string> AclOf(const FileDescriptor &fd, mode_t mode) {
  ASSIGN_OR_RETURN(std::string acl, Nfs4AclOf(fd));
  if (acl.empty()) return acl;
  return PosixAclOf(acl, S_ISDIR(mode));
}

// Puts what a read of the xattr `name`, whole, answered to `xattrs`.
absl::Status AddXattr(std::vector<std::pair<std::string, std::string>> &xattrs,
                      std::string name, absl::StatusOr<std::string> value) {
  if (!value.ok()) {
    // Removed between listing and reading it: it no longer exists.
    if (ErrnoOf(value.status()) == ENODATA) return absl::OkStatus();
    return value.status();
  }
  xattrs.emplace_back(std::move(name), *std::move(value));
  return absl::OkStatus();
}

// All xattrs of the object `fd` (any fd, including O_PATH on a symlink or
// device) refers to. Reads through /proc/self/fd rather than reopening the
// object, so it works for every file type, never blocks on a FIFO or
// touches a device, and needs no read permission on the object. Each list and
// value is sized once and read once (ListXattrNamesWhole): ERANGE if one grew
// in between. Without the derived ones, which no caller may record.
absl::StatusOr<std::vector<std::pair<std::string, std::string>>> OwnXattrsOf(
    const BackingFilesystem &filesystem, const FileDescriptor &fd) {
  std::vector<std::pair<std::string, std::string>> xattrs;
  // Where the filesystem has derived ones no list is empty, so a sizing never
  // spares the read, and on NFS each is a request.
  absl::StatusOr<std::vector<std::string>> names =
      filesystem.derived_xattrs.empty() ? ListXattrNamesWhole(fd)
                                        : ListXattrNamesAtOnce(fd);
  if (!names.ok()) {
    if (IsXattrUnsupported(names.status())) return xattrs;
    return names.status();
  }
  for (std::string &name : *names) {
    if (IsDerivedXattr(filesystem, name)) continue;
    absl::StatusOr<std::string> value = GetXattrWhole(fd, name);
    RETURN_IF_ERROR(AddXattr(xattrs, std::move(name), std::move(value)));
  }
  return xattrs;
}

// The same for a coroutine.
co::Co<absl::StatusOr<std::vector<std::pair<std::string, std::string>>>>
CoOwnXattrsOf(const BackingFilesystem &filesystem, const FileDescriptor &fd)
    ABSL_EXCLUSIVE_LOCKS_REQUIRED(kMayWaitForDisk) {
  std::vector<std::pair<std::string, std::string>> xattrs;
  absl::StatusOr<std::vector<std::string>> names =
      filesystem.derived_xattrs.empty() ? co_await CoListXattrNamesWhole(fd)
                                        : co_await CoListXattrNamesAtOnce(fd);
  if (!names.ok()) {
    if (IsXattrUnsupported(names.status())) co_return xattrs;
    co_return names.status();
  }
  for (std::string &name : *names) {
    if (IsDerivedXattr(filesystem, name)) continue;
    absl::StatusOr<std::string> value = co_await CoGetXattrWhole(fd, name);
    CO_RETURN_IF_ERROR(AddXattr(xattrs, std::move(name), std::move(value)));
  }
  co_return xattrs;
}

// `own`, which is OwnXattrsOf's, and the ACL that dcfs makes for the kernel
// (BackingFilesystem::nfs4_acls) of an object of mode `mode`, which is read
// with blocking calls (F4157).
absl::StatusOr<std::vector<std::pair<std::string, std::string>>> WithTheMadeAcl(
    Context &ctx, const FileDescriptor &fd, mode_t mode,
    absl::StatusOr<std::vector<std::pair<std::string, std::string>>> own) {
  const BackingFilesystem &filesystem = ctx.filesystem;
  NoteIfRootIsRefused(ctx, own.status());
  ASSIGN_OR_RETURN((std::vector<std::pair<std::string, std::string>> xattrs),
                   std::move(own));
  // Of a directory, as each walk asks for it, and of a file with user.* xattrs,
  // whose readers it decides about, while the server's disk is up. Another
  // file's is read when the kernel first asks, with an open to come (Getxattr).
  // One that cannot be read is not known, for the question to meet the error,
  // and its siblings are listed.
  bool has_user_xattr = absl::c_any_of(xattrs, [](const auto &xattr) {
    return xattr.first.starts_with("user.");
  });
  if (filesystem.nfs4_acls && (S_ISDIR(mode) || has_user_xattr)) {
    absl::StatusOr<std::string> acl = AclOf(fd, mode);
    if (acl.ok()) {
      xattrs.emplace_back(kAclAccessXattr, *std::move(acl));
    } else {
      LOG(WARNING) << "could not read an NFSv4 ACL of a listing, asked again "
                      "at its next use: "
                   << acl.status();
    }
  }
  return xattrs;
}

// All xattrs that dcfs records of an object of mode `mode`.
absl::StatusOr<std::vector<std::pair<std::string, std::string>>> XattrsOf(
    Context &ctx, const FileDescriptor &fd, mode_t mode) {
  return WithTheMadeAcl(ctx, fd, mode, OwnXattrsOf(ctx.filesystem, fd));
}

// A name as getdents64 gives it, in the memory of a DirectoryNames.
struct ListedName {
  uint64_t ino = 0;
  std::string_view name;
  mode_t type = 0;  // S_IFMT's bits; 0 if the listing does not say
};

// A directory open to be listed. OpenToList alone makes one, and what lists
// takes nothing else, or a DirectoryNames made of one: so no listing moves an
// access time.
class DirectoryToList {
 public:
  const FileDescriptor &fd() const { return fd_; }
  DirectoryNames ReadFrom(int64_t epoch) && { return {std::move(fd_), epoch}; }

 private:
  friend absl::StatusOr<DirectoryToList> OpenToList(Context &ctx,
                                                    Request &request,
                                                    InodeId dir);
  explicit DirectoryToList(FileDescriptor fd) : fd_(std::move(fd)) {}
  FileDescriptor fd_;
};

// Reads the next part of `names`, as one getdents64 into `buf` returns it.
// Whether there may be more.
absl::StatusOr<bool> ReadNames(Context &ctx, Request &request,
                               std::span<uint64_t> buf, DirectoryNames &names)
    ABSL_EXCLUSIVE_LOCKS_REQUIRED(kMayWaitForDisk) {
  BackingCall(ctx, request, "getdents64");
  absl::StatusOr<ssize_t> got =
      BackingGetdents64(names.fd(), buf.data(), buf.size_bytes());
  NoteIfRootIsRefused(ctx, got.status());
  ASSIGN_OR_RETURN(ssize_t nbytes, std::move(got));
  if (nbytes == 0) return false;
  // Each record is a whole number of words, so that the next is aligned.
  size_t bytes = static_cast<size_t>(nbytes);
  if (bytes % sizeof(uint64_t) != 0) {
    return ProducedErrnoToStatus(
        EIO, absl::StrCat("getdents64: ", bytes, " bytes, no whole records"));
  }
  std::span<uint64_t> part = buf.first(bytes / sizeof(uint64_t));
  names.AddPart(std::vector<uint64_t>(part.begin(), part.end()));
  return true;
}

// Appends to `listed` the names of `part`, without "." and "..", and without
// those of `names` that changed since they were read.
absl::Status ListPart(const DirectoryNames &names,
                      const std::vector<uint64_t> &part,
                      std::vector<ListedName> &listed) {
  // A record that does not fit fails the listing: the names before it are
  // not all of them, and a listing recorded without the rest would make
  // them absent.
  return ForEveryDirent(
      SpanOf(reinterpret_cast<const char *>(part.data()),
             part.size() * sizeof(uint64_t)),
      [&](const Dirent &dirent) {
        if (dirent.name == "." || dirent.name == "..") return;
        if (names.changed().contains(dirent.name)) return;
        listed.push_back({.ino = dirent.ino,
                          .name = dirent.name,
                          .type = ModeOfDirentType(dirent.type)});
      });
}

// How many names the file `ino` has that no program is told of.
uint64_t HiddenLinksOf(const Context &ctx, uint64_t ino) {
  return ctx.hidden_files.has_value() ? ctx.hidden_files->LinksOf(ino) : 0;
}

// What PopulateDirectory learns about one child in its I/O phase.
struct ChildRecord {
  // The object, held until its row is in the cache (UpsertInode says why). Not
  // open if it is the caller's who probed it (ProbeObject).
  FileDescriptor held;
  std::string name;
  FileHandle handle;
  struct statx stx{};
  uint64_t hidden_links = 0;  // those that `stx` was read without
  uint64_t backing_gen = 0;
  // Asked of a directory's child alone (ProbeChild): what dcfs has just made is
  // born dirty.
  StatOnDisk on_disk = StatOnDisk::kNotKnownToDiffer;
  // Nullopt: not a symlink, or one whose target the cache holds already.
  std::optional<std::string> symlink_target;
  // Nullopt: not read whole (see ProbeObject).
  std::optional<std::vector<std::pair<std::string, std::string>>> xattrs;
};

// Records the xattrs a probe read, or forgets what `id` has where it could
// not read them whole, so that no stale set stays complete. Leaves them
// alone if `snapshot` may not fill `id`.
absl::Status RecordXattrs(Context &ctx, CacheFill snapshot, InodeId id,
                          const ChildRecord &record) {
  if (!CanFill(ctx, snapshot, id)) return absl::OkStatus();
  // A dead mount's write of `id` removes security.capability on the backing
  // filesystem alone (DeadMountMayWrite; formal/dcfs_borndirty.tla,
  // ChildCap), as a mapping's punch does while `id`'s written hold stands
  // (MayBePunched; formal/dcfs_atime.tla, CapFillable): nothing read now
  // stays true. (A fill keeps only the capability unknown while the hold
  // stands, MayRecordCapability; the probe of a relinked object, which no
  // model with mappings has (dcfs_atime.tla's ASSUME), records nothing.)
  if (DeadMountMayWrite(ctx, id) || MayBePunched(ctx, id)) {
    return MarkXattrsUnknown(ctx, id);
  }
  if (record.xattrs.has_value()) {
    return ReplaceXattrs(ctx, id, *record.xattrs);
  }
  return MarkXattrsUnknown(ctx, id);
}

// Backing inode numbers at or above 2^63 are reserved: the subvolume
// stubs' nodeids are there (kSubvolumeNodeidBase). Where a nodeid is made of
// the backing inode number, those at or above 2^62 are (kDerivedNodeidBase),
// with which it would reach the stubs'. No such filesystem hands one out
// (ext4's are 32-bit, xfs's below 2^56, btrfs's objectids count up from 256),
// so the object is refused, loudly, rather than served: ENOTSUP for whatever
// operation reached it. `what` names the object in the status, which the
// request's handler logs at ERROR (docs/style.md 1.7).
absl::Status RefuseReservedIno(const BackingFilesystem &filesystem,
                               const struct statx &stx, std::string_view what) {
  uint64_t limit = filesystem.handle_format.has_value()
                       ? kSubvolumeNodeidBase - kDerivedNodeidBase
                       : kSubvolumeNodeidBase;
  if (stx.stx_ino < limit) return absl::OkStatus();
  return ProducedErrnoToStatus(
      ENOTSUP, absl::StrCat("Backing inode number ", stx.stx_ino, " of ", what,
                            " is at or above 2^", std::bit_width(limit) - 1,
                            ", the range reserved for boundary stubs"));
}

// Whether the cache holds the target of the symlink `record` identifies. A
// symlink's target never changes while the object lives (no syscall sets
// it), and one the backing may have lost is forgotten (RecoverDirty), so a
// target held for the same object (RowOfBackingObject) is the backing's.
absl::StatusOr<bool> HoldsTargetOf(Context &ctx, const ChildRecord &record) {
  ASSIGN_OR_RETURN(
      std::optional<InodeId> id,
      RowOfBackingObject(ctx, record.handle, record.backing_gen, record.stx));
  if (!id.has_value()) return false;
  absl::Status held = CachedReadlink(ctx, *id).status();
  if (absl::IsNotFound(held)) return false;
  RETURN_IF_ERROR(held);
  return true;
}

// Reads everything the cache stores about the object `fd` names -- already
// open, and already statx'd into `stx` -- beyond what the caller already
// knows: its file handle (identified by `device`, the containing
// directory's device -- a boundary child never reaches here, see
// ProbeChild), inode generation, its target if it is a symlink whose target
// the cache does not hold (ReadTarget), and its xattrs. Shared by
// ProbeChild (an existing directory entry) and RecordNewChild (a freshly
// created object, which cannot be a boundary).
absl::StatusOr<ChildRecord> ProbeObject(Context &ctx, const FileDescriptor &fd,
                                        std::string_view name,
                                        const struct statx &stx)
    ABSL_EXCLUSIVE_LOCKS_REQUIRED(kMayWaitForDisk) {
  RETURN_IF_ERROR(
      RefuseReservedIno(ctx.filesystem, stx,
                        absl::StrCat("the object named ", EscapeBytes(name))));
  ChildRecord record;
  record.name = std::string(name);
  record.stx = stx;
  record.hidden_links = HiddenLinksOf(ctx, stx.stx_ino);
  ASSIGN_OR_RETURN(record.handle, FileHandle::FromFd(fd));
  ASSIGN_OR_RETURN(
      record.backing_gen,
      GenerationOf(ctx.filesystem, record.handle, fd, stx.stx_mode));
  if (S_ISLNK(stx.stx_mode)) {
    ASSIGN_OR_RETURN(bool held, HoldsTargetOf(ctx, record));
    if (!held) {
      ASSIGN_OR_RETURN(record.symlink_target,
                       ReadTarget(ctx, record.handle, stx.stx_size));
    }
  }
  // One that cannot be read (a value that grew since it was sized, an ACL that
  // is none) fails no lookup, listing, create or link on the backing, so the
  // xattrs stay unknown and a client's own request reads them (RecordXattrs).
  // An object that the server keeps from root is not served.
  absl::StatusOr<std::vector<std::pair<std::string, std::string>>> xattrs =
      XattrsOf(ctx, fd, stx.stx_mode);
  if (xattrs.ok()) {
    record.xattrs = *std::move(xattrs);
  } else if (SaysRootIsRefused(ctx, xattrs.status())) {
    return xattrs.status();
  } else if (ErrnoOf(xattrs.status()) != ERANGE) {
    LOG(WARNING) << "could not read the xattrs of " << EscapeBytes(name)
                 << ", asked again at their next use: " << xattrs.status();
  }
  return record;
}

// Logs that `name` under `dir` is refused because it is a subvolume
// boundary (docs/limitations.md): a subvolume has an st_dev of
// its own, and one st_dev is what makes backing inode numbers (st_ino,
// shown to users unchanged) unambiguous. No de-duplication: once `dir` is
// fully populated and the refusal is persisted (see
// PopulateDirectory/SetRefused), a later lookup answers straight from the
// cache without ever calling this again, so in practice this logs at most
// once per (dir, name) per populate of `dir` -- which itself only happens
// again if something marks `dir` incomplete (e.g. an out-of-band change; see
// ReconcileAttrs), a rare enough event that re-logging then is fine.
void LogRefusedBoundary(InodeId dir, std::string_view name) {
  // Shown at --v=1, not as an error: the layout asks for the refusal on
  // every cold listing (dcfs(8), "Flags"). A VLOG_IS_ON guard on LOG(INFO), not
  // VLOG(1): the style check counts a VLOG as a const local
  // (tools/style_checks_allow.txt).
  if (VLOG_IS_ON(1)) {
    LOG(INFO) << "boundary " << EscapeBytes(name) << " under inode " << dir
              << " is served as an empty stub directory: nothing inside it "
                 "is cached or served (ENOTSUP); mount the subvolume, or the "
                 "share the NFS client would mount there, over it (one dcfs "
                 "serves one filesystem; see dcfs(8))";
  }
  // Kernel-supported FUSE submounts would plug in here: given
  // FUSE_ATTR_SUBMOUNT on this entry's fuse_entry_out and a distinct
  // st_dev the kernel assigns it, the kernel treats the entry as the root
  // of a separate super_block instead of relying on dcfs's own inode
  // numbers being unique across filesystems. That needs an INIT-time
  // opt-in on /dev/fuse (virtiofs has it today; see amendment 12) and is
  // left for later.
}

// Logs that `name` under `dir` is refused for `why` (WhyNamesCannotBeKept): an
// error, as nobody asked for it. As often as LogRefusedBoundary.
void LogRefusedNames(InodeId dir, std::string_view name, std::string_view why) {
  LOG(ERROR) << "directory " << EscapeBytes(name) << " under inode " << dir
             << " is " << why
             << ": the names in such a directory are not always the same, so "
                "dcfs cannot cache them. It is served as an empty stub "
                "directory: everything inside it is refused (ENOTSUP); mount "
                "the directory itself over it (see dcfs(8))";
}

// A subvolume boundary a probe met: its root's statx (the stub's
// attributes) and the stub's identity, or why it could not be had (a failed
// BTRFS_IOC_GET_SUBVOL_INFO): the name is then left unknown.
struct RefusedBoundary {
  struct statx root{};
  absl::StatusOr<BoundaryIdentity> identity;
};

// The identity of the stub served for the boundary open as `fd` (statx'd into
// `stx`): a subvolume's is derived from its tree id and uuid. An automount
// point, whose number is the server's, and the directory in a snapshot that
// stands for a nested subvolume (`filesystem.empty_subvolume_dir_ino`;
// kernel_facts_btrfs_subvol_test, row F1346) have none of their own to ask for.
absl::StatusOr<BoundaryIdentity> IdentifyBoundary(
    const BackingFilesystem &filesystem, const FileDescriptor &fd,
    const struct statx &stx) {
  if (IsAutomountPoint(stx) ||
      filesystem.empty_subvolume_dir_ino == stx.stx_ino) {
    return Placeholder{};
  }
  ASSIGN_OR_RETURN(SubvolumeInfo info, GetSubvolumeInfo(fd));
  return DeriveSubvolumeIdentity(info);
}

// `stx` with the links alone that a program may know of.
struct statx WithoutHiddenLinks(const Context &ctx, struct statx stx) {
  stx.stx_nlink -= static_cast<uint32_t>(
      std::min(uint64_t{stx.stx_nlink}, HiddenLinksOf(ctx, stx.stx_ino)));
  return stx;
}

// Whether `name` in `dir_fd` (InodeId `dir`) is dcfs's own, for the removed
// file `fd`: no program is told of it. One that a run before this one left is
// this one's from here on.
absl::StatusOr<bool> IsHiddenFile(Context &ctx, const FileDescriptor &dir_fd,
                                  InodeId dir, std::string_view name,
                                  const FileDescriptor &fd) {
  if (!ctx.hidden_files.has_value() || !MayBeHiddenName(name)) return false;
  HiddenNameFile file;
  ASSIGN_OR_RETURN(struct statx stx,
                   BackingStatx(fd, "", AT_EMPTY_PATH, STATX_INO));
  file.ino = stx.stx_ino;
  ASSIGN_OR_RETURN(file.handle, FileHandle::FromFd(fd));
  ASSIGN_OR_RETURN(file.directory, FileHandle::FromFd(dir_fd));
  if (!IsHiddenName(ctx.hidden_files->key(), name, file)) return false;
  if (ctx.hidden_files->Found(file.ino,
                              {.directory = dir, .name = std::string(name)})) {
    RETURN_IF_ERROR(MarkHiddenNameFound(ctx, dir, file.ino));
  }
  return true;
}

// A descriptor to ask xfs about an inode through: SOURCE's root, or one on
// another mount of the filesystem where SOURCE's is idmapped, which xfs answers
// nothing on.
absl::StatusOr<const FileDescriptor *> ToAskXfs(
    Context &ctx, const ProcDir *absl_nullable proc) {
  ASSIGN_OR_RETURN(const FileDescriptor *source, ctx.mounts.Get());
  if (!ctx.mounts.source_is_idmapped()) return source;
  if (ctx.mounts.unmapped().has_value()) return &*ctx.mounts.unmapped();
  if (proc == nullptr) {
    return FailedPreconditionErrorBuilder() << "no /proc to find its mount in";
  }
  ASSIGN_OR_RETURN(FileDescriptor unmapped,
                   OpenUnmapped(*proc, *source, MountFor::kReading));
  return &ctx.mounts.SetUnmapped(std::move(unmapped));
}

absl::StatusOr<StatOnDisk> AskWithStatOf(Context &ctx, Request &request,
                                         const struct statx &stx)
    ABSL_EXCLUSIVE_LOCKS_REQUIRED(kMayWaitForDisk) {
  // (btrfs looks in the tree of the subvolume that it is asked through, on an
  // idmapped mount too: fs/btrfs/ioctl.c:btrfs_ioctl_tree_search, Linux v6.18.)
  // Read, not pinned: else a sound file is read once more after a reboot, which
  // NewCacheRebootTest shows through dcfs.
  ASSIGN_OR_RETURN(const FileDescriptor *root,
                   ctx.filesystem.disk_record == DiskRecord::kXfsBulkstat
                       ? ToAskXfs(ctx, ctx.proc)
                       : ctx.mounts.Get());
  BackingCall(ctx, request, "AskTheDisk");
  return AskTheDisk(ctx.filesystem, *root, stx);
}

// What the disk has of what the kernel showed just now as `stx`, for the row
// that it is to get. A file that is not answered for is taken to differ: it is
// then read once more after the next boot, and never believed for nothing.
StatOnDisk CompareWithDisk(Context &ctx, Request &request,
                           const struct statx &stx)
    ABSL_EXCLUSIVE_LOCKS_REQUIRED(kMayWaitForDisk) {
  if (!ctx.filesystem.disk_record.has_value() || !S_ISREG(stx.stx_mode)) {
    return StatOnDisk::kNotKnownToDiffer;
  }
  absl::StatusOr<StatOnDisk> asked = AskWithStatOf(ctx, request, stx);
  if (asked.ok()) return *asked;
  LOG(WARNING) << "SOURCE's filesystem did not say what the disk has of inode "
               << stx.stx_ino << ", which is read again after the next reboot: "
               << asked.status();
  return StatOnDisk::kDiffers;
}

// Reads everything the cache stores about child `name` of `dir_fd`
// (InodeId `dir`). nullopt if the child vanished before it could be opened
// (ENOENT racing the listing) or if it is a subvolume boundary
// (IsBoundary), which is not cached as a normal child: `refused` tells the
// two apart (set only for a boundary, to its root and identity) so the
// caller (PopulateDirectory, ResolveName) can persist the refusal and its
// stub instead of just dropping the name: see SetRefused and this
// file's top comment on why it must never be cached as a plain negative
// entry.
//
// `on_read` is called with what the probe read as soon as it is known (after
// the openat and statx, before anything else): the read point a protocol
// event must mark (see ResolveName).
absl::StatusOr<std::optional<ChildRecord>> ProbeChild(
    Context &ctx, Request &request, const FileDescriptor &dir_fd,
    const struct statx &dir_stx, InodeId dir, std::string_view name,
    std::optional<RefusedBoundary> &refused,
    absl::FunctionRef<void(const NameProbe &)> on_read)
    ABSL_EXCLUSIVE_LOCKS_REQUIRED(kMayWaitForDisk) {
  refused.reset();
  RETURN_IF_ERROR(SettleNamesIn(ctx, request, dir));
  // Everything below reads through this one fd, so all of it describes the
  // same object even if `name` is replaced meanwhile.
  absl::StatusOr<FileDescriptor> child =
      BackingOpenat(dir_fd, name, O_PATH | O_NOFOLLOW);
  if (!child.ok()) {
    if (ErrnoOf(child.status()) == ENOENT) {
      VLOG(1) << "child " << EscapeBytes(name)
              << " vanished while listing its directory";
      on_read({.kind = NameProbe::Kind::kAbsent});
      return std::nullopt;
    }
    return child.status();
  }
  ASSIGN_OR_RETURN(bool hidden, IsHiddenFile(ctx, dir_fd, dir, name, *child));
  if (hidden) {
    on_read({.kind = NameProbe::Kind::kAbsent});
    return std::nullopt;
  }
  ASSIGN_OR_RETURN(struct statx stx, StatFd(ctx, request, *child));

  if (IsBoundary(dir_stx, stx)) {
    refused = RefusedBoundary{
        .root = stx, .identity = IdentifyBoundary(ctx.filesystem, *child, stx)};
    LogRefusedBoundary(dir, name);
    on_read({.kind = NameProbe::Kind::kRefused});
    return std::nullopt;
  }
  ASSIGN_OR_RETURN(std::optional<std::string_view> why,
                   WhyNamesCannotBeKept(ctx.filesystem, *child, stx));
  if (why.has_value()) {
    // It has an inode number of its own on SOURCE's filesystem, but the row of
    // a stub has none (SubvolumeRow), as an automount point's.
    refused = RefusedBoundary{.root = stx, .identity = Placeholder{}};
    LogRefusedNames(dir, name, *why);
    on_read({.kind = NameProbe::Kind::kRefused});
    return std::nullopt;
  }
  on_read(ProbeOf(stx));

  ASSIGN_OR_RETURN(ChildRecord record, ProbeObject(ctx, *child, name, stx));
  record.on_disk = CompareWithDisk(ctx, request, stx);
  record.held = *std::move(child);
  return record;
}

// The change time `stx` gives, if it gives one. One in second 0 is made up, by
// a filesystem that keeps none for its root (fs/fat/inode.c:fat_read_root,
// Linux v6.18).
std::optional<absl::Time> KnownCtime(const struct statx &stx) {
  std::optional<StatxTimeSet> times = StatxTimes(stx);
  if (!times.has_value() || stx.stx_ctime.tv_sec == 0) return std::nullopt;
  return times->ctime;
}

struct RootProbe {
  RootIdentity identity;
  int64_t f_type = 0;  // statfs(2)'s
  BackingFilesystem filesystem = {};
  struct statx stx{};
  size_t name_max = 0;
  bool subvolume_read_only = false;
};

absl::StatusOr<RootProbe> Probe(Context &ctx, Request &request,
                                const FileDescriptor &source_fd)
    ABSL_EXCLUSIVE_LOCKS_REQUIRED(kMayWaitForDisk) {
  RootProbe probe;
  // No database access below: one check covers every call.
  BackingCall(ctx, request,
              "IdentifySource, fstatfs, statx, name_to_handle_at");
  ASSIGN_OR_RETURN(IdentifiedSource source, IdentifySource(source_fd));
  probe.identity.source = source.identity;
  probe.subvolume_read_only = source.subvolume_read_only;
  ASSIGN_OR_RETURN(struct statfs sfs, BackingFstatfs(source_fd));
  probe.f_type = static_cast<int64_t>(sfs.f_type);
  ASSIGN_OR_RETURN(struct utsname kernel, syscalls::uname());
  probe.filesystem = BackingFilesystemFor(probe.f_type, kernel.release);
  // ext4, xfs and btrfs report their exact byte limit (255; Linux v7.3-rc7
  // fs/ext4/super.c:7012, fs/xfs/xfs_super.c:982, fs/btrfs/super.c:1815).
  // Pinned: NameLimitFactsTest.ANameOverStatfsNamelenIsEnametoolong
  probe.name_max = static_cast<size_t>(sfs.f_namelen);
  ASSIGN_OR_RETURN(probe.stx,
                   BackingStatx(source_fd, "", AT_EMPTY_PATH, kAttrMask));
  if (!S_ISDIR(probe.stx.stx_mode)) {
    return ErrnoToStatus(ENOTDIR, "The source is not a directory");
  }
  RETURN_IF_ERROR(
      RefuseReservedIno(probe.filesystem, probe.stx, "the source directory"));
  RETURN_IF_ERROR(RefuseIfNamesCannotBeKept(probe.filesystem, source_fd,
                                            probe.stx, "the source directory"));
  probe.identity.backing_ino = probe.stx.stx_ino;
  probe.identity.btime = KnownBtime(probe.stx);
  probe.identity.ctime = KnownCtime(probe.stx);
  absl::StatusOr<FileHandle> handle = FileHandle::FromFd(source_fd);
  if (!handle.ok() && ErrnoOf(handle.status()) == EOVERFLOW) {
    return absl::StatusBuilder(handle.status())
           << "SOURCE's file handles are longer than Linux takes ("
           << MAX_HANDLE_SZ
           << " bytes; an NFS client's hold the server's), and dcfs reaches "
              "objects only by handle";
  }
  ASSIGN_OR_RETURN(probe.identity.handle, std::move(handle));
  ASSIGN_OR_RETURN(probe.identity.backing_gen,
                   GenerationOf(probe.filesystem, probe.identity.handle,
                                source_fd, probe.stx.stx_mode));
  return probe;
}

}  // namespace

absl::StatusOr<MountFlags> SourceMountFlags(const FileDescriptor &source_fd) {
  ASSIGN_OR_RETURN(struct statvfs vfs, BackingFstatvfs(source_fd));
  return MountFlagsOf(vfs);
}

absl::StatusOr<RootIdentity> ProbeRoot(Context &ctx, Request &request,
                                       const FileDescriptor &source_fd) {
  ASSIGN_OR_RETURN(RootProbe probe, Probe(ctx, request, source_fd));
  ctx.filesystem = probe.filesystem;
  return probe.identity;
}

absl::StatusOr<ObjectNow> LookAtObject(Context &ctx, Request &request,
                                       const FileDescriptor &source_fd,
                                       const CachedObject &object) {
  BackingCall(ctx, request, "open_by_handle_at, statx");
  absl::StatusOr<struct statx> stx = [&]() -> absl::StatusOr<struct statx> {
    ASSIGN_OR_RETURN(FileDescriptor fd,
                     object.handle.OpenOn(source_fd, O_PATH | O_NOFOLLOW));
    return BackingStatx(fd, "", AT_EMPTY_PATH, kAttrMask);
  }();
  if (!stx.ok()) {
    if (ErrnoOf(stx.status()) == ESTALE) return ObjectNow::kNoAnswer;
    return stx.status();
  }
  if (stx->stx_ino != object.ino) return ObjectNow::kChanged;
  std::optional<absl::Time> ctime = KnownCtime(*stx);
  if (!ctime.has_value()) return ObjectNow::kNoAnswer;
  return *ctime == object.ctime ? ObjectNow::kUnchanged : ObjectNow::kChanged;
}

namespace {
// The sync a fresh database owes (defined below, beside SyncEveryBacking).
absl::Status SyncIfOwed(Context &ctx, Request &request)
    ABSL_EXCLUSIVE_LOCKS_REQUIRED(kMayWaitForDisk);
}  // namespace

absl::Status InitRoot(Context &ctx, Request &request,
                      FileDescriptor source_fd) {
  CacheFill snapshot = BeginFill(ctx);
  ASSIGN_OR_RETURN(RootProbe probe, Probe(ctx, request, source_fd));
  // The access-time rule reads mirror (step 23.3): the source mount's.
  BackingCall(ctx, request, "fstatvfs");
  ASSIGN_OR_RETURN(struct statvfs vfs, BackingFstatvfs(source_fd));
  ctx.filesystem = probe.filesystem;
  if (!ctx.filesystem.mount_flags_rule_atime || (vfs.f_flag & ST_NOATIME)) {
    ctx.atime = AtimePolicy::kNever;
  } else {
    ctx.atime = (vfs.f_flag & ST_RELATIME) ? AtimePolicy::kRelative
                                           : AtimePolicy::kStrict;
  }
  ctx.source_nodiratime = (vfs.f_flag & ST_NODIRATIME) != 0;
  ctx.source_subvolume_read_only = probe.subvolume_read_only;
  if (!ctx.filesystem.derived_xattrs.empty()) {
    ASSIGN_OR_RETURN(ctx.derived_xattr_names,
                     DerivedXattrNames(ctx.filesystem, source_fd));
  }
  ASSIGN_OR_RETURN(ctx.unsupported_xattrs,
                   UnsupportedXattrs(ctx.filesystem, source_fd));
  AskHowToSync(probe.f_type, source_fd, ctx.filesystem);
  ctx.syncfs_fails_if_stopped = ctx.filesystem.syncfs_fails_when_stopped;
  bool each_file =
      LookForHeldTimes(ctx) &&
      ctx.filesystem.sync_scheme == SyncScheme::kOneCommitProvedLater;
  LOG_IF(WARNING, each_file)
      << "the source's mount has lazytime, or its flags cannot be read: each "
         "file that changes gets an fsync of its own at a sync point";
  if (!ctx.filesystem.has_own_choices) {
    LOG(WARNING) << GenericWayWarning(probe.f_type);
  }
  ctx.name_max = probe.name_max;
  // Startup has set a duplicate already, which stays.
  if (!ctx.mounts.Get().ok()) ctx.mounts.Set(std::move(source_fd));
  // Before the first fill, which the root's is: a commit of what the
  // backing holds could reach the cache's disk before the backing's own
  // writeback, and a power loss would leave the cache naming a state the
  // backing lost with no dirty row to say so (formal/durability.tla,
  // UnsyncedIsDirty). Needs ctx.mounts and the read-only and stopped-source
  // facts above (SyncfsMadeDurable).
  RETURN_IF_ERROR(SyncIfOwed(ctx, request));
  RETURN_IF_ERROR(ctx.db.Transaction([&]() -> absl::Status {
    RETURN_IF_ERROR(UpsertRoot(ctx, snapshot, probe.identity.handle, probe.stx,
                               probe.identity.backing_gen));
    return EnsureDirectory(ctx, kRootInode);
  }));
  // Model: a whole getattr fill of the root (nothing is in flight yet); a
  // statx whose times are not times leaves the root's attributes unknown.
  ctx.events->RootRecorded(ctx, StatxTimesAreTimes(probe.stx));
  return absl::OkStatus();
}

namespace {

bool MayHaveGeneration(mode_t mode) { return S_ISREG(mode) || S_ISDIR(mode); }

// FS_IOC_GETVERSION rejects O_PATH fds, so it is asked through a real one,
// which is opened with these. O_NONBLOCK and O_NOCTTY are belt and braces: only
// regular files and directories get here.
constexpr int kGenerationFlags = O_RDONLY | O_NONBLOCK | O_NOCTTY | O_CLOEXEC;

// The generation that `gen` tells, or 0 if it says that there is none to read.
absl::StatusOr<uint64_t> GenerationOrNone(const absl::StatusOr<uint32_t> &gen) {
  if (gen.ok()) return *gen;
  switch (ErrnoOf(gen.status())) {
    case ENOTTY:
    case EOPNOTSUPP:
    case ENOSYS:
    case EACCES:
    case EPERM:
      VLOG(1) << "no inode generation, treating it as unknown: "
              << gen.status();
      return 0;
    default:
      return gen.status();
  }
}

}  // namespace

co::Co<absl::StatusOr<uint64_t>> CoReadGeneration(
    const FileDescriptor &opath_fd, mode_t mode) {
  if (!MayHaveGeneration(mode)) co_return 0;
  absl::StatusOr<FileDescriptor> fd = co_await co::syscalls::openat(
      DirFd::Cwd(), ProcFdPath(opath_fd), kGenerationFlags);
  uint32_t generation = 0;
  absl::Status asked = fd.status();
  if (asked.ok()) {
    asked = (co_await co::syscalls::ioctl<FS_IOC_GETVERSION>(*fd, &generation))
                .status();
  }
  co_return GenerationOrNone(asked.ok() ? absl::StatusOr<uint32_t>(generation)
                                        : asked);
}

absl::StatusOr<uint64_t> ReadGeneration(const FileDescriptor &opath_fd,
                                        mode_t mode) {
  if (!MayHaveGeneration(mode)) return 0;
  absl::StatusOr<FileDescriptor> fd = ReopenFd(opath_fd, kGenerationFlags);
  return GenerationOrNone(fd.ok() ? GetInodeGeneration(*fd)
                                  : absl::StatusOr<uint32_t>(fd.status()));
}

namespace {

// What ReadGeneration says, of a handle that holds it.
absl::StatusOr<uint64_t> GenerationInHandle(HandleFormat format,
                                            const FileHandle &handle,
                                            mode_t mode) {
  if (!MayHaveGeneration(mode)) return 0;
  ASSIGN_OR_RETURN(HandleIdentity identity, ReadHandle(format, handle));
  return identity.generation;
}

}  // namespace

absl::StatusOr<uint64_t> GenerationOf(const BackingFilesystem &filesystem,
                                      const FileHandle &handle,
                                      const FileDescriptor &fd, mode_t mode) {
  if (!filesystem.has_generations) return 0;
  if (filesystem.handle_format.has_value()) {
    return GenerationInHandle(*filesystem.handle_format, handle, mode);
  }
  return ReadGeneration(fd, mode);
}

co::Co<absl::StatusOr<uint64_t>> CoGenerationOf(
    const BackingFilesystem &filesystem, const FileHandle &handle,
    const FileDescriptor &fd, mode_t mode) {
  if (!filesystem.has_generations) co_return 0;
  if (filesystem.handle_format.has_value()) {
    co_return GenerationInHandle(*filesystem.handle_format, handle, mode);
  }
  co_return co_await CoReadGeneration(fd, mode);
}

absl::Status ReconcileAttrs(Context &ctx, CacheFill snapshot, InodeId id,
                            const CachedAttr &cached,
                            const struct statx &fresh) {
  // Out-of-band change detection, only where it is free: dcfs requires
  // exclusive access to the backing trees, but whenever it holds a fresh
  // statx anyway (VerifyBackingIdentity on every handle open,
  // PopulateDirectory probing each child), it compares it with the cached
  // attributes and, if they disagree, logs it and adopts the fresh ones; a
  // statx whose times are not all times leaves them unknown (UpdateAttr).
  // No syscall is added for this: a path without a statx in hand (OpenRoot,
  // cache hits) detects nothing, and atime/blocks are not compared (reads
  // and delayed allocation change those legitimately). A valid row has its
  // times (TriState), so `cached.times` is empty only in an invalid row.
  if (!cached.valid || !cached.times.has_value()) return absl::OkStatus();
  // A mutation of `id` since `cached` was read (or still in flight) is not
  // an out-of-band change, and `fresh` may predate it: nothing to learn.
  if (!CanFill(ctx, snapshot, id)) return absl::OkStatus();
  std::vector<std::string> diffs;
  auto check = [&](unsigned int mask, std::string_view field, bool differs,
                   const std::string &from, const std::string &to) {
    if ((fresh.stx_mask & mask) != mask || !differs) return;
    diffs.push_back(absl::StrCat(field, " ", from, " -> ", to));
  };
  const StatFields &st = cached.st;
  check(STATX_TYPE | STATX_MODE, "mode", st.st_mode != fresh.stx_mode,
        absl::StrFormat("0%o", st.st_mode),
        absl::StrFormat("0%o", fresh.stx_mode));
  check(STATX_UID, "uid", st.st_uid != fresh.stx_uid, absl::StrCat(st.st_uid),
        absl::StrCat(fresh.stx_uid));
  check(STATX_GID, "gid", st.st_gid != fresh.stx_gid, absl::StrCat(st.st_gid),
        absl::StrCat(fresh.stx_gid));
  check(STATX_NLINK, "nlink", st.st_nlink != fresh.stx_nlink,
        absl::StrCat(st.st_nlink), absl::StrCat(fresh.stx_nlink));
  check(STATX_SIZE, "size", static_cast<uint64_t>(st.st_size) != fresh.stx_size,
        absl::StrCat(st.st_size), absl::StrCat(fresh.stx_size));
  // The times are the fields', each judged on its own. A field that is no
  // time has nothing to compare and differs from any row, as SameAttrs
  // says, so a directory whose mtime or ctime is no time is relisted; the
  // fields that are times are compared as usual and named only if they
  // differ.
  RawTimes raw = RawTimesOf(fresh);
  auto time_differs = [&](unsigned int mask, std::string_view field,
                          absl::Time cached_time,
                          const struct timespec &raw_time) {
    absl::StatusOr<absl::Time> fresh_time = FromTimespec(raw_time);
    if (!fresh_time.ok()) {
      bool differs = (fresh.stx_mask & mask) != 0;
      check(mask, field, differs, FormatTimeOf(cached_time),
            absl::StrCat("not a time (", fresh_time.status().ToString(), ": ",
                         FormatTime(raw_time.tv_sec,
                                    static_cast<uint32_t>(raw_time.tv_nsec)),
                         ")"));
      return differs;
    }
    bool differs = (fresh.stx_mask & mask) != 0 && cached_time != *fresh_time;
    check(mask, field, differs, FormatTimeOf(cached_time),
          FormatTimeOf(*fresh_time));
    return differs;
  };
  bool mtime_differs =
      time_differs(STATX_MTIME, "mtime", cached.times->mtime, raw.mtime);
  bool ctime_differs =
      time_differs(STATX_CTIME, "ctime", cached.times->ctime, raw.ctime);
  // The atime is not compared (a read changes it), but one that is no time
  // is named: such a statx is never cached, so the row is left unknown
  // below (WriteAttrs) even when every other field agrees.
  if (!FromTimespec(raw.atime).ok()) {
    time_differs(STATX_ATIME, "atime", cached.times->atime, raw.atime);
  }
  if (diffs.empty()) return absl::OkStatus();
  // A mountpoint's directory changes below its mount by design
  // (Context::mountpoints): its attributes are adopted, with no warning and
  // nothing else marked, since dcfs serves nothing of it.
  if (ctx.mountpoints.Covers(id)) {
    return ctx.db.Transaction([&] { return WriteAttrs(ctx, id, fresh); });
  }

  bool is_dir = S_ISDIR(fresh.stx_mode);
  bool relist = is_dir && (mtime_differs || ctime_differs);
  LOG(WARNING) << "inode " << id
               << ": out-of-band change on the backing filesystem "
                  "(unsupported): "
               << absl::StrJoin(diffs, ", ") << "; "
               << (StatxTimesAreTimes(fresh)
                       ? "adopting the new attributes"
                       : "leaving the attributes unknown (a time that is no "
                         "time is not adopted)")
               << (relist ? ", relisting the directory" : "")
               << (ctime_differs ? ", rereading its xattrs" : "");
  // The fresh statx is already in hand, so reacting costs no I/O: record it
  // (which adopts it, or, for times that are not all times, leaves the
  // attributes unknown), and mark unknown whatever else the change may have
  // touched unseen.
  RETURN_IF_ERROR(ctx.db.Transaction([&]() -> absl::Status {
    RETURN_IF_ERROR(WriteAttrs(ctx, id, fresh));
    if (relist) {
      RETURN_IF_ERROR(ForgetNegativeDentries(ctx, id));
    }
    if (ctime_differs) {
      RETURN_IF_ERROR(MarkXattrsUnknown(ctx, id));
    }
    return absl::OkStatus();
  }));
  // Not a step of the model (it has no out-of-band changes).
  ctx.events->OutOfBandChange(ctx, id);
  return absl::OkStatus();
}

namespace {

// What is below, to AskQuietly, knows no Context: a request may wait for
// AskQuietly while others are served.

// Whether the generation of what a handle reached is to be compared with that
// of the row `attr`. (Another inode number says already that it is another
// object.)
bool ComparesGeneration(const struct statx &stx, const CachedAttr &attr) {
  return stx.stx_ino == attr.backing_ino && attr.backing_gen != 0;
}

// What open_by_handle_at(2) answered.
absl::StatusOr<FileDescriptor> OpenedByHandle(
    absl::StatusOr<FileDescriptor> fd) {
  if (ErrnoOf(fd.status()) != EPERM) return fd;
  // open_by_handle_at needs CAP_DAC_READ_SEARCH; dcfs is required to
  // run as root (see the design doc), so this is a misconfiguration,
  // not a condition to work around.
  return ProducedErrnoToStatus(EPERM,
                               "open_by_handle_at: dcfs must run as root "
                               "(CAP_DAC_READ_SEARCH)");
}

// `fd`, which was opened as the object of `row` and has its handle, with what
// is compared with that.
absl::StatusOr<ReachedObject> AskOpened(const BackingFilesystem &filesystem,
                                        absl::StatusOr<FileDescriptor> fd,
                                        const AttrAndHandle &row)
    ABSL_EXCLUSIVE_LOCKS_REQUIRED(kMayWaitForDisk) {
  ReachedObject reached;
  ASSIGN_OR_RETURN(reached.fd, std::move(fd));
  ASSIGN_OR_RETURN(reached.stx,
                   BackingStatx(reached.fd, "", AT_EMPTY_PATH, kAttrMask));
  if (ComparesGeneration(reached.stx, row.attr)) {
    ASSIGN_OR_RETURN(
        reached.generation,
        GenerationOf(filesystem, row.handle, reached.fd, reached.stx.stx_mode));
  }
  return reached;
}

// How an object is opened: by its handle, by the name that the cache has for it
// if that leads to it (else by the handle), or by its handle on the mount that
// moves no access time, for a descriptor that is only read through
// (FileHandle::OpenQuietly).
enum class OpenBy { kHandle, kName, kHandleQuietly };

// Opens the handle of `row` with open(2) `flags` and reads what it reached.
// Both calls ask the backing whether the handle still stands for an object: an
// NFS client opens one whose inode it has cached without asking the server
// (fs/nfs/export.c:nfs_fh_to_dentry, Linux v6.18), and the statx then says
// what the open would have.
// Read, not pinned: nothing rests on it.
absl::StatusOr<ReachedObject> AskByHandle(Context &ctx,
                                          const AttrAndHandle &row, int flags,
                                          OpenBy by)
    ABSL_EXCLUSIVE_LOCKS_REQUIRED(kMayWaitForDisk) {
  absl::StatusOr<FileDescriptor> fd =
      by == OpenBy::kHandleQuietly
          ? row.handle.OpenQuietly(ctx.mounts, flags)
          : row.handle.Open(ctx.mounts, row.attr.st.st_mode, flags);
  return AskOpened(ctx.filesystem, OpenedByHandle(std::move(fd)), row);
}

// AskByHandle by OpenBy::kHandleQuietly and with kQuietFlags, for a coroutine.
constexpr int kQuietFlags = O_PATH | O_NOFOLLOW;
co::Co<absl::StatusOr<ReachedObject>> AskQuietly(
    const MountFds &mounts, const BackingFilesystem &filesystem,
    const AttrAndHandle &row) ABSL_EXCLUSIVE_LOCKS_REQUIRED(kMayWaitForDisk) {
  ReachedObject reached;
  CO_ASSIGN_OR_RETURN(
      reached.fd,
      OpenedByHandle(co_await row.handle.CoOpenQuietly(mounts, kQuietFlags)));
  CO_ASSIGN_OR_RETURN(
      reached.stx,
      co_await co::syscalls::statx(reached.fd, "", AT_EMPTY_PATH, kAttrMask));
  if (ComparesGeneration(reached.stx, row.attr)) {
    CO_ASSIGN_OR_RETURN(
        reached.generation,
        co_await CoGenerationOf(filesystem, row.handle, reached.fd,
                                reached.stx.stx_mode));
  }
  co_return reached;
}

// Notes the calls of AskOpened for a row of `attr`, before they are made.
void NoteAskOpened(Context &ctx, Request &request, const CachedAttr &attr)
    ABSL_EXCLUSIVE_LOCKS_REQUIRED(kMayWaitForDisk) {
  BackingCall(ctx, request, "statx");
  if (attr.backing_gen != 0 && !ctx.filesystem.handle_format.has_value()) {
    BackingCall(ctx, request, "ReadGeneration");
  }
}

absl::StatusOr<ReachedObject> Reach(Context &ctx, Request &request,
                                    const AttrAndHandle &row, int flags,
                                    OpenBy by)
    ABSL_EXCLUSIVE_LOCKS_REQUIRED(kMayWaitForDisk) {
  BackingCall(ctx, request, "open_by_handle_at");
  NoteAskOpened(ctx, request, row.attr);
  return AskByHandle(ctx, row, flags, by);
}

// An object found by a name of it.
struct FoundByName {
  FileDescriptor fd;  // O_PATH
  NamedIn name;
};

// The object of `handle`, `id`'s, on the dentry of the name that the cache has
// for it. An error if it has none, or the name does not lead there.
absl::StatusOr<FoundByName> FindByName(Context &ctx, Request &request,
                                       InodeId id, const FileHandle &handle)
    ABSL_EXCLUSIVE_LOCKS_REQUIRED(kMayWaitForDisk) {
  ASSIGN_OR_RETURN(std::optional<NamedIn> named, PresentName(ctx, id));
  if (!named.has_value()) {
    return NotFoundErrorBuilder() << "no name in the cache";
  }
  FileDescriptor dir;
  if (named->parent == kRootInode) {
    ASSIGN_OR_RETURN(dir,
                     OpenRoot(ctx, request, O_PATH | O_DIRECTORY | O_CLOEXEC));
  } else {
    ASSIGN_OR_RETURN(AttrAndHandle row, GetAttrAndHandle(ctx, named->parent));
    BackingCall(ctx, request, "open_by_handle_at");
    ASSIGN_OR_RETURN(dir, row.handle.Open(ctx.mounts, S_IFDIR,
                                          O_PATH | O_DIRECTORY | O_CLOEXEC));
  }
  // O_PATH: whatever is there is not opened before it is known.
  BackingCall(ctx, request, "openat");
  ASSIGN_OR_RETURN(
      FileDescriptor found,
      BackingOpenat(dir, named->name, O_PATH | O_NOFOLLOW | O_CLOEXEC));
  BackingCall(ctx, request, "FileHandle::FromFd");
  ASSIGN_OR_RETURN(FileHandle there, FileHandle::FromFd(found));
  if (there != handle) {
    return NotFoundErrorBuilder() << "another object is there";
  }
  return FoundByName{.fd = std::move(found), .name = *std::move(named)};
}

// Notes for the removal of a name by which `id` is opened: what FindByName
// found or, if that is nothing, any.
void NoteOpenedBy(Context &ctx, InodeId id,
                  const absl::StatusOr<FoundByName> &found) {
  if (!ctx.hidden_files.has_value()) return;
  if (found.ok()) {
    ctx.hidden_files->Opened(
        id, {.directory = found->name.parent, .name = found->name.name});
  } else {
    ctx.hidden_files->OpenedByAny(id);
  }
}

// As Reach, by the descriptor `fd` of the object, which stays on its dentry.
absl::StatusOr<ReachedObject> ReachThrough(Context &ctx, Request &request,
                                           const FileDescriptor &fd,
                                           const AttrAndHandle &row, int flags)
    ABSL_EXCLUSIVE_LOCKS_REQUIRED(kMayWaitForDisk) {
  BackingCall(ctx, request, "ReopenFd");
  NoteAskOpened(ctx, request, row.attr);
  return AskOpened(ctx.filesystem, ReopenFd(fd, flags), row);
}

// As Reach, but on the dentry of `id`'s name if it can be found there: why it
// cannot is no matter, as the handle tells what is wrong with the object.
absl::StatusOr<ReachedObject> ReachByName(Context &ctx, Request &request,
                                          InodeId id, const AttrAndHandle &row,
                                          int flags)
    ABSL_EXCLUSIVE_LOCKS_REQUIRED(kMayWaitForDisk) {
  absl::StatusOr<FoundByName> found = FindByName(ctx, request, id, row.handle);
  NoteOpenedBy(ctx, id, found);
  if (found.ok()) {
    return ReachThrough(ctx, request, found->fd, row, flags);
  }
  return Reach(ctx, request, row, flags, OpenBy::kHandle);
}

// Verifies that `reached` (what the handle of `id` reaches, whose cache row is
// `attr`) is still the backing object the row describes, and forgets the row
// (ESTALE) otherwise: the handle can decode to a different object than
// intended if the backing filesystem reused the inode number since the row
// was cached. Its attributes are every one the cache stores (the same single
// syscall either way), so that a still-matching object's are also checked
// against the cache for free (ReconcileAttrs). `reached` has them as SettleStat
// leaves them then.
absl::Status VerifyBackingIdentity(Context &ctx, Request &request,
                                   CacheFill snapshot, InodeId id,
                                   const CachedAttr &attr,
                                   ReachedObject &reached)
    ABSL_EXCLUSIVE_LOCKS_REQUIRED(kMayWaitForDisk) {
  struct statx &stx = reached.stx;
  ASSIGN_OR_RETURN(stx, SettleStat(ctx, request, reached.fd, stx));
  bool same = stx.stx_ino == attr.backing_ino;
  uint64_t gen = reached.generation;
  if (same && attr.backing_gen != 0) {
    // 0 means the generation cannot be read right now, not that it changed.
    same = gen == 0 || gen == attr.backing_gen;
  }
  // The birth time, when both sides know it, tells apart objects that share
  // a handle: btrfs can reissue an identical (ino, generation, handle)
  // after its own power loss (audit F6). Free: the statx above asked for
  // it. BtimesAgree (the model's BtAgree): unknown on either side agrees,
  // and two known ones -- a reported epoch included -- only when equal.
  struct timespec row_btime = BtimeOrZero(attr);
  // The found side's birth time, as ProbeOf's (NameProbe): carried
  // only when the statx reports one, zeroed otherwise, so an unreported
  // one is never read as a value.
  std::optional<absl::Time> found_btime = KnownBtime(stx);
  struct timespec found_btime_ts = BtimeOrZero(found_btime);
  if (same) {
    same = BtimesAgree(attr.btime, found_btime);
  }
  // Model: the identity model's resolution (formal/ident.tla's Resolve),
  // before a mismatched row is forgotten.
  ctx.events->IdentityResolved(
      ctx, id,
      {.outcome = same ? IdentityCheck::Outcome::kServed
                       : IdentityCheck::Outcome::kMismatch,
       .row_ino = attr.backing_ino,
       .row_gen = attr.backing_gen,
       .row_btime_known = attr.btime.has_value(),
       .row_btime_sec = row_btime.tv_sec,
       .row_btime_nsec = row_btime.tv_nsec,
       .found_ino = stx.stx_ino,
       .found_gen = gen,
       .found_btime_known = found_btime.has_value(),
       .found_btime_sec = found_btime_ts.tv_sec,
       .found_btime_nsec = found_btime_ts.tv_nsec});
  if (!same) {
    LOG(WARNING) << "inode " << id
                 << ": out-of-band change on the backing filesystem "
                    "(unsupported): its handle now reaches a different "
                    "object (inode number "
                 << attr.backing_ino << " -> " << stx.stx_ino << ", generation "
                 << attr.backing_gen << " -> " << gen << ", birth time "
                 << FormatTime(row_btime) << " -> "
                 << (found_btime.has_value() ? FormatTime(found_btime_ts)
                                             : std::string("unknown"))
                 << "); forgetting it (ESTALE)";
    RETURN_IF_ERROR(ForgetStale(ctx, id));
    return ErrnoToStatus(
        ESTALE,
        absl::StrCat("Inode ", id, " was replaced on the backing filesystem"));
  }
  return ReconcileAttrs(ctx, snapshot, id, attr, stx);
}

// What opening an object once gave: its descriptor or why not, and the row it
// was opened by (none for the root, or if the row cannot be read).
struct OpenedOnce {
  AttrAndHandle row;
  absl::StatusOr<FileDescriptor> fd;
  // What the open read of the attributes, if anything.
  struct statx stx = {};
};

// The end of an open of `id` by `row`, which was read at `snapshot`: what was
// reached is compared with it.
OpenedOnce Compared(Context &ctx, Request &request, CacheFill snapshot,
                    InodeId id, AttrAndHandle row,
                    absl::StatusOr<ReachedObject> reached)
    ABSL_EXCLUSIVE_LOCKS_REQUIRED(kMayWaitForDisk) {
  absl::Status same = reached.ok()
                          ? VerifyBackingIdentity(ctx, request, snapshot, id,
                                                  row.attr, *reached)
                          : reached.status();
  if (!same.ok()) return {.row = std::move(row), .fd = std::move(same)};
  return {
      .row = std::move(row), .fd = std::move(reached->fd), .stx = reached->stx};
}

// Opens `id` once: by its handle, read and compared with its row, or the root
// through the mount's descriptor. An ESTALE is the backing's bare answer if
// `id`'s row is still there after it (IsBareEstale); if not,
// VerifyBackingIdentity found another object and forgot the row.
OpenedOnce OpenOnce(Context &ctx, Request &request, InodeId id, int flags,
                    OpenBy by = OpenBy::kHandle)
    ABSL_EXCLUSIVE_LOCKS_REQUIRED(kMayWaitForDisk) {
  if (id == kRootInode) {
    return {.row = {},
            .fd = OpenRoot(ctx, request, flags, by == OpenBy::kHandleQuietly)};
  }
  // ReconcileAttrs compares the row with a statx taken after the open's I/O.
  CacheFill snapshot = BeginFill(ctx);
  absl::StatusOr<AttrAndHandle> row = GetAttrAndHandle(ctx, id);
  if (!row.ok()) return {.row = {}, .fd = row.status()};
  absl::StatusOr<ReachedObject> reached =
      by == OpenBy::kName ? ReachByName(ctx, request, id, *row, flags)
                          : Reach(ctx, request, *row, flags, by);
  return Compared(ctx, request, snapshot, id, *std::move(row),
                  std::move(reached));
}

// Whether `status` is a bare ESTALE for `id` (OpenOnce), which says nothing
// yet: xfs and btrfs answer it also for an inode the device cannot read
// (fault_recover_test), an NFS server for an export it has not loaded yet.
bool IsBareEstale(Context &ctx, InodeId id, const absl::Status &status) {
  return ErrnoOf(status) == ESTALE &&
         !absl::IsNotFound(GetAttr(ctx, id).status());
}

// OK if `name` in the open directory `dir` does not hold the object of
// `handle`, a positive absence: the name is gone (ENOENT), or holds another
// handle (not inode number: a number can be reused by a new object at once, the
// handle's generation cannot). Else EIO: the name holds it still, so the
// backing cannot read the object, or the name could not be read.
absl::Status CheckNameHoldsAnother(Context &ctx, Request &request,
                                   const FileDescriptor &dir,
                                   const NamedIn &named,
                                   const FileHandle &handle)
    ABSL_EXCLUSIVE_LOCKS_REQUIRED(kMayWaitForDisk) {
  BackingCall(ctx, request, "FileHandle::FromDirEntry");
  absl::StatusOr<FileHandle> now = FileHandle::FromDirEntry(dir, named.name);
  if (ErrnoOf(now.status()) == ENOENT) return absl::OkStatus();
  if (now.ok() && *now != handle) return absl::OkStatus();
  if (!now.ok()) {
    return absl::StatusBuilder(ProducedErrnoToStatus(
               EIO,
               "the name that would show whether it is gone cannot be "
               "read"))
           << EscapeBytes(named.name) << " in directory " << named.parent
           << ": " << now.status();
  }
  return absl::StatusBuilder(ProducedErrnoToStatus(
             EIO, "its directory still names it (the backing cannot read it)"))
         << EscapeBytes(named.name) << " in directory " << named.parent;
}

// Forgets `id`, whose row holds `attr`: its handle answers ESTALE and its
// object is gone.
absl::Status ForgetGone(Context &ctx, InodeId id, const CachedAttr &attr) {
  // Model: as in VerifyBackingIdentity (nothing was reached).
  ctx.events->IdentityResolved(ctx, id,
                               {.outcome = IdentityCheck::Outcome::kStaleHandle,
                                .row_ino = attr.backing_ino,
                                .row_gen = attr.backing_gen,
                                .row_btime_known = attr.btime.has_value(),
                                .row_btime_sec = BtimeOrZero(attr).tv_sec,
                                .row_btime_nsec = BtimeOrZero(attr).tv_nsec});
  return ForgetStale(ctx, id);
}

// The payload of MayBeGone's statuses.
constexpr std::string_view kMayBeGoneTypeUrl =
    "rus.har.mn/dcfs/backing/may-be-gone";
// The payload of OfAStaleHandle's.
constexpr std::string_view kStaleHandleTypeUrl =
    "rus.har.mn/dcfs/backing/stale-handle";

// An object whose handle answers a bare ESTALE, and its row.
struct StaleRow {
  InodeId id = 0;
  AttrAndHandle row;
};

// The way up from `lowest`: it and the directories above it whose handles
// answer a bare ESTALE too, lowest first, if the highest of them is gone, and
// all below it with it; else EIO, or ESTALE if `lowest` has no name. Each one's
// present name is asked for in the next directory up (docs/design.md, "Matching
// a row to a backing object"). One with no present name in the cache, as the
// root, cannot be asked about. The loop ends whatever the cache holds: it asks
// about each id once. `open` opens a directory for that.
absl::StatusOr<std::vector<StaleRow>> GoneWithItsName(
    Context &ctx, Request &request, StaleRow lowest,
    DiskRef<OpenedOnce(InodeId)> open)
    ABSL_EXCLUSIVE_LOCKS_REQUIRED(kMayWaitForDisk) {
  absl::flat_hash_set<InodeId> asked;
  std::vector<StaleRow> stale;
  stale.push_back(std::move(lowest));
  while (asked.insert(stale.back().id).second) {
    ASSIGN_OR_RETURN(std::optional<NamedIn> named,
                     PresentName(ctx, stale.back().id));
    if (!named.has_value()) {
      if (stale.size() > 1 || stale.back().id == kRootInode) break;
      // No name leads to it, so whoever asks does so by its handle or by a
      // descriptor: the backing says ESTALE of that, whether it is gone or
      // cannot be read.
      absl::Status status =
          ErrnoToStatus(ESTALE, "no cached name can show whether it is gone");
      status.SetPayload(kMayBeGoneTypeUrl, absl::Cord("yes"));
      return status;
    }
    OpenedOnce dir = open(named->parent);
    if (dir.fd.ok()) {
      RETURN_IF_ERROR(CheckNameHoldsAnother(ctx, request, *dir.fd, *named,
                                            stale.back().row.handle));
      return stale;
    }
    // Replaced, or its row went otherwise: gone, and what it held with it.
    if (absl::IsNotFound(GetAttr(ctx, named->parent).status())) return stale;
    if (ErrnoOf(dir.fd.status()) != ESTALE) {
      return absl::StatusBuilder(ProducedErrnoToStatus(
                 EIO,
                 "the directory that would show whether it is gone "
                 "cannot be opened"))
             << EscapeBytes(named->name) << " in directory " << named->parent
             << ": " << dir.fd.status();
    }
    stale.push_back({.id = named->parent, .row = std::move(dir.row)});
  }
  absl::Status undecided =
      ProducedErrnoToStatus(EIO, "no cached name can show whether it is gone");
  undecided.SetPayload(kMayBeGoneTypeUrl, absl::Cord("yes"));
  return absl::StatusBuilder(std::move(undecided))
         << "inode " << stale.back().id;
}

// After a bare ESTALE for `stale`: OK, and its row gone, if its object is;
// else GoneWithItsName's error, the row kept and its attributes unknown.
// Invariant (tri-state): a record goes absent only on evidence of absence.
//
// No interruption point (dcfs/interruption_point.h) before the backing calls:
// OpenNode runs inside some mutations' phase 3 (Setattr's RefreshAttrs), where
// an interruption must not happen, and this is an error path of a few opens.
absl::Status ForgetIfGone(Context &ctx, Request &request, StaleRow stale)
    ABSL_EXCLUSIVE_LOCKS_REQUIRED(kMayWaitForDisk) {
  InodeId id = stale.id;
  absl::StatusOr<std::vector<StaleRow>> gone = GoneWithItsName(
      ctx, request, std::move(stale),
      DiskRef<OpenedOnce(InodeId)>(
          [&ctx, &request](InodeId dir)
              ABSL_EXCLUSIVE_LOCKS_REQUIRED(kMayWaitForDisk) {
                return OpenOnce(ctx, request, dir, O_PATH | O_DIRECTORY);
              }));
  if (!gone.ok()) {
    RETURN_IF_ERROR(MarkAttrsUnknown(ctx, id));
    absl::Status kept = gone.status();
    kept.SetPayload(kStaleHandleTypeUrl, absl::Cord("yes"));
    return absl::StatusBuilder(std::move(kept))
           << "the handle of inode " << id << " answers ESTALE";
  }
  for (const StaleRow &row : std::views::reverse(*gone)) {
    RETURN_IF_ERROR(ForgetGone(ctx, row.id, row.row.attr));
  }
  return absl::OkStatus();
}

}  // namespace

bool MayBeGone(const absl::Status &status) {
  return status.GetPayload(kMayBeGoneTypeUrl).has_value();
}

bool OfAStaleHandle(const absl::Status &status) {
  return status.GetPayload(kStaleHandleTypeUrl).has_value();
}

void NoteIfRootIsRefused(Context &ctx, const absl::Status &status) {
  if (!SaysRootIsRefused(ctx, status) ||
      ctx.said_root_is_refused.exchange(true, std::memory_order_relaxed)) {
    return;
  }
  LOG(ERROR) << "the NFS server refuses root what dcfs has to do as root: "
                "export SOURCE with no_root_squash (exports(5): root_squash is "
                "the default). Said once: "
             << status;
}

namespace {

// What the open of `id` ends in: its row goes if its object is gone, which a
// bare ESTALE alone does not say.
absl::StatusOr<FileDescriptor> EndOpen(Context &ctx, Request &request,
                                       InodeId id, OpenedOnce opened)
    ABSL_EXCLUSIVE_LOCKS_REQUIRED(kMayWaitForDisk) {
  if (IsBareEstale(ctx, id, opened.fd.status())) {
    RETURN_IF_ERROR(
        ForgetIfGone(ctx, request, {.id = id, .row = std::move(opened.row)}));
  }
  NoteIfRootIsRefused(ctx, opened.fd.status());
  return std::move(opened.fd);
}

absl::StatusOr<FileDescriptor> OpenNodeBy(Context &ctx, Request &request,
                                          InodeId id, int flags, OpenBy by)
    ABSL_EXCLUSIVE_LOCKS_REQUIRED(kMayWaitForDisk) {
  return EndOpen(ctx, request, id, OpenOnce(ctx, request, id, flags, by));
}

}  // namespace

absl::StatusOr<FileDescriptor> OpenNode(Context &ctx, Request &request,
                                        InodeId id, int flags) {
  return OpenNodeBy(ctx, request, id, flags, OpenBy::kHandle);
}

absl::StatusOr<FileDescriptor> OpenNodeToServe(Context &ctx, Request &request,
                                               InodeId id, int flags) {
  if (!ctx.filesystem.removal_renames_held_files) {
    return OpenNodeBy(ctx, request, id, flags, OpenBy::kHandle);
  }
  RETURN_IF_ERROR(AskForLostNames(ctx, request, id));
  return OpenNodeBy(ctx, request, id, flags, OpenBy::kName);
}

namespace {

// Whether the cache has a name of `id`. (That it cannot be read is for the open
// that follows to say.)
bool HasName(Context &ctx, InodeId id) {
  absl::StatusOr<std::optional<NamedIn>> named = PresentName(ctx, id);
  return named.ok() && named->has_value();
}

// Looks up the unknown names of `dir` until one leads to `id`. If one fails and
// `dir` itself cannot be opened, none is tried after it: each would fail so,
// and there may be as many as the directory has.
absl::Status AskForUnknownNamesOf(Context &ctx, Request &request, InodeId dir,
                                  InodeId id)
    ABSL_EXCLUSIVE_LOCKS_REQUIRED(kMayWaitForDisk) {
  constexpr int64_t kNamesAtOnce = 64;
  int64_t cursor = 0;
  bool more = true;
  while (more) {
    ASSIGN_OR_RETURN(std::vector<UnknownRow> names,
                     ListUnknownRows(ctx, dir, cursor, kNamesAtOnce));
    more = !names.empty();
    for (const UnknownRow &unknown : names) {
      RETURN_IF_ERROR(CheckInterrupted(
          ctx, request, InterruptionPoint("the next lost name")));
      cursor = unknown.cursor;
      absl::Status asked =
          LookupOrPopulate(ctx, request, dir, unknown.name).status();
      if (HasName(ctx, id)) return absl::OkStatus();
      if (!asked.ok()) {
        LOG_EVERY_N_SEC(WARNING, 60)
            << "could not ask for " << EscapeBytes(unknown.name)
            << " in directory " << dir << ": " << asked;
        if (!OpenNode(ctx, request, dir, O_PATH | O_DIRECTORY).ok()) {
          return absl::OkStatus();
        }
      }
    }
  }
  return absl::OkStatus();
}

// The interrupts of `all` by a signal that ends the program. Once there was
// one, it stays: a listing that ended for it left names out.
class DeadlyInterrupts final : public Interrupts {
 public:
  explicit DeadlyInterrupts(Interrupts &all) : all_(all) {}
  bool Interrupted() override {
    if (all_.Killed()) killed_ = true;
    return killed_;
  }

 private:
  Interrupts &all_;
  bool killed_ = false;
};

}  // namespace

absl::Status AskForLostNames(Context &ctx, Request &request, InodeId id) {
  // A signal that the program outlives does not end a listing here: the name
  // might be missed.
  DeadlyInterrupts deadly(*request.interrupts);
  Interrupts *interrupts = std::exchange(request.interrupts, &deadly);
  absl::Cleanup restore = [&] { request.interrupts = interrupts; };
  InodeId dir = 0;
  while (!HasName(ctx, id)) {
    RETURN_IF_ERROR(CheckInterrupted(ctx, request,
                                     InterruptionPoint("the next lost name")));
    absl::StatusOr<std::optional<InodeId>> next =
        NextWithUnknownNames(ctx, dir);
    absl::Status asked = next.status();
    if (next.ok()) {
      if (!next->has_value()) break;
      dir = **next;
      if (IsNeverRecorded(ctx, dir)) continue;
      asked = AskForUnknownNamesOf(ctx, request, dir, id);
    }
    if (CarriedErrno(asked) == EINTR) return asked;
    if (!asked.ok()) {
      LOG_EVERY_N_SEC(WARNING, 60)
          << "could not read which names are lost: " << asked;
      break;
    }
  }
  return absl::OkStatus();
}

namespace {

absl::StatusOr<DirectoryToList> OpenToList(Context &ctx, Request &request,
                                           InodeId dir)
    ABSL_EXCLUSIVE_LOCKS_REQUIRED(kMayWaitForDisk) {
  RETURN_IF_ERROR(SettleNamesIn(ctx, request, dir));
  ASSIGN_OR_RETURN(FileDescriptor fd,
                   OpenNodeBy(ctx, request, dir, O_RDONLY | O_DIRECTORY,
                              OpenBy::kHandleQuietly));
  return DirectoryToList(std::move(fd));
}

}  // namespace

void LearnAtimeFlag(Context &ctx, Request &request, InodeId id,
                    const FileDescriptor &fd,
                    absl::FunctionRef<bool()> still_so) {
  BackingCall(ctx, request, "ioctl");
  int flags = 0;
  absl::Status asked = BackingIoctl<FS_IOC_GETFLAGS>(fd, &flags).status();
  int err = ErrnoOf(asked);
  ctx.owner_is_mapped.erase(id);
  // (Those of a filesystem without these flags are no failure.)
  if (err != ENOTTY && err != EOPNOTSUPP && err != EINVAL) {
    WarnUncached(ctx, id, asked,
                 "could not read the flags of a directory, whose access time a "
                 "listing moves now even if it is chattr +A");
  }
  if (!still_so()) return;
  if ((flags & FS_NOATIME_FL) != 0) {
    ctx.keeps_atime.insert(id);
  } else {
    ctx.keeps_atime.erase(id);
  }
}

namespace {

absl::Time AtimeOf(const struct statx &stx) {
  return absl::FromUnixSeconds(stx.stx_atime.tv_sec) +
         absl::Nanoseconds(stx.stx_atime.tv_nsec);
}

// StampOnSource, in `mutation`, which names `id`.
absl::Status StampWithin(Context &ctx, Request &request,
                         const Mutation & /*mutation*/, InodeId id)
    ABSL_EXCLUSIVE_LOCKS_REQUIRED(kMayWaitForDisk) {
  ASSIGN_OR_RETURN(CachedAttr attr, GetAttr(ctx, id));
  if (S_ISLNK(attr.st.st_mode)) {
    ASSIGN_OR_RETURN(FileDescriptor fd,
                     OpenNode(ctx, request, id, O_PATH | O_NOFOLLOW));
    InlineIo io;
    co::Request<absl::StatusOr<std::string>> run(
        io, ReadSymlinkFd(ctx, request, fd));
    return AnswerAtOnce(io, run).status();
  }
  ASSIGN_OR_RETURN(FileDescriptor fd,
                   OpenNode(ctx, request, id, O_RDONLY | O_DIRECTORY));
  // Room for one name, and more. What is read is dropped: the names that dcfs
  // records come from ReadNames alone.
  constexpr size_t kRoomForNames = 1024;  // chosen
  std::array<uint64_t, kRoomForNames / sizeof(uint64_t)> names = {};
  BackingCall(ctx, request, "getdents64");
  return BackingGetdents64(fd, names.data(), sizeof(names)).status();
}

// Reads `id` as the program did, so that the source stamps it if it does, takes
// the source's time into the row and learns whether it stamps such a
// read at `now`, the clock's time before it (Context::owner_is_mapped), unless
// anything else changed `id` meanwhile: that may be a chown.
absl::Status LetSourceStamp(Context &ctx, Request &request, InodeId id,
                            absl::Time now)
    ABSL_EXCLUSIVE_LOCKS_REQUIRED(kMayWaitForDisk) {
  InodeId ids[] = {id};
  Mutation mutation = BeginGuardsOnly(ctx, ids);
  ASSIGN_OR_RETURN(struct statx before, StatNode(ctx, request, id));
  // By the source's own times: the row's access time may be another.
  ASSIGN_OR_RETURN(std::optional<struct timespec> due,
                   DueAtime(ctx, RawTimesOf(before), absl::ToTimespec(now)));
  RETURN_IF_ERROR(StampWithin(ctx, request, mutation, id));
  bool same = mutation.Owns(id);
  // (Or the refresh could not record what it reads.)
  mutation.End();
  CacheFill since = BeginFill(ctx);
  struct statx after{};
  RETURN_IF_ERROR(RefreshAttrs(ctx, request, id, &after));
  if (!same || !NoMutationSince(ctx, since, id)) return absl::OkStatus();
  absl::Time had = AtimeOf(before);
  bool moved = AtimeOf(after) != had;
  // One that stayed says something only where a mapped one would have moved:
  // if it was due, and not yet the time of the read.
  if (moved || (due.has_value() && had < now)) ctx.owner_is_mapped[id] = moved;
  return absl::OkStatus();
}

}  // namespace

absl::StatusOr<bool> SourceStamps(Context &ctx, Request &request,
                                  const ProcDir &proc, InodeId id,
                                  absl::Time now) {
  if (ctx.keeps_atime.contains(id)) return false;
  ASSIGN_OR_RETURN(CachedAttr attr, GetAttr(ctx, id));
  if (ctx.source_nodiratime && S_ISDIR(attr.st.st_mode)) return false;
  if (ctx.source_subvolume_read_only) return false;
  // The mount and the filesystem are asked each time: an error, or a remount,
  // makes them read-only. Through the root, for all (IsBoundary). (faccessat
  // would not do: it says of an immutable root EPERM first.)
  ASSIGN_OR_RETURN(const FileDescriptor *mount, ctx.mounts.Get());
  BackingCall(ctx, request, "fstatvfs");
  ASSIGN_OR_RETURN(struct statvfs vfs, BackingFstatvfs(*mount));
  if ((vfs.f_flag & ST_RDONLY) != 0) return false;
  if (!ctx.mounts.source_is_idmapped()) return true;
  ASSIGN_OR_RETURN(OverflowIds shown, proc.ReadOverflowIds());
  if (!shown.MayBeOf(attr.st.st_uid, attr.st.st_gid)) return true;
  // Nothing that dcfs can read without the disk tells such an owner from one
  // that is mapped to the same id, whose access time does move. (statmount(2)
  // shows a mount's maps since Linux 6.15 only: STATMOUNT_MNT_UIDMAP.)
  if (auto known = ctx.owner_is_mapped.find(id);
      known != ctx.owner_is_mapped.end()) {
    return known->second;
  }
  RETURN_IF_ERROR(LetSourceStamp(ctx, request, id, now));
  return false;
}

absl::StatusOr<AttrsQuestion> BeginReadAttrs(
    Context &ctx, Request &request, InodeId id,
    absl::optional_ref<const FileDescriptor> held) {
  // Its snapshot is from before the row, which is compared with what is read.
  AttrsQuestion question = {.id = id,
                            .snapshot = BeginFill(ctx),
                            .held = held.as_pointer(),
                            .row = {}};
  if (held.has_value()) {
    // No disk access, and not noted as a request reaching the backing
    // filesystem.
    ctx.events->BackingCall(ctx, "statx", absl::SourceLocation::current());
    return question;
  }
  if (id == kRootInode) {
    BackingCall(ctx, request, "openat");
    BackingCall(ctx, request, "statx");
    return question;
  }
  ASSIGN_OR_RETURN(question.row, GetAttrAndHandle(ctx, id));
  BackingCall(ctx, request, "open_by_handle_at");
  NoteAskOpened(ctx, request, question.row.attr);
  return question;
}

co::Co<absl::StatusOr<ReachedObject>> AskAttrs(Context &ctx,
                                               const AttrsQuestion &question) {
  if (question.held == nullptr && question.id != kRootInode) {
    co_return co_await AskQuietly(ctx.mounts, ctx.filesystem, question.row);
  }
  ReachedObject reached;
  if (question.held == nullptr) {
    CO_ASSIGN_OR_RETURN(const FileDescriptor *mount, ctx.mounts.GetNoAtime());
    CO_ASSIGN_OR_RETURN(
        reached.fd, co_await co::syscalls::openat(*mount, ".", kQuietFlags));
  }
  CO_ASSIGN_OR_RETURN(
      reached.stx, co_await co::syscalls::statx(
                       question.held == nullptr ? reached.fd : *question.held,
                       "", AT_EMPTY_PATH, kAttrMask));
  co_return reached;
}

absl::StatusOr<struct statx> EndReadAttrs(
    Context &ctx, Request &request, AttrsQuestion question,
    absl::StatusOr<ReachedObject> answer) {
  if (question.held != nullptr) {
    RETURN_IF_ERROR(answer.status());
    return SettleStat(ctx, request, *question.held, answer->stx);
  }
  if (question.id == kRootInode && answer.ok()) {
    return SettleStat(ctx, request, answer->fd, answer->stx);
  }
  OpenedOnce opened = Compared(ctx, request, question.snapshot, question.id,
                               std::move(question.row), std::move(answer));
  struct statx stx = opened.stx;
  RETURN_IF_ERROR(
      EndOpen(ctx, request, question.id, std::move(opened)).status());
  return stx;
}

namespace {

// AskAttrs for a caller that is no coroutine.
absl::StatusOr<ReachedObject> AskAttrsAtOnce(Context &ctx,
                                             const AttrsQuestion &question)
    ABSL_EXCLUSIVE_LOCKS_REQUIRED(kMayWaitForDisk) {
  InlineIo io;
  co::Request<absl::StatusOr<ReachedObject>> run(io, AskAttrs(ctx, question));
  return AnswerAtOnce(io, run);
}

}  // namespace

co::Co<absl::StatusOr<FileDescriptor>> CoOpenNode(Context &ctx,
                                                  Request &request,
                                                  InodeId id) {
  CO_ASSIGN_OR_RETURN(AttrsQuestion question,
                      BeginReadAttrs(ctx, request, id, std::nullopt));
  absl::StatusOr<ReachedObject> answer = co_await AskAttrs(ctx, question);
  if (id == kRootInode && answer.ok()) co_return std::move(answer->fd);
  co_return EndOpen(ctx, request, id,
                    Compared(ctx, request, question.snapshot, id,
                             std::move(question.row), std::move(answer)));
}

absl::StatusOr<struct statx> StatNode(Context &ctx, Request &request,
                                      InodeId id) {
  ASSIGN_OR_RETURN(AttrsQuestion question,
                   BeginReadAttrs(ctx, request, id, std::nullopt));
  absl::StatusOr<ReachedObject> answer = AskAttrsAtOnce(ctx, question);
  return EndReadAttrs(ctx, request, std::move(question), std::move(answer));
}

absl::Status RefreshAttrs(Context &ctx, Request &request, InodeId id,
                          struct statx *fetched) {
  Scope scope(*ctx.events, ctx, &ProtocolEvents::RefreshBegin,
              &ProtocolEvents::RefreshEnd, id);
  // The frame's result is its End's status.
  return scope.Finish(
      [&]() ABSL_EXCLUSIVE_LOCKS_REQUIRED(kMayWaitForDisk) -> absl::Status {
        const CacheFill snapshot = BeginFill(ctx);
        ASSIGN_OR_RETURN(struct statx stx, StatNode(ctx, request, id));
        // Model: the refresh's statx (GA_stat, ..., R_stat).
        ctx.events->AttrsStatted(ctx, id, !StatxTimesAreTimes(stx));
        if (fetched != nullptr) *fetched = stx;
        return FillAttrs(ctx, snapshot, id, stx);
      }());
}

absl::Status RefreshAttrsFromFd(Context &ctx, Request &request, InodeId id,
                                const FileDescriptor &fd,
                                struct statx *fetched) {
  Scope scope(*ctx.events, ctx, &ProtocolEvents::RefreshBegin,
              &ProtocolEvents::RefreshEnd, id);
  // The frame's result is its End's status.
  return scope.Finish(
      [&]() ABSL_EXCLUSIVE_LOCKS_REQUIRED(kMayWaitForDisk) -> absl::Status {
        const CacheFill snapshot = BeginFill(ctx);
        BackingCall(ctx, request, "statx");
        ASSIGN_OR_RETURN(struct statx stx, StatFd(ctx, request, fd));
        // Model: as in RefreshAttrs.
        ctx.events->AttrsStatted(ctx, id, !StatxTimesAreTimes(stx));
        if (fetched != nullptr) *fetched = stx;
        return FillAttrs(ctx, snapshot, id, stx);
      }());
}

absl::Status FillAttrsFromStatx(Context &ctx, InodeId id, CacheFill snapshot,
                                const struct statx &stx) {
  Scope scope(*ctx.events, ctx, &ProtocolEvents::RefreshBegin,
              &ProtocolEvents::RefreshEnd, id);
  // The frame's result is its End's status.
  return scope.Finish([&]() -> absl::Status {
    // Model: as in RefreshAttrs.
    ctx.events->AttrsStatted(ctx, id, !StatxTimesAreTimes(stx));
    return FillAttrs(ctx, snapshot, id, stx);
  }());
}

absl::StatusOr<struct statx> ReadPhase3Attrs(
    Context &ctx, Request &request, InodeId id,
    absl::optional_ref<const FileDescriptor> fd) {
  struct statx stx{};
  if (fd.has_value()) {
    BackingCall(ctx, request, "statx");
    ASSIGN_OR_RETURN(stx, StatFd(ctx, request, *fd));
  } else {
    ASSIGN_OR_RETURN(stx, StatNode(ctx, request, id));
  }
  // Model: the mutation's dstat step (rdBad).
  ctx.events->AttrsStatted(ctx, id, !StatxTimesAreTimes(stx));
  return stx;
}

absl::Status RecordPhase3Attrs(Context &ctx, const Mutation &mutation,
                               InodeId id, const struct statx &stx) {
  if (!mutation.Owns(id)) {
    // A VLOG_IS_ON guard on LOG(INFO), not VLOG(1): the style check counts
    // a VLOG as a const local (tools/style_checks_allow.txt).
    if (VLOG_IS_ON(1)) {
      LOG(INFO) << "inode " << id
                << ": not recording attributes read while another mutation "
                   "of it overlapped this one";
    }
    return absl::OkStatus();
  }
  // What a written file's last FORGET compares with from now on: this read of
  // it, as after a last release (formal/dcfs_atime.tla, NotedAgain; whatever
  // becomes of the record, the mutation's row covers every store before it).
  // Not while it is open for writing: its last release reads it again.
  // (DirCacheFS sets both pointers, or neither is set.)
  if (ctx.written != nullptr && !ctx.open_for_write->contains(id)) {
    ctx.written->NoteReleased(id, WrittenFiles::StoreFields::Of(stx));
  }
  RETURN_IF_ERROR(WriteAttrs(ctx, id, stx));
  // Reported from inside the transaction, as AttrsFilled is on the listing
  // and resolve paths: if a later step rolls the transaction back whole,
  // the identity trace's line is one a later refresh may contradict, which
  // can at worst be falsely rejected (the btime note's section 3.5).
  ctx.events->AttrsWritten(ctx, id);
  return absl::OkStatus();
}

bool IsPhase3Failure(const absl::Status &status) {
  // NotFound: the row is gone (invalidated meanwhile); nothing to record.
  return !status.ok() && !absl::IsNotFound(status);
}

void LogPhase3Failure(std::string_view op, const absl::Status &status) {
  if (!IsPhase3Failure(status)) return;
  LOG(ERROR) << op << ": the backing change happened, but recording it "
             << "in the cache failed; leaving it unknown: " << status;
}

namespace {

// Whether a line about what dcfs could not cache or read may be logged now,
// `last` being the TimeTicks of when the last one was: "at most one
// such line per minute for the whole daemon"
// (docs/rules/design/error-worse-than-miss.md). A clock decides log volume
// here, never what is served (docs/rules/style/no-timers.md).
bool MayWarnAgain(Context &ctx, std::atomic<int64_t> &last) {
  // A minute: docs/rules/design/error-worse-than-miss.md, as above.
  constexpr int64_t kUncachedWarningInterval = 60 * kTicksPerSecond;
  ClockReading now = ctx.now();
  // Without a time, rather one line too many than none.
  if (!now.ok()) return true;
  int64_t at = TimeTicks(*now);
  int64_t before = last.load(std::memory_order_relaxed);
  // A clock that was set back allows one at once.
  if (at >= before && at < before + kUncachedWarningInterval) return false;
  // Of the requests that find the minute over at once, one logs.
  return last.compare_exchange_strong(before, at, std::memory_order_relaxed);
}

}  // namespace

bool MayWarnUncached(Context &ctx) {
  return MayWarnAgain(ctx, ctx.last_uncached_warning);
}

bool MayWarnUnread(Context &ctx) {
  return MayWarnAgain(ctx, ctx.last_unread_warning);
}

void WarnUncached(Context &ctx, InodeId id, const absl::Status &status,
                  std::string_view what) {
  if (status.ok() || !MayWarnUncached(ctx)) return;
  LOG(WARNING) << "inode " << id << ": " << what << ": " << status;
}

void AnswerUnrecorded(Context &ctx, InodeId id, std::string_view what,
                      const absl::Status &recorded) {
  // NotFound: the row went meanwhile (as LogPhase3Failure).
  if (!IsPhase3Failure(recorded)) return;
  ctx.events->AnsweredUnrecorded(ctx, id, recorded);
  if (!MayWarnUncached(ctx)) return;
  LOG(ERROR) << "inode " << id << ": answered with the " << what
             << " the backing gave, but recording it in the cache failed; "
                "leaving it unknown: "
             << recorded;
}

absl::Status Phase3Step(Context &ctx, std::string_view op,
                        absl::FunctionRef<absl::Status()> step) {
  RET_CHECK(ctx.db.InTransaction()) << op << ": a phase-3 step outside "
                                    << "phase 3's transaction";
  // No savepoint of its own: `step` is atomic already (see the header),
  // and its own savepoint or statement undoes it alone, at no added cost.
  absl::Status status = step();
  if (status.ok() || ctx.db.InTransaction()) {
    LogPhase3Failure(op, status);
    status = absl::OkStatus();
  }
  // Else the failure ended the whole transaction: no statement may run after
  // it (one would run on its own, outside any transaction).
  return status;
}

void NoteHeldAttrsRead(Context &ctx, InodeId id, const struct statx &stx) {
  Scope scope(*ctx.events, ctx, &ProtocolEvents::RefreshBegin,
              &ProtocolEvents::RefreshEnd, id);
  // Model: the read's statx (FG_wstat), then WritingFill, which records
  // nothing.
  ctx.events->AttrsStatted(ctx, id, !StatxTimesAreTimes(stx));
  ctx.events->AttrsFilled(ctx, id, false);
}

absl::StatusOr<struct statx> ReadAttrsFromFd(Context &ctx, Request &request,
                                             InodeId id,
                                             const FileDescriptor &fd) {
  ASSIGN_OR_RETURN(AttrsQuestion held_question,
                   BeginReadAttrs(ctx, request, id, fd));
  absl::StatusOr<ReachedObject> answer = AskAttrsAtOnce(ctx, held_question);
  ASSIGN_OR_RETURN(
      struct statx stx,
      EndReadAttrs(ctx, request, std::move(held_question), std::move(answer)));
  NoteHeldAttrsRead(ctx, id, stx);
  return stx;
}

namespace {

// Whether `held` (cache::HeldCopy's answer) is a held_inodes row with a copy
// that `stx` matches (SameAttrs).
bool FindsTheCopy(const std::optional<CachedAttr> &held,
                  const struct statx &stx) {
  if (!held.has_value()) return false;
  return held->valid && SameAttrs(*held, stx);
}

// What the last release's record of `id` does with its statx `stx`
// (FillReleasedAttrs): writes it (`fill`), which records it current
// (`recorded`), and leaves the row clean (`clean`).
struct ReleaseRecord {
  bool fill = false;
  bool recorded = false;
  bool clean = false;
};

// Decided with no syscall before the record's transaction, so as in it.
// `stx` is null if the statx failed (the caller reports it): nothing to
// record.
ReleaseRecord DecideReleaseRecord(Context &ctx, InodeId id, CacheFill snapshot,
                                  const struct statx *stx) {
  if (stx == nullptr) return {};
  ReleaseRecord record;
  // A mutation of `id` began or ended since the snapshot, or is in flight:
  // what was read may predate it, and the attributes stay unknown, as the
  // hold kept them.
  record.fill = CanFill(ctx, snapshot, id);
  if (!record.fill && VLOG_IS_ON(1)) {
    // A VLOG_IS_ON guard on LOG(INFO), not VLOG(1): the style check counts
    // a VLOG as a const local (tools/style_checks_allow.txt).
    LOG(INFO) << "inode " << id
              << ": not caching attributes read at its last release "
                 "concurrently with a mutation of it";
  }
  absl::StatusOr<bool> may_change = MayChangeUnseen(ctx, id, *stx);
  LogIfFailed(may_change.status(),
              "recording a file's attributes at its last release");
  record.recorded = record.fill && StatxTimesAreTimes(*stx) &&
                    !may_change.value_or(true) && stx->stx_nlink > 0;
  if (!record.recorded) return record;
  // Clean if the statx is what the cold open found current (ReleaseClean,
  // CloseClean): nothing changed while the file was held, so the row is
  // what it was, durable or dirty for its own reason. A copy that cannot
  // be read (a corrupt held_inodes row) is no copy.
  absl::StatusOr<std::optional<CachedAttr>> held = HeldCopy(ctx, id);
  if (!held.ok()) {
    LOG(WARNING) << "Release: could not read the copy of inode " << id
                 << "'s attributes its open kept; recording them dirty: "
                 << held.status();
    return record;
  }
  record.clean = FindsTheCopy(*held, *stx);
  return record;
}

}  // namespace

absl::Status FillReleasedAttrs(Context &ctx, Request &request, InodeId id,
                               const FileDescriptor &fd, bool written,
                               bool xattrs, absl::FunctionRef<bool()> end_hold,
                               struct statx *fetched) {
  Scope scope(*ctx.events, ctx, &ProtocolEvents::RefreshBegin,
              &ProtocolEvents::RefreshEnd, id);
  // The frame's result is its End's status.
  return scope.Finish([&]() ABSL_EXCLUSIVE_LOCKS_REQUIRED(
                          kMayWaitForDisk) -> absl::Status {
    CacheFill snapshot = BeginFill(ctx);
    // A statx of a descriptor dcfs holds: the inode is pinned in memory, so
    // the filesystem answers it without a disk access. The checks' hook
    // runs (no transaction may be open across it), but it is not noted as
    // a request reaching the backing filesystem (Context::NoteBackingCall:
    // the --v=1 line, the INFO line about the first access after an idle
    // period, which stand for disk accesses).
    ctx.events->BackingCall(ctx, "statx", absl::SourceLocation::current());
    absl::StatusOr<struct statx> stx = StatFd(ctx, request, fd);
    if (stx.ok()) {
      // Model: the last release's statx (FR_stat).
      ctx.events->AttrsStatted(ctx, id, !StatxTimesAreTimes(*stx));
      if (fetched != nullptr) *fetched = *stx;
    }
    WarnUncached(ctx, id, stx.status(),
                 "could not read the attributes of a released file through its "
                 "held descriptor, leaving them unknown");
    absl::Status row = GetAttr(ctx, id).status();
    if (!absl::IsNotFound(row)) RETURN_IF_ERROR(row);
    // The xattrs' read, after the statx (formal/dcfs_atime.tla, FRStat: the
    // capability read under the statx's snapshot) and before the record is
    // decided, which reads the guards with no syscall before its
    // transaction. (An object with no link left has its row deleted at this
    // release, DirCacheFS::Release's row lifetime: what is recorded here for
    // it goes with the row, and no dcfs unlink leaves one, which makes
    // `xattrs` false.)
    std::optional<std::vector<std::pair<std::string, std::string>>> set;
    if (row.ok() && xattrs && stx.ok()) {
      set = ReadReleasedXattrs(ctx, request, id, fd);
    }
    // No row (invalidated meanwhile): nothing to record, and no dirty row
    // for an inode that has none (the held_inodes row went with it).
    if (!end_hold() || !row.ok()) {
      ctx.events->AttrsFilled(ctx, id, false);
      return absl::OkStatus();
    }
    ReleaseRecord record =
        DecideReleaseRecord(ctx, id, snapshot, stx.ok() ? &*stx : nullptr);
    // Model: HeldFill, the hold's end and its record in one step; not
    // clean, HeldFillMark.
    // Kept for a dead connection (Context::dead_held): the record keeps the
    // attributes unknown (WriteAttrs: MayStoreUnseen) and the row marked,
    // with no guard advance, and keeps the held_inodes row, which the
    // connection's late close needs (formal/dcfs_atime.tla, HeldFillMark's
    // LastHold; known_bugs/stop_clears_writer_row is the shape of losing
    // it). DeadGone advances the guard (DirCacheFS::CheckDeadConnections).
    bool dead_held = ctx.dead_held.contains(id);
    // Written during this run and not yet forgotten by the kernel
    // (`written`): a mapping may store to it unseen, so the record keeps
    // the attributes unknown (MayStoreUnseen) and its row marked, the guard
    // advanced (the reads this hold allowed moved the access time), and the
    // held_inodes row stays, its written hold, which the kernel's last
    // FORGET ends (formal/dcfs_atime.tla, HeldFill's `kh`).
    RETURN_IF_ERROR(ctx.db.Transaction([&]() -> absl::Status {
      // An open that the cache could not record left the row as it was, perhaps
      // known (FileHolds::HoldForReading).
      RETURN_IF_ERROR(record.fill ? WriteAttrs(ctx, id, *stx)
                                  : MarkAttrsUnknown(ctx, id));
      // Guarded by the same snapshot as the attributes (CanFillXattrs).
      if (set.has_value()) {
        RETURN_IF_ERROR(FillXattrs(ctx, snapshot, id, *set).status());
      }
      if (dead_held) return MarkAtimeRow(ctx, id);
      if (written) return MarkAtimeDirty(ctx, id);
      if (!record.clean) RETURN_IF_ERROR(MarkAtimeDirty(ctx, id));
      return EndHold(ctx, id);
    }));
    // Model: the last release's commit (FR_fill).
    ctx.events->AttrsFilled(ctx, id, record.recorded);
    return absl::OkStatus();
  }());
}

namespace {

// chosen: a page, 4 KiB on x86-64 (arch/Kconfig:HAVE_PAGE_SIZE_4KB, which
// x86 selects), the most any block device can ask of a direct I/O buffer's
// address: block/blk-settings.c:blk_validate_limits refuses a dma_alignment
// above PAGE_SIZE (Linux v7.3-rc7).
constexpr size_t kDirectIoAlignment = 4096;

// A buffer of `size` bytes whose address is a multiple of kDirectIoAlignment,
// for one direct transfer. The client's own buffer address never reaches dcfs:
// for a direct request the kernel pins the client's pages into the FUSE request
// (fs/fuse/file.c:fuse_get_user_pages) and copies them to or from dcfs's buffer
// on /dev/fuse only as dcfs reads the request or writes its reply
// (fs/fuse/dev.c:fuse_copy_args, from fuse_dev_do_read and fuse_copy_out_args;
// Linux v7.3-rc7). So the backing judges only the request's offset and length.
// Read, not pinned: nothing rests on it. The destructor is declared because
// clang-tidy's cppcoreguidelines-special-member-functions asks for all five
// special members once one is.
class DirectIoBuffer {
 public:
  explicit DirectIoBuffer(size_t size)
      : storage_(size + kDirectIoAlignment - 1) {
    void *start = storage_.data();
    size_t space = storage_.size();
    // Never null: `storage_` has room for `size` bytes at any alignment.
    bytes_ = SpanOf(
        static_cast<char *>(std::align(kDirectIoAlignment, size, start, space)),
        size);
  }

  DirectIoBuffer(const DirectIoBuffer &) = delete;
  DirectIoBuffer &operator=(const DirectIoBuffer &) = delete;
  DirectIoBuffer(DirectIoBuffer &&) = delete;
  DirectIoBuffer &operator=(DirectIoBuffer &&) = delete;
  ~DirectIoBuffer() = default;

  std::span<char> bytes() const { return bytes_; }

 private:
  absl::FixedArray<char> storage_;
  std::span<char> bytes_;
};

// `bytes_` points into the object's own `storage_`: a copy or a move would
// point into the source's.
static_assert(!std::is_copy_constructible_v<DirectIoBuffer> &&
              !std::is_copy_assignable_v<DirectIoBuffer> &&
              !std::is_move_constructible_v<DirectIoBuffer> &&
              !std::is_move_assignable_v<DirectIoBuffer>);

}  // namespace

absl::StatusOr<std::string> ReadFile(const FileDescriptor &fd, size_t size,
                                     off_t offset, FileIo io) {
  if (io == FileIo::kDirect) {
    DirectIoBuffer buf(size);
    ASSIGN_OR_RETURN(size_t n,
                     BackingPread(fd, buf.bytes().data(), size, offset));
    return std::string(buf.bytes().data(), n);
  }
  absl::FixedArray<char> buf(size);
  std::span<char> rest(buf);
  while (!rest.empty()) {
    ASSIGN_OR_RETURN(size_t n,
                     BackingPread(fd, rest.data(), rest.size(), offset));
    if (n == 0) break;  // EOF short of `size`.
    rest = rest.subspan(n);
    offset += static_cast<off_t>(n);
  }
  return std::string(buf.data(), size - rest.size());
}

absl::Status ReadAhead(const FileDescriptor &fd, size_t size, off_t offset) {
  return BackingPosixFadvise(fd, offset, static_cast<off_t>(size),
                             POSIX_FADV_WILLNEED);
}

namespace {

// Writes `buf` at `at` and not at the end of an O_APPEND `fd`: the offset is
// the kernel's choice, which the request does not say was an append's
// (fs/fuse/file.c:fuse_write_flags, Linux v6.18), so pwrite(2), which an
// O_APPEND descriptor sends to the end, is not what it asks for; pwritev2(2)
// with RWF_NOAPPEND is. Every file system takes the flag (the generic
// kiocb_set_rw_flags's, include/linux/fs.h, since 6.9, and dcfs needs 6.12),
// but an append-only inode answers EPERM to it at any offset: there the write
// is made as an append if `at` is the file's end, elsewhere the EPERM stands,
// as it does natively (F3065).
// Pinned: FuseRequestFactsTest.AnUnappendedWriteOfAnAppendingFileCarriesItsOffset, NoAppendFactsTest.AnAppendOnlyInodeRefusesAnUnappendedWriteAtAnyOffset
absl::StatusOr<size_t> WriteAt(const Mutation &, const FileDescriptor &fd,
                               std::span<const char> buf, off_t at) {
  // iovec::iov_base is a non-const void *, and pwritev2 only reads it.
  struct iovec iov = {.iov_base = const_cast<char *>(buf.data()),
                      .iov_len = buf.size()};
  absl::StatusOr<size_t> written =
      BackingPwritev2(fd, std::span(&iov, 1), at, RWF_NOAPPEND);
  if (written.ok() || ErrnoOf(written.status()) != EPERM) return written;
  // Where the size cannot be read, neither is known, and that failure is the
  // answer.
  ASSIGN_OR_RETURN(struct stat st, BackingFstat(fd));
  if (st.st_size != at) return written;
  return BackingPwrite(fd, buf.data(), buf.size(), at);
}

// All of `buf` at `at`, or the error that kept some of it out (FileIo's
// kWriteback).
absl::StatusOr<size_t> WriteAllAt(const Mutation &mutation,
                                  const FileDescriptor &fd,
                                  std::span<const char> buf, off_t at) {
  std::span<const char> rest = buf;
  while (!rest.empty()) {
    ASSIGN_OR_RETURN(size_t n, WriteAt(mutation, fd, rest, at));
    // No filesystem does; a count short of the rest is no answer here.
    if (n == 0) return ErrnoToStatus(EIO, "a write of no bytes");
    rest = rest.subspan(n);
    at += static_cast<off_t>(n);
  }
  return buf.size();
}

}  // namespace

absl::StatusOr<size_t> WriteFile(const Mutation &mutation,
                                 const Credentials &caller,
                                 const FileDescriptor &fd,
                                 std::span<const char> buf, off_t offset,
                                 FileIo io) {
  if (io == FileIo::kDirect) {
    DirectIoBuffer bounce(buf.size());
    absl::c_copy(buf, bounce.bytes().begin());
    return AsCallerKeepingCapFsetid(
        caller, [&] { return WriteAt(mutation, fd, bounce.bytes(), offset); });
  }
  return AsCallerKeepingCapFsetid(caller, [&] {
    return io == FileIo::kWriteback ? WriteAllAt(mutation, fd, buf, offset)
                                    : WriteAt(mutation, fd, buf, offset);
  });
}

absl::StatusOr<off_t> LseekFd(const FileDescriptor &fd, off_t offset,
                              int whence) {
  return BackingLseek(fd, offset, whence);
}

absl::Status FallocateFd(const Mutation &, const Credentials &caller,
                         const FileDescriptor &fd, int mode, off_t offset,
                         off_t length) {
  return AsCallerKeepingCapFsetid(
      caller, [&] { return BackingFallocate(fd, mode, offset, length); });
}

absl::StatusOr<size_t> CopyFileRangeFd(
    const Mutation &, const Credentials &caller, const FileDescriptor &fd_in,
    off_t off_in, const FileDescriptor &fd_out, off_t off_out, size_t len,
    unsigned int flags) {
  return AsCallerKeepingCapFsetid(caller, [&] {
    return BackingCopyFileRange(fd_in, off_in, fd_out, off_out, len, flags);
  });
}

// The largest argument of a command DirCacheFS::Ioctl forwards: the label's
// char[FSLABEL_MAX] (struct fstrim_range is 24 bytes, struct fsxattr 28, the
// flags and the generation an int).
static_assert(sizeof(struct fstrim_range) <= FSLABEL_MAX);
static_assert(sizeof(struct fsxattr) <= FSLABEL_MAX);

namespace {

// The buffer an ioctl of the allowlist is made on: large enough for every
// forwarded command's argument, so the backing filesystem reads and writes
// within it whatever sizes the request claims; and zeroed, because a
// filesystem may write less than the output the request asked for (or full of
// `fill`, which tells what it wrote: FilesystemIoctlFd). A handler must send
// back only what was written: the caller's buffer may end there, and a zero
// more goes over what the caller has behind it. `in` first.
absl::FixedArray<char> IoctlBuffer(std::string_view in, size_t out_size,
                                   char fill = '\0') {
  absl::FixedArray<char> buf(
      std::max<size_t>({in.size(), out_size, FSLABEL_MAX}), fill);
  absl::c_copy(in, buf.begin());
  return buf;
}

// The ioctl `cmd`, which changes `fd`'s object.
absl::StatusOr<std::string> SetByIoctl(const Mutation &,
                                       const FileDescriptor &fd,
                                       unsigned int cmd, std::string_view in,
                                       size_t out_size) {
  absl::FixedArray<char> buf = IoctlBuffer(in, out_size);
  RETURN_IF_ERROR(BackingIoctl(fd, cmd, buf.data()).status());
  return std::string(buf.data(), out_size);
}

}  // namespace

absl::StatusOr<BackingId> BackingId::Register(const FileDescriptor &device,
                                              const FileDescriptor &backing) {
  ASSIGN_OR_RETURN(int id,
                   BackingIoctl<FUSE_DEV_IOC_BACKING_OPEN>(device, backing));
  return BackingId(device, id);
}

BackingId::BackingId(BackingId &&other) noexcept
    : device_(other.device_),
      value_(other.value_),
      moved_from_(std::exchange(other.moved_from_, true)) {}

BackingId::~BackingId() {
  if (moved_from_) return;
  // The number the kernel gave, as BACKING_CLOSE takes it.
  auto id = static_cast<uint32_t>(value_);
  absl::Status closed =
      BackingIoctl<FUSE_DEV_IOC_BACKING_CLOSE>(device_, &id).status();
  LOG_IF(ERROR, !closed.ok())
      << "closing passthrough backing id " << value_ << ": " << closed;
}

absl::StatusOr<std::string> IoctlFd(const FileDescriptor &fd, unsigned int cmd,
                                    std::string_view in, size_t out_size) {
  absl::FixedArray<char> buf = IoctlBuffer(in, out_size);
  RETURN_IF_ERROR(BackingIoctl(fd, cmd, buf.data()).status());
  return std::string(buf.data(), out_size);
}

absl::StatusOr<std::string> IoctlFd(const Mutation &mutation,
                                    const Credentials &caller,
                                    const FileDescriptor &fd, unsigned int cmd,
                                    std::string_view in, size_t out_size) {
  return AsCaller(caller,
                  [&] { return SetByIoctl(mutation, fd, cmd, in, out_size); });
}

absl::StatusOr<std::string> FlagsSetFd(const Mutation &mutation,
                                       const Credentials &caller,
                                       const FileDescriptor &fd,
                                       std::string_view in, size_t out_size) {
  return AsCallerRaising(
      caller, CapabilitySet(),
      RootCapabilities::kTheDaemonsButItsOwnSysResource,
      [&] { return SetByIoctl(mutation, fd, FS_IOC_SETFLAGS, in, out_size); });
}

// FS_IOC_GETFSLABEL does not say how many bytes it wrote, and each type of
// filesystem writes another number: ext4 17, xfs 13, btrfs and f2fs the text
// alone. So it is asked twice, with the buffer full of one value and then of
// another: a byte that it wrote is the same in both answers, and one that it
// did not write is not. The label may change between the two: then there are no
// more bytes than one of the two wrote.
absl::StatusOr<IoctlAnswer> FilesystemIoctlFd(const Credentials &caller,
                                              const FileDescriptor &fd,
                                              unsigned int cmd,
                                              std::string_view in,
                                              size_t out_size) {
  return AsCallerRaising(
      caller, CapabilitySet(), RootCapabilities::kItsOwn,
      [&]() -> absl::StatusOr<IoctlAnswer> {
        auto ask = [&](char fill) {
          absl::FixedArray<char> buf = IoctlBuffer(in, out_size, fill);
          absl::StatusOr<int> done = BackingIoctl(fd, cmd, buf.data());
          return IoctlAnswer{
              .result = done.ok() ? 0 : -StatusToErrno(done.status()),
              .out = std::string(buf.data(), out_size)};
        };
        IoctlAnswer first = ask('\0');
        if (cmd != FS_IOC_GETFSLABEL || first.result != 0) return first;
        IoctlAnswer second = ask('\1');
        if (second.result != 0) return second;
        size_t written = 0;
        while (written < out_size &&
               first.out[written] == second.out[written]) {
          ++written;
        }
        first.out.resize(written);
        return first;
      });
}

absl::StatusOr<int> StopFilesystemFd(const Credentials &caller,
                                     const FileDescriptor &fd,
                                     std::optional<uint32_t> flag) {
  return AsCallerRaising(caller, CapabilitySet(), RootCapabilities::kItsOwn,
                         [&]() -> absl::StatusOr<int> {
                           absl::StatusOr<int> done =
                               BackingIoctl<kFsIocShutdown>(
                                   fd, flag.has_value() ? &*flag : nullptr);
                           return done.ok() ? 0 : -StatusToErrno(done.status());
                         });
}

absl::Status AccessFdAs(const Credentials &caller, const FileDescriptor &fd,
                        int mode) {
  return AsCaller(caller, [&] {
    return BackingFaccessat(fd, "", mode, AT_EACCESS | AT_EMPTY_PATH);
  });
}

absl::Status FlushFd(const FileDescriptor &fd) {
  ASSIGN_OR_RETURN(FileDescriptor closed, syscalls::dup(fd));
  return closed.Close();
}

absl::Status FsyncFd(const FileDescriptor &fd, bool datasync) {
  return datasync ? BackingFdatasync(fd) : BackingFsync(fd);
}

absl::Status FsyncDir(Context &ctx, Request &request, InodeId id,
                      bool datasync) {
  ASSIGN_OR_RETURN(FileDescriptor fd,
                   OpenNode(ctx, request, id, O_RDONLY | O_DIRECTORY));
  BackingCall(ctx, request, "FsyncFd");
  return FsyncFd(fd, datasync);
}

absl::StatusOr<SymlinkQuestion> BeginReadSymlink(Context &ctx, Request &request,
                                                 InodeId id) {
  // The row is compared with what is read after this.
  SymlinkQuestion question = {.id = id, .snapshot = BeginFill(ctx), .row = {}};
  ASSIGN_OR_RETURN(question.row, GetAttrAndHandle(ctx, id));
  BackingCall(ctx, request, "open_by_handle_at");
  NoteAskOpened(ctx, request, question.row.attr);
  BackingCall(ctx, request, "readlinkat");
  return question;
}

co::Co<SymlinkAnswer> AskSymlink(Context &ctx,
                                 const SymlinkQuestion &question) {
  // Quietly, as ReadTarget: no access time moves.
  SymlinkAnswer answer = {
      .reached = co_await AskQuietly(ctx.mounts, ctx.filesystem, question.row),
      .target = ""};
  if (!answer.reached.ok()) co_return answer;
  answer.target =
      co_await ReadLinkAt(answer.reached->fd, answer.reached->stx.stx_size);
  co_return answer;
}

absl::StatusOr<std::string> EndReadSymlink(Context &ctx, Request &request,
                                           SymlinkQuestion question,
                                           SymlinkAnswer answer) {
  RETURN_IF_ERROR(
      EndOpen(ctx, request, question.id,
              Compared(ctx, request, question.snapshot, question.id,
                       std::move(question.row), std::move(answer.reached)))
          .status());
  return std::move(answer.target);
}

co::Co<absl::StatusOr<std::vector<std::pair<std::string, std::string>>>>
ReadXattrs(Context &ctx, Request &request, InodeId id) {
  CO_ASSIGN_OR_RETURN(FileDescriptor fd, co_await CoOpenNode(ctx, request, id));
  BackingCall(ctx, request, "XattrsOf");
  mode_t mode = 0;
  if (ctx.filesystem.nfs4_acls) {
    CO_ASSIGN_OR_RETURN(
        struct statx stx,
        co_await co::syscalls::statx(fd, "", AT_EMPTY_PATH, STATX_MODE));
    mode = stx.stx_mode;
  }
  absl::StatusOr<std::vector<std::pair<std::string, std::string>>> own =
      co_await CoOwnXattrsOf(ctx.filesystem, fd);
  co_return WithTheMadeAcl(ctx, fd, mode, std::move(own));
}

absl::StatusOr<std::vector<std::pair<std::string, std::string>>> ReadXattrs(
    Context &ctx, Request &request, const FileDescriptor &fd) {
  mode_t mode = 0;
  if (ctx.filesystem.nfs4_acls) {
    ASSIGN_OR_RETURN(struct statx stx,
                     BackingStatx(fd, "", AT_EMPTY_PATH, STATX_MODE));
    mode = stx.stx_mode;
  }
  BackingCall(ctx, request, "XattrsOf");
  return XattrsOf(ctx, fd, mode);
}

std::optional<std::vector<std::pair<std::string, std::string>>>
ReadReleasedXattrs(Context &ctx, Request &request, InodeId id,
                   const FileDescriptor &fd) {
  if (ctx.dead_held.contains(id)) return std::nullopt;
  absl::StatusOr<bool> whole = XattrsRecordedWhole(ctx, id);
  if (!whole.ok()) {
    // What a read would give could not be recorded either.
    WarnUncached(ctx, id, whole.status(),
                 "could not ask the cache whether the xattrs of a released "
                 "file are recorded, leaving them as they are");
    return std::nullopt;
  }
  if (*whole) return std::nullopt;
  absl::StatusOr<std::vector<std::pair<std::string, std::string>>> read =
      ReadXattrs(ctx, request, fd);
  if (!read.ok()) {
    LOG(WARNING) << "Release: could not read the xattrs of written inode " << id
                 << ", leaving them as they are: " << read.status();
    return std::nullopt;
  }
  return *std::move(read);
}

absl::Status RefreshXattrs(Context &ctx, Request &request, InodeId id) {
  const CacheFill snapshot = BeginFill(ctx);
  InlineIo io;
  co::Request<absl::StatusOr<std::vector<std::pair<std::string, std::string>>>>
      run(io, ReadXattrs(ctx, request, id));
  ASSIGN_OR_RETURN((std::vector<std::pair<std::string, std::string>> xattrs),
                   AnswerAtOnce(io, run));
  ASSIGN_OR_RETURN(bool filled, FillXattrs(ctx, snapshot, id, xattrs));
  if (!filled) {
    VLOG(1) << "inode " << id
            << ": not caching xattrs read concurrently with a mutation of it";
  }
  return absl::OkStatus();
}

namespace {

// `open_fd` if given, else an O_PATH fd on `id` kept alive in `opened`.
absl::StatusOr<const FileDescriptor *absl_nonnull> XattrFdOf(
    Context &ctx, Request &request, InodeId id,
    absl::optional_ref<const FileDescriptor> open_fd,
    std::optional<FileDescriptor> &opened)
    ABSL_EXCLUSIVE_LOCKS_REQUIRED(kMayWaitForDisk) {
  if (open_fd.has_value()) return &*open_fd;
  ASSIGN_OR_RETURN(opened, OpenNode(ctx, request, id, O_PATH | O_NOFOLLOW));
  return &*opened;
}

// XattrFdOf for a coroutine. `open_fd` stays open over the wait.
co::Co<absl::StatusOr<const FileDescriptor *absl_nonnull>> CoXattrFdOf(
    Context &ctx, Request &request, InodeId id,
    absl::optional_ref<const FileDescriptor> open_fd,
    std::optional<FileDescriptor> &opened)
    ABSL_EXCLUSIVE_LOCKS_REQUIRED(kMayWaitForDisk) {
  if (open_fd.has_value()) co_return &*open_fd;
  CO_ASSIGN_OR_RETURN(opened, co_await CoOpenNode(ctx, request, id));
  co_return &*opened;
}

// What a read of a whole xattr says of it: nullopt if there is none.
absl::StatusOr<std::optional<std::string>> ValueOrNone(
    absl::StatusOr<std::string> value) {
  if (!value.ok()) {
    if (IsNoSuchXattr(value.status())) return std::nullopt;
    return value.status();
  }
  return *std::move(value);
}

// Xattr `name` of the object `fd` (any fd, including O_PATH) refers to, read
// whole (sized once, read once: GetXattrWhole): its value, or nullopt if it
// does not exist.
absl::StatusOr<std::optional<std::string>> XattrOf(
    const BackingFilesystem &filesystem, const FileDescriptor &fd,
    std::string_view name) ABSL_EXCLUSIVE_LOCKS_REQUIRED(kMayWaitForDisk) {
  if (filesystem.nfs4_acls && name == kAclAccessXattr) {
    // Empty if the server has none: known, where no row is not.
    return ReadAclFd(fd);
  }
  return ValueOrNone(GetXattrWhole(fd, name));
}

// The same for a coroutine. (An ACL that dcfs makes, which is on NFS alone, is
// still read with blocking calls: F4157.)
co::Co<absl::StatusOr<std::optional<std::string>>> CoXattrOf(
    Context &ctx, const FileDescriptor &fd, std::string_view name)
    ABSL_EXCLUSIVE_LOCKS_REQUIRED(kMayWaitForDisk) {
  if (ctx.filesystem.nfs4_acls && name == kAclAccessXattr) {
    co_return XattrOf(ctx.filesystem, fd, name);
  }
  co_return ValueOrNone(co_await CoGetXattrWhole(fd, name));
}

}  // namespace

absl::StatusOr<std::vector<std::string>> UnsupportedXattrs(
    const BackingFilesystem &filesystem, const FileDescriptor &fd) {
  std::vector<std::string> unsupported;
  bool asks_a_server = !filesystem.derived_xattrs.empty();
  for (std::string_view kind :
       {std::string_view("user."), std::string_view("trusted."),
        asks_a_server ? kCapabilityXattr : std::string_view("security.")}) {
    // No object has one of this name, dcfs's own.
    std::string name =
        absl::StrCat(kind, asks_a_server && kind.ends_with('.') ? "dcfs" : "");
    absl::Status asked = GetXattrOPath(fd, name, 0).status();
    if (IsXattrUnsupported(asked)) {
      unsupported.emplace_back(kind);
    } else if (!asked.ok() && ErrnoOf(asked) != ENODATA &&
               ErrnoOf(asked) != EINVAL) {
      return asked;
    }
  }
  // Where dcfs makes the ACLs they are not the mount's to lack. Any other error
  // is of an ACL that there is.
  if (!filesystem.nfs4_acls &&
      IsXattrUnsupported(GetXattrOPath(fd, kAclAccessXattr, 0).status())) {
    unsupported.emplace_back(kAclAccessXattr);
    unsupported.emplace_back(kAclDefaultXattr);
  }
  return unsupported;
}

bool HasPosixAcls(const Context &ctx) {
  return !absl::c_linear_search(ctx.unsupported_xattrs, kAclAccessXattr);
}

namespace {

// Whether `name` is of a kind of which the start has asked (UnsupportedXattrs).
bool IsOfAKindAskedAtTheStart(std::string_view name) {
  if (name == kAclAccessXattr || name == kAclDefaultXattr) return true;
  return absl::c_any_of(
      std::to_array<std::string_view>({"user.", "trusted.", "security."}),
      [name](std::string_view kind) {
        return name.starts_with(kind) && name != kind;
      });
}

// Whether `name` is of `kind`, one of Context::unsupported_xattrs.
bool IsOfKind(std::string_view name, std::string_view kind) {
  if (!kind.ends_with('.')) return name == kind;
  return name.starts_with(kind) && name != kind;
}

}  // namespace

std::optional<int> KnownErrnoWithoutXattrHandler(const Context &ctx,
                                                 std::string_view name) {
  for (std::string_view kind : ctx.unsupported_xattrs) {
    if (IsOfKind(name, kind)) return EOPNOTSUPP;
  }
  if (IsOfAKindAskedAtTheStart(name)) return 0;
  return std::nullopt;
}

co::Co<absl::StatusOr<int>> ErrnoWithoutXattrHandler(Context &ctx,
                                                     std::string_view name) {
  CO_ASSIGN_OR_RETURN(const FileDescriptor *absl_nonnull root,
                      ctx.mounts.Get());
  // The prefix alone first, which no handler reads the disk for.
  if (size_t dot = name.find('.'); dot != std::string_view::npos) {
    std::string_view prefix = name.substr(0, dot + 1);
    int error = StatusToErrno((co_await CoGetXattr(*root, prefix, 0)).status());
    if (error != EOPNOTSUPP) {
      if (name == prefix && error == EINVAL) co_return EINVAL;
      co_return 0;
    }
  }
  // A handler may be for one name alone, as those of system.* are.
  absl::Status asked = (co_await CoGetXattr(*root, name, 0)).status();
  co_return IsXattrUnsupported(asked) ? EOPNOTSUPP : 0;
}

absl::StatusOr<std::vector<std::string>> DerivedXattrNames(
    const BackingFilesystem &filesystem, const FileDescriptor &fd) {
  absl::StatusOr<std::vector<std::string>> names = ListXattrNamesWhole(fd);
  if (!names.ok()) {
    if (IsXattrUnsupported(names.status())) return std::vector<std::string>{};
    return names.status();
  }
  std::erase_if(*names, [&](std::string_view name) {
    return !IsDerivedXattr(filesystem, name);
  });
  return names;
}

namespace {

// Not in RefreshXattr: the style check can't name the coroutine that a
// VLOG_IS_ON is in.
void LogXattrNotCached(InodeId id, std::string_view name) {
  if (VLOG_IS_ON(1)) {  // As in RecordPhase3Attrs.
    LOG(INFO) << "inode " << id << ": not caching xattr " << EscapeBytes(name)
              << " read concurrently with a mutation of it";
  }
}

}  // namespace

co::Co<absl::StatusOr<std::optional<std::string>>> RefreshXattr(
    Context &ctx, Request &request, InodeId id, std::string_view name,
    absl::optional_ref<const FileDescriptor> open_fd) {
  CacheFill snapshot = BeginFill(ctx);
  std::optional<FileDescriptor> opened;
  CO_ASSIGN_OR_RETURN(const FileDescriptor *absl_nonnull fd,
                      co_await CoXattrFdOf(ctx, request, id, open_fd, opened));
  BackingCall(ctx, request, "XattrOf");
  CO_ASSIGN_OR_RETURN(std::optional<std::string> value,
                      co_await CoXattrOf(ctx, *fd, name));
  absl::StatusOr<bool> filled =
      FillXattr(ctx, snapshot, id, name,
                value.has_value() ? std::optional<std::string_view>(*value)
                                  : std::nullopt);
  AnswerUnrecorded(ctx, id, "xattr", filled.status());
  if (filled.ok() && !*filled) {
    LogXattrNotCached(id, name);
  }
  co_return value;
}

absl::Status AccessAs(Context &ctx, Request &request, const Credentials &caller,
                      InodeId id, int mode,
                      absl::optional_ref<const FileDescriptor> open_fd) {
  std::optional<FileDescriptor> opened;
  ASSIGN_OR_RETURN(const FileDescriptor *absl_nonnull fd,
                   XattrFdOf(ctx, request, id, open_fd, opened));
  BackingCall(ctx, request, "AccessFdAs");
  return AccessFdAs(caller, *fd, mode);
}

absl::StatusOr<std::optional<std::string>> ReadPhase3Xattr(
    Context &ctx, Request &request, InodeId id, std::string_view name,
    absl::optional_ref<const FileDescriptor> open_fd) {
  std::optional<FileDescriptor> opened;
  ASSIGN_OR_RETURN(const FileDescriptor *absl_nonnull fd,
                   XattrFdOf(ctx, request, id, open_fd, opened));
  BackingCall(ctx, request, "XattrOf");
  return XattrOf(ctx.filesystem, *fd, name);
}

absl::Status RecordPhase3Xattr(Context &ctx, const Mutation &mutation,
                               InodeId id, std::string_view name,
                               const std::optional<std::string> &value) {
  if (IsDerivedXattr(ctx.filesystem, name)) return absl::OkStatus();
  if (!mutation.Owns(id)) {
    if (VLOG_IS_ON(1)) {  // As in RecordPhase3Attrs.
      LOG(INFO) << "inode " << id << ": not recording xattr "
                << EscapeBytes(name)
                << " read while another mutation of it overlapped this one";
    }
    return absl::OkStatus();
  }
  // A dead mount's write may remove it again on the backing alone
  // (DeadMountMayWrite; formal/dcfs_atime.tla, Phase3Cap): phase 1 forgot
  // the name, and it stays forgotten.
  if (DeadMountMayWrite(ctx, id)) return absl::OkStatus();
  // Likewise a present capability while a mapping may punch a hole.
  if (name == kCapabilityXattr &&
      !MayRecordCapability(ctx, id, value.has_value(),
                           CapabilityRecord::kPhase3)) {
    return absl::OkStatus();
  }
  if (value.has_value()) return CachedSetXattr(ctx, id, name, *value);
  return CachedRemoveXattr(ctx, id, name);
}

namespace {

// GetXattrOPath as `caller`, for co::Blocking: its answer is in `read`.
int GetXattrAs(const Credentials &caller, const FileDescriptor &fd,
               std::string_view name, size_t size,
               absl::StatusOr<XattrBytes> &read)
    ABSL_EXCLUSIVE_LOCKS_REQUIRED(kMayWaitForDisk) {
  read = AsCaller(caller, [&] { return GetXattrOPath(fd, name, size); });
  return 0;
}

}  // namespace

co::Co<absl::StatusOr<XattrBytes>> ReadDerivedXattr(
    Context &ctx, Request &request, const Credentials &caller, InodeId id,
    std::string_view name, size_t size,
    absl::optional_ref<const FileDescriptor> open_fd) {
  std::optional<FileDescriptor> opened;
  CO_ASSIGN_OR_RETURN(const FileDescriptor *absl_nonnull fd,
                      co_await CoXattrFdOf(ctx, request, id, open_fd, opened));
  BackingCall(ctx, request, "ReadXattrFdSized");
  absl::StatusOr<XattrBytes> read = XattrBytes();
  // No call of co::syscalls: credentials belong to a thread, so the switch to
  // the caller, the call and the switch back are one step on one thread.
  absl::StatusOr<int> made = co_await co::Blocking(
      // NOLINTNEXTLINE(bedrock-unseen-lock-call): awaited by a marked coroutine
      [&]() ABSL_EXCLUSIVE_LOCKS_REQUIRED(kMayWaitForDisk) {
        return GetXattrAs(caller, *fd, name, size, read);
      });
  CO_RETURN_IF_ERROR(made.status());
  co_return read;
}

co::Co<absl::StatusOr<std::optional<XattrBytes>>> ReadXattrSized(
    Context &ctx, Request &request, InodeId id, std::string_view name,
    size_t size, absl::optional_ref<const FileDescriptor> open_fd) {
  std::optional<FileDescriptor> opened;
  CO_ASSIGN_OR_RETURN(const FileDescriptor *absl_nonnull fd,
                      co_await CoXattrFdOf(ctx, request, id, open_fd, opened));
  co_return co_await ReadXattrFdSized(ctx, request, *fd, name, size);
}

co::Co<absl::StatusOr<std::optional<XattrBytes>>> ResolveXattrForClient(
    Context &ctx, Request &request, InodeId id, std::string_view name,
    size_t size, absl::optional_ref<const FileDescriptor> open_fd) {
  absl::StatusOr<std::optional<std::string>> value =
      co_await RefreshXattr(ctx, request, id, name, open_fd);
  if (value.ok()) {
    if (!value->has_value()) co_return std::nullopt;
    co_return XattrBytes{.length = (*value)->size(),
                         .bytes = **std::move(value)};
  }
  if (ErrnoOf(value.status()) != ERANGE) co_return value.status();
  co_return co_await ReadXattrSized(ctx, request, id, name, size, open_fd);
}

std::string XattrListBytes(std::vector<std::string> names) {
  absl::c_sort(names);
  std::string bytes;
  for (const std::string &name : names) {
    bytes.append(name);
    bytes.push_back('\0');
  }
  return bytes;
}

co::Co<absl::StatusOr<XattrBytes>> ListXattrsSized(Context &ctx,
                                                   Request &request,
                                                   const Credentials &caller,
                                                   InodeId id, size_t size) {
  CO_ASSIGN_OR_RETURN(FileDescriptor fd, co_await CoOpenNode(ctx, request, id));
  co_return co_await ListXattrsFdSized(ctx, request, caller, fd, size);
}

namespace {

// Shared by SetXattr/RemoveXattr: an O_PATH fd on `id`, its type, and
// whichever real fd `call.OnFile` should use -- `open_fd` if given, else a
// fresh /proc reopen for a regular file/directory (freed automatically at the
// end of the calling statement). Special files use `opath_fd` itself via the
// *OPath helpers (`call.OnPath`) instead.
//
// If `read_back` is given, it is set, once the op has succeeded, to what
// the object now stores under `name` (XattrOf, through `opath_fd`, the fd
// the op itself used or one on the same object).
//
// ApplyXattrOpOn is the same on an object already reached: `opath_fd` is
// any descriptor on it (O_PATH or not; a removed object's held one).
template <typename Call>
absl::Status ApplyXattrOpOn(const Mutation &mutation,
                            const FileDescriptor &opath_fd,
                            absl::optional_ref<const FileDescriptor> open_fd,
                            std::string_view name, const Call &call,
                            XattrReadBack *read_back = nullptr)
    ABSL_EXCLUSIVE_LOCKS_REQUIRED(kMayWaitForDisk) {
  ASSIGN_OR_RETURN(struct statx stx,
                   BackingStatx(opath_fd, "", AT_EMPTY_PATH, STATX_MODE));
  mode_t type = stx.stx_mode & S_IFMT;
  if (S_ISREG(type) || S_ISDIR(type)) {
    if (open_fd.has_value()) {
      RETURN_IF_ERROR(call.OnFile(mutation, *open_fd));
    } else {
      ASSIGN_OR_RETURN(FileDescriptor fd,
                       ReopenFd(opath_fd, O_RDONLY | O_CLOEXEC));
      RETURN_IF_ERROR(call.OnFile(mutation, fd));
    }
  } else {
    RETURN_IF_ERROR(call.OnPath(mutation, opath_fd));
  }
  // A backing's own, never the ACL that dcfs makes on NFS, which no
  // set there can name.
  if (read_back != nullptr) *read_back = XattrOf({}, opath_fd, name);
  return absl::OkStatus();
}

template <typename Call>
absl::Status ApplyXattrOp(Context &ctx, Request &request,
                          const Mutation &mutation, InodeId id,
                          absl::optional_ref<const FileDescriptor> open_fd,
                          std::string_view name, const Call &call,
                          XattrReadBack *read_back = nullptr)
    ABSL_EXCLUSIVE_LOCKS_REQUIRED(kMayWaitForDisk) {
  ASSIGN_OR_RETURN(FileDescriptor opath_fd,
                   OpenNode(ctx, request, id, O_PATH | O_NOFOLLOW));
  BackingCall(ctx, request, "ApplyXattrOpOn");
  return ApplyXattrOpOn(mutation, opath_fd, open_fd, name, call, read_back);
}

// `op` as `caller`: for the access ACL with CAP_FSETID exactly where the
// caller holds it over the inode (AsCallerWithCapFsetidOf), so that the
// backing filesystem keeps or clears setgid as natively; for any other name
// AsCaller, which keeps the daemon's for root as every uid-0 call does.
template <typename Op>
absl::Status SetXattrAsCaller(const Credentials &caller, std::string_view name,
                              Op &&op)
    ABSL_EXCLUSIVE_LOCKS_REQUIRED(kMayWaitForDisk) {
  if (name == kAclAccessXattr) {
    return AsCallerWithCapFsetidOf(caller, std::forward<Op>(op));
  }
  return AsCaller(caller, std::forward<Op>(op));
}

// The setxattr call itself, as the caller.
struct SetXattrCall {
  const Credentials &caller;
  std::string_view name;
  std::span<const uint8_t> value;
  int flags;

  absl::Status OnFile(const Mutation &, const FileDescriptor &fd) const
      ABSL_EXCLUSIVE_LOCKS_REQUIRED(kMayWaitForDisk) {
    return SetXattrAsCaller(
        caller, name, [&] { return BackingFsetxattr(fd, name, value, flags); });
  }
  absl::Status OnPath(const Mutation &mutation, const FileDescriptor &fd) const
      ABSL_EXCLUSIVE_LOCKS_REQUIRED(kMayWaitForDisk) {
    return SetXattrAsCaller(caller, name, [&] {
      return SetXattrOPath(mutation, fd, name, value, flags);
    });
  }
};

// The removexattr call itself, as the caller.
struct RemoveXattrCall {
  const Credentials &caller;
  std::string_view name;

  absl::Status OnFile(const Mutation &, const FileDescriptor &fd) const
      ABSL_EXCLUSIVE_LOCKS_REQUIRED(kMayWaitForDisk) {
    return AsCaller(caller, [&] { return BackingFremovexattr(fd, name); });
  }
  absl::Status OnPath(const Mutation &mutation, const FileDescriptor &fd) const
      ABSL_EXCLUSIVE_LOCKS_REQUIRED(kMayWaitForDisk) {
    return AsCaller(caller,
                    [&] { return RemoveXattrOPath(mutation, fd, name); });
  }
};

}  // namespace

namespace {

// After a set of a file's NFSv4 ACL, which may change its mode: has the NFS
// client ask for that. With a delegation it does so for a chown alone
// (fs/nfs/nfs4proc.c:nfs4_bitmap_copy_adjust, nfs4_do_setattr, Linux v6.18),
// which takes setuid, setgid and a capability of the server's own, and would
// undo another client's chown. So none is made on a file with one of the two
// bits, nor where the mode shown is the ACL's, as it is on a Linux server
// without a delegation. With one, nobody else changes the file meanwhile.
// Pinned: NfsDelegationFactsTest.AChownHasTheClientAskForTheModeOfANewAcl
absl::Status AskForModeAfterAcl(Context &ctx, Request &request,
                                const Mutation &, InodeId id)
    ABSL_EXCLUSIVE_LOCKS_REQUIRED(kMayWaitForDisk) {
  ASSIGN_OR_RETURN(FileDescriptor fd,
                   OpenNode(ctx, request, id, O_PATH | O_NOFOLLOW));
  BackingCall(ctx, request, "statx, getxattr, fchownat");
  ASSIGN_OR_RETURN(
      struct statx stx,
      BackingStatx(fd, "", AT_EMPTY_PATH, STATX_TYPE | STATX_MODE | STATX_UID));
  if (!S_ISREG(stx.stx_mode) || (stx.stx_mode & (S_ISUID | S_ISGID)) != 0 ||
      IsUnmappedId(stx.stx_uid)) {
    return absl::OkStatus();
  }
  ASSIGN_OR_RETURN(std::string acl, AclOf(fd, stx.stx_mode));
  if (ModeSaysAll(acl, stx.stx_mode) || ModeIsOfAcl(acl, stx.stx_mode)) {
    return absl::OkStatus();
  }
  return BackingFchownat(fd, "", stx.stx_uid, static_cast<gid_t>(-1),
                         AT_EMPTY_PATH);
}

}  // namespace

absl::StatusOr<XattrReadBack> SetXattr(
    Context &ctx, Request &request, const Mutation &mutation,
    const Credentials &caller, InodeId id, std::string_view name,
    std::string_view value, int flags,
    absl::optional_ref<const FileDescriptor> open_fd) {
  XattrReadBack read_back = std::nullopt;
  SetXattrCall call = {
      .caller = caller, .name = name, .value = BlobOf(value), .flags = flags};
  RETURN_IF_ERROR(ApplyXattrOp(ctx, request, mutation, id, open_fd, name, call,
                               &read_back));
  if (ctx.filesystem.nfs4_acls && name == kNfs4Acl) {
    LogIfFailed(AskForModeAfterAcl(ctx, request, mutation, id),
                "the mode that a new ACL gave a file may be shown later");
  }
  return read_back;
}

absl::Status SetXattrFd(const Mutation &mutation, const Credentials &caller,
                        const FileDescriptor &fd, std::string_view name,
                        std::string_view value, int flags) {
  SetXattrCall call = {
      .caller = caller, .name = name, .value = BlobOf(value), .flags = flags};
  return ApplyXattrOpOn(mutation, fd, std::nullopt, name, call);
}

absl::Status RemoveXattr(Context &ctx, Request &request,
                         const Mutation &mutation, const Credentials &caller,
                         InodeId id, std::string_view name,
                         absl::optional_ref<const FileDescriptor> open_fd) {
  RemoveXattrCall call = {.caller = caller, .name = name};
  return ApplyXattrOp(ctx, request, mutation, id, open_fd, name, call);
}

absl::Status RemoveXattrFd(const Mutation &mutation, const Credentials &caller,
                           const FileDescriptor &fd, std::string_view name) {
  RemoveXattrCall call = {.caller = caller, .name = name};
  return ApplyXattrOpOn(mutation, fd, std::nullopt, name, call);
}

co::Co<absl::StatusOr<struct statvfs>> StatFilesystem(Context &ctx,
                                                      Request &request) {
  CO_ASSIGN_OR_RETURN(const FileDescriptor *mount_fd, ctx.mounts.Get());
  BackingCall(ctx, request, "fstatvfs");
  co_return co_await co::syscalls::fstatvfs(*mount_fd);
}

namespace {

// Whether `name` in `dir` may be of a new object that no sync point has
// covered, though one has covered `dir`: where a directory's fsync brings its
// names alone, and a create that failed half-way left the name without a row of
// its object (formal/writeback.tla, MarksUnmade).
absl::StatusOr<bool> MayBeUnsynced(Context &ctx, InodeId dir,
                                   std::string_view name) {
  if (ctx.filesystem.sync_scheme != SyncScheme::kEachObject ||
      ctx.filesystem.name_brings_object) {
    return false;
  }
  return IsNameLeftUnknown(ctx, dir, name);
}

// Born dirty (step 23.11, the fill rule; docs/design.md, "Born-dirty
// create"): a row a fill inserts while `dir` has a mutation's mark gets its
// own mark, in the same transaction. The object may be a create's whose
// phase 3 never recorded it (a daemon crash, or CreatedButNotCompleted),
// not durable until a sync point covers it, which is also what clears
// `dir`'s mark; clean, its row would serve a lost object by nodeid after a
// power loss. `dir_marked` caches `dir`'s mark for the transaction (read at
// the first insert; it cannot change inside it). A row already there keeps
// whatever mark it has.
absl::Status MarkBorn(Context &ctx, InodeId dir, std::string_view name,
                      InodeId id, std::optional<bool> &dir_marked) {
  if (!dir_marked.has_value()) {
    ASSIGN_OR_RETURN(dir_marked, HasMutationMark(ctx, dir));
  }
  if (!*dir_marked) {
    ASSIGN_OR_RETURN(bool unsynced, MayBeUnsynced(ctx, dir, name));
    if (!unsynced) return absl::OkStatus();
  }
  // Model: FillMarks (the fill's commit, FLCommit).
  return MarkDirty(ctx, {{id}});
}

// Marks the row `row` of `name` in `dir` dirty if it may be of an object that a
// power loss takes (MarkBorn), or one by a name of the NFS client's, which the
// client removes when it will. Called before `name` is put: what its row says
// until then tells the first (MayBeUnsynced).
absl::Status MarkFoundChild(Context &ctx, InodeId dir, std::string_view name,
                            const UpsertResult &row,
                            std::optional<bool> &dir_marked) {
  if (row.created) {
    RETURN_IF_ERROR(MarkBorn(ctx, dir, name, row.id, dir_marked));
  }
  if (!ctx.hidden_files.has_value() || !MayHaveNameOfClient(ctx, name)) {
    return absl::OkStatus();
  }
  HiddenFiles &hidden_files = *ctx.hidden_files;
  ASSIGN_OR_RETURN(bool missed_removals, MissedRemovalsIn(ctx, dir));
  if (missed_removals) {
    // A later start finds it by the mark (FindNamesOfEarlierRuns).
    RETURN_IF_ERROR(MarkDirty(ctx, {{dir}}));
  } else if (!hidden_files.MayHaveClientsName(dir)) {
    return absl::OkStatus();
  }
  InodeId child[] = {row.id};
  {
    // It need not outlast the caller's commit: see AnswerMark.
    AnswerMark mark(ctx.answers, std::to_array({dir, row.id}));
    hidden_files.Suspect(mark, dir, child);
    hidden_files.FoundClientsName(mark, dir, name);
  }
  return MarkDirty(ctx, child);
}

// The marks of the root names that a transaction records, which last until it
// ends. `before` was made before it, of the ids that were known then.
struct RootNameMarks {
  const AnswerMark &before;
  std::vector<AnswerMark> discovered;

  // One that names `id`. Without a handle format (HandleFormat) SQLite gives
  // the id as the transaction records the name.
  const AnswerMark &For(Context &ctx, InodeId id) {
    if (before.Names(id)) return before;
    return discovered.emplace_back(ctx.answers, id);
  }
};

// Phase B of PopulateDirectory (and ResolveName) for one probed child of
// `dir`, inside the caller's transaction: upserts its row, recording its
// attributes, symlink target and xattrs only if it may be filled (see
// CanFill; otherwise its attributes are left unknown), and links it
// into `dir` if `dir_ok`. Returns the child's row.
absl::StatusOr<InodeId> RecordChild(Context &ctx, CacheFill snapshot,
                                    InodeId dir, const ChildRecord &child,
                                    bool dir_ok,
                                    std::optional<bool> &dir_marked,
                                    RootNameMarks &marks) {
  // The probe's statx is free out-of-band detection for a child that has a row
  // already, though its name may be unknown: see ReconcileAttrs. A row adopted
  // fresh by OpenNode just before (e.g. `dir` itself) already matches, so
  // nothing is logged twice. An unknown birth time agrees with any (the
  // model's BtAgree, C1c), so a row without a reported one still gets its
  // out-of-band changes reconciled. A recovering start forgot the name itself,
  // perhaps of a directory below a bind mount, which changes with no fault of
  // anybody's: it takes what is there.
  ASSIGN_OR_RETURN(
      std::optional<InodeId> known,
      RowOfBackingObject(ctx, child.handle, child.backing_gen, child.stx));
  if (known.has_value() && !ctx.rereading) {
    ASSIGN_OR_RETURN(CachedAttr cached, GetAttr(ctx, *known));
    RETURN_IF_ERROR(ReconcileAttrs(ctx, snapshot, *known, cached, child.stx));
  }
  ASSIGN_OR_RETURN(UpsertResult row,
                   UpsertInode(ctx, snapshot, child.handle, child.stx,
                               child.backing_gen, child.on_disk));
  if (row.created) {
    // A killed create may have made it, whose client sets its attributes with a
    // request of its own (fs/nfs/nfs4proc.c:_nfs4_do_open, Linux v6.18).
    // Read, not pinned: if it is one request, this notes the file for nothing.
    RETURN_IF_ERROR(NoteNamedInLateDirectory(ctx, dir, row.id));
  }
  const bool child_ok = CanFill(ctx, snapshot, row.id);
  RETURN_IF_ERROR(MarkFoundChild(ctx, dir, child.name, row, dir_marked));
  // UpsertInode marks the attributes current; a child the kernel may store
  // to unseen keeps them unknown (see WriteAttrs), as does one a mutation
  // may have changed since the probe and one whose statx times are not
  // times (UpsertInode updates no attribute of a matching row from it, and
  // gives a row it inserts the statx's other attributes and no times, its
  // time columns NULL, which it marks unknown).
  ASSIGN_OR_RETURN(bool may_change, MayChangeUnseen(ctx, row.id, child.stx));
  // The listing found a hidden name of it after it read its link count.
  bool miscounted = HiddenLinksOf(ctx, child.stx.stx_ino) != child.hidden_links;
  const bool filled =
      child_ok && !may_change && !miscounted && StatxTimesAreTimes(child.stx);
  if (!filled) {
    RETURN_IF_ERROR(MarkAttrsUnknown(ctx, row.id));
  }
  // Model: a whole getattr fill of the child (its line once the caller's
  // transaction committed).
  ctx.events->ChildRowRecorded(ctx, dir, row.id, filled, row.created);
  if (S_ISDIR(child.stx.stx_mode)) {
    RETURN_IF_ERROR(EnsureDirectory(ctx, row.id));
  }
  if (dir == kRootInode && ctx.mountpoints.names.contains(child.name)) {
    RETURN_IF_ERROR(
        NoteInRoot(ctx, marks.For(ctx, row.id), child.name, row.id));
  }
  if (dir_ok) {
    RETURN_IF_ERROR(LinkDentry(ctx, dir, child.name, row.id));
    if (filled) {
      RETURN_IF_ERROR(RecordNamed(ctx, snapshot, row.id, child.stx));
    }
  }
  if (child_ok && child.symlink_target.has_value()) {
    RETURN_IF_ERROR(SetSymlink(ctx, row.id, *child.symlink_target));
  }
  RETURN_IF_ERROR(RecordXattrs(ctx, snapshot, row.id, child));
  return row.id;
}

}  // namespace

namespace {

// Has the client ask the server again for each name in `dir_fd`: what it has of
// them may be from before a call that the server did, and that it was told
// failed.
// Pinned: NfsFactsTest.NamesAfterAStatxOfTheDirectoryAreTheServers
absl::Status AskForNamesAgain(Context &ctx, Request &request,
                              const FileDescriptor &dir_fd)
    ABSL_EXCLUSIVE_LOCKS_REQUIRED(kMayWaitForDisk) {
  BackingCall(ctx, request, "statx");
  return BackingStatx(dir_fd, "", AT_EMPTY_PATH | AT_STATX_FORCE_SYNC,
                      STATX_CTIME)
      .status();
}

// Whether what a population begun at `snapshot` found of `dir` is still so:
// nothing changed it, and nothing cleared its completeness since the reading of
// `names` began, which the table still has.
absl::StatusOr<bool> MayRecord(Context &ctx, CacheFill snapshot, InodeId dir,
                               const DirectoryNames &names) {
  ASSIGN_OR_RETURN(int64_t epoch, DirEpoch(ctx, dir));
  return CanFill(ctx, snapshot, dir) && epoch == names.epoch() &&
         !names.is_dropped();
}

// Appends the names of the parts of `names` from the `first`-th to the one
// before `last`, as ListPart.
absl::Status ListParts(const DirectoryNames &names, size_t first, size_t last,
                       std::vector<ListedName> &listed) {
  for (size_t i = first; i < last; ++i) {
    RETURN_IF_ERROR(ListPart(names, names.parts()[i], listed));
  }
  return absl::OkStatus();
}

// Reads one part of `names`, as PartReading has it. Whether there may be more.
absl::StatusOr<bool> ReadPart(Context &ctx, Request &request,
                              DirectoryNames &names)
    ABSL_EXCLUSIVE_LOCKS_REQUIRED(kMayWaitForDisk) {
  // uint64_t elements, not char: a FixedArray's destructor visits each one in
  // an unoptimized build.
  absl::FixedArray<uint64_t> buf(kDirentBufferBytes / sizeof(uint64_t));
  PartReading part(names.bytes(), ctx.filesystem.attributes_come_with_names);
  size_t before = 0;
  do {
    before = names.bytes();
    RETURN_IF_ERROR(
        ReadNames(ctx, request, std::span<uint64_t>(buf), names).status());
  } while (part.ReadsOn(names.bytes() - before));
  return part.may_have_more();
}

// Records `name`, which a reading of `dir` just met (RowOf).
absl::Status RecordListedName(Context &ctx, InodeId dir,
                              const ListedName &name) {
  ASSIGN_OR_RETURN(LookupResult found, CachedLookup(ctx, dir, name.name));
  NameMet met = {.ino = name.ino,
                 .is_boundary = found.kind == LookupResult::Kind::kRefused,
                 .may_be_hidden =
                     ctx.hidden_files.has_value() && MayBeHiddenName(name.name),
                 .may_be_the_clients = MayHaveNameOfClient(ctx, name.name)};
  if (found.kind == LookupResult::Kind::kFound) {
    ASSIGN_OR_RETURN(CachedAttr attr, GetAttr(ctx, found.id));
    met.leads_to = attr.backing_ino;
  }
  if (found.kind == LookupResult::Kind::kUnknown) {
    ASSIGN_OR_RETURN(met.may_be_unsynced, MayBeUnsynced(ctx, dir, name.name));
  }
  RowOfNameMet row = RowOf(met);
  if (row == RowOfNameMet::kStays) return absl::OkStatus();
  if (row == RowOfNameMet::kListed) {
    return SetListed(ctx, dir, name.name, {.ino = name.ino, .type = name.type});
  }
  return MarkUnknown(ctx, dir,
                     std::vector<std::string>{std::string(name.name)});
}

// Records the names of the parts that `names`, `dir`'s, read since it was last
// recorded, in the population's transaction: one that the cache knows keeps its
// row, and each other gets a listed one, for whoever needs its object to probe.
// That makes no name absent, so what it leaves is true after a crash, though
// the reading goes on. New rows go in by inode number, and a listing probes
// them in the order of the rows: so ext4, and nearly so xfs, has its inodes on
// the disk (docs/design.md, "Readdir").
absl::Status RecordParts(Context &ctx, InodeId dir, DirectoryNames &names) {
  std::vector<ListedName> listed;
  RETURN_IF_ERROR(
      ListParts(names, names.recorded(), names.parts().size(), listed));
  std::ranges::sort(listed, {}, [](const ListedName &name) {
    return std::pair(name.ino, name.name);
  });
  // At another epoch its completeness was cleared once, perhaps for a change
  // behind dcfs (ReconcileAttrs), after which a name may be gone, or another
  // object's with the number of the one before: all are probed again. All at
  // once, before a listing can give one, and only as the reading begins: a row
  // from after that is one that a request has just probed.
  if (names.recorded() == 0 && names.epoch() != 0) {
    RETURN_IF_ERROR(ForgetPositiveDentries(ctx, dir));
  }
  for (const ListedName &name : listed) {
    RETURN_IF_ERROR(RecordListedName(ctx, dir, name));
  }
  return absl::OkStatus();
}

// The names that `dir` holds, once `names` has read it to its end: those that
// it read, and those that changed through dcfs since it began, by their rows.
// It may have met one of these or not.
absl::StatusOr<std::vector<std::string>> NamesHeld(
    Context &ctx, InodeId dir, const DirectoryNames &names) {
  std::vector<ListedName> listed;
  RETURN_IF_ERROR(ListParts(names, 0, names.parts().size(), listed));
  std::vector<std::string> held;
  held.reserve(listed.size() + names.changed().size());
  for (const ListedName &name : listed) held.emplace_back(name.name);
  for (const std::string &name : names.changed()) {
    ASSIGN_OR_RETURN(LookupResult found, CachedLookup(ctx, dir, name));
    if (found.kind == LookupResult::Kind::kNegative) continue;
    // One that has no row is unknown, not absent.
    RETURN_IF_ERROR(EnsureDentry(ctx, dir, name));
    held.push_back(name);
  }
  return held;
}

// Before a listing of `dir`, open as `dir_fd`: whether it is to show if the NFS
// client has a name of its own there (rules 10 and 13). The client then asks
// the server.
absl::StatusOr<bool> LooksForNamesOfClient(Context &ctx, Request &request,
                                           InodeId dir,
                                           const FileDescriptor &dir_fd)
    ABSL_EXCLUSIVE_LOCKS_REQUIRED(kMayWaitForDisk) {
  if (!ctx.hidden_files.has_value()) return false;
  HiddenFiles &hidden_files = *ctx.hidden_files;
  ASSIGN_OR_RETURN(bool missed_removals, MissedRemovalsIn(ctx, dir));
  if (missed_removals) {
    hidden_files.Suspect(AnswerMark(ctx.answers, dir), dir, {});
  }
  if (!hidden_files.MayHaveClientsName(dir)) return false;
  RETURN_IF_ERROR(AskForNamesAgain(ctx, request, dir_fd));
  return true;
}

// Reads `file` again, whose name of the client's is gone. If that was the last
// one, the file is gone, and its row goes.
absl::Status AfterClientsName(Context &ctx, Request &request, InodeId file)
    ABSL_EXCLUSIVE_LOCKS_REQUIRED(kMayWaitForDisk) {
  absl::StatusOr<CachedAttr> row = GetAttr(ctx, file);
  if (absl::IsNotFound(row.status())) return absl::OkStatus();
  RETURN_IF_ERROR(row.status());
  absl::Status read = RefreshAttrs(ctx, request, file);
  if (MayBeGone(read) && row->st.st_nlink <= 1 &&
      !MayStoreUnseen(ctx, file, row->st.st_mode)) {
    return ForgetStale(ctx, file);
  }
  return absl::IsNotFound(read) ? absl::OkStatus() : read;
}

// The reading of `dir`'s names that a request left, unless `dir` was found
// changed behind dcfs since (OpenToList looks), or a new one. It stays in the
// table while this request uses it.
absl::StatusOr<absl_nonnull InterruptedReadings::InUse> NamesToRead(
    Context &ctx, Request &request, InodeId dir)
    ABSL_EXCLUSIVE_LOCKS_REQUIRED(kMayWaitForDisk) {
  ASSIGN_OR_RETURN(DirectoryToList opened, OpenToList(ctx, request, dir));
  ASSIGN_OR_RETURN(int64_t epoch, DirEpoch(ctx, dir));
  InterruptedReadings::InUse left = ctx.interrupted_readings.Take(dir);
  if (left != nullptr && left->epoch() == epoch) return left;
  return ctx.interrupted_readings.Begin(dir, std::move(opened).ReadFrom(epoch));
}

// Tells the events of the names that a population of `dir` has: those that the
// requests before it read too, for whoever asks. A request does not go through
// them.
void TellOfRead(Context &ctx, InodeId dir, const DirectoryNames &names) {
  ctx.events->PopulateRead(
      ctx, dir,
      [&](absl::FunctionRef<void(std::string_view, const NameProbe &)> each) {
        std::vector<ListedName> listed;
        LogIfFailed(ListParts(names, 0, names.parts().size(), listed),
                    "telling of the names read");
        for (const ListedName &name : listed) {
          each(name.name, {.kind = NameProbe::Kind::kUnprobed});
        }
      });
}

// A whole listing of `dir` showed no name of the NFS client's. No mutation of
// the directory overlapped it, so the client made none in it since (rule 10),
// nor since an earlier request began to read the names: a removal drops that
// reading (DirCacheFS::AskForNameOfClient). The rows of `files`, which it may
// have kept, may be cleared from now on.
void AfterSuspicion(Context &ctx, Request &request,
                    std::span<const InodeId> files)
    ABSL_EXCLUSIVE_LOCKS_REQUIRED(kMayWaitForDisk) {
  NoteMutationRow(ctx);
  for (InodeId file : files) {
    absl::Status asked = AfterClientsName(ctx, request, file);
    LOG_IF(WARNING, !asked.ok())
        << "could not read inode " << file
        << ", which the NFS client had kept by a name of its own: " << asked;
  }
}

// The transaction of a population: records the names of `dir` that `names` has
// and the cache has not, and with the last of them (`waits` is false) that the
// listing is whole. Whether it did: not if a mutation of `dir` began, ended or
// is in flight since the snapshot, or something cleared its completeness since
// (its epoch). Then the names wait for the next record. `held` gets the names
// of a whole listing.
absl::StatusOr<bool> RecordReading(Context &ctx, CacheFill snapshot,
                                   InodeId dir, DirectoryNames &names,
                                   bool waits, std::vector<std::string> &held) {
  ASSIGN_OR_RETURN(bool may_record, MayRecord(ctx, snapshot, dir, names));
  if (!may_record) return false;
  // Written before the prune: a new row gets the highest number plus one, and
  // must not get a pruned one's (formal/listing.tla).
  RETURN_IF_ERROR(RecordParts(ctx, dir, names));
  if (waits) return true;
  // An unknown name keeps the listing from being complete (IsDirComplete),
  // and a lookup of it resolves it alone.
  ASSIGN_OR_RETURN(held, NamesHeld(ctx, dir, names));
  RETURN_IF_ERROR(PruneDentriesNotIn(ctx, dir, held));
  RETURN_IF_ERROR(MarkDirComplete(ctx, dir, true));
  // Nobody needs another one, and the rows of absent names, which say what
  // became of a name that it read, are gone (formal/listing_two.tla).
  ctx.interrupted_readings.Drop(dir);
  return true;
}

}  // namespace

absl::StatusOr<Populated> PopulateDirectory(Context &ctx, Request &request,
                                            InodeId dir) {
  // Phase A: all the I/O, no transaction.
  ASSIGN_OR_RETURN(InterruptedReadings::InUse reading,
                   NamesToRead(ctx, request, dir));
  DirectoryNames &names = *reading;
  // Taken after OpenNode, whose own ReconcileAttrs may legitimately clear
  // `dir`'s completeness first, and before the listing's I/O.
  const CacheFill snapshot = BeginFill(ctx);
  // Model: PopulateRead takes place here (the snapshot and the epoch; the
  // reads below return what the directory holds now: PopulateRead).
  ctx.events->PopulateStarted(ctx, dir);
  BackingCall(ctx, request, "statx");
  ASSIGN_OR_RETURN(struct statx dir_stx,
                   BackingStatx(names.fd(), "", AT_EMPTY_PATH, kDeviceMask));
  // One that an older dcfs, or a change behind this one, left as any other.
  RETURN_IF_ERROR(
      RefuseIfNamesCannotBeKept(ctx.filesystem, names.fd(), dir_stx,
                                absl::StrCat("the directory of inode ", dir)));
  ASSIGN_OR_RETURN(bool suspect,
                   LooksForNamesOfClient(ctx, request, dir, names.fd()));
  Populated result;
  ASSIGN_OR_RETURN(result.waits, ReadPart(ctx, request, names));
  // (Whoever changed the flags since has told of them.)
  LearnAtimeFlag(ctx, request, dir, names.fd(),
                 [&] { return NoMutationSince(ctx, snapshot, dir); });
  VLOG(1) << "populating directory " << dir << ": " << names.bytes()
          << " bytes of names, more to read: " << result.waits;
  // Model: PopulateRead (the snapshot, the epoch and getdents64, as one step:
  // see formal/README.md).
  TellOfRead(ctx, dir, names);

  // Phase B: one transaction, no syscalls.
  std::vector<std::string> held;
  std::optional<AnswerMark> mark;
  if (ctx.hidden_files.has_value() && suspect) {
    mark.emplace(ctx.hidden_files->MarkSuspected(ctx.answers, dir));
  }
  RETURN_IF_ERROR(ctx.db.Transaction([&]() -> absl::Status {
    ASSIGN_OR_RETURN(result.cached, RecordReading(ctx, snapshot, dir, names,
                                                  result.waits, held));
    return absl::OkStatus();
  }));
  if (!result.cached) {
    VLOG(1) << "directory " << dir
            << ": not caching a listing read concurrently with a mutation "
               "of it";
  }
  auto of_client = [&ctx](std::string_view name) {
    return MayHaveNameOfClient(ctx, name);
  };
  if (ctx.hidden_files.has_value() && mark.has_value() && result.cached &&
      !result.waits && absl::c_none_of(held, of_client)) {
    std::vector<InodeId> files = ctx.hidden_files->EndSuspicion(*mark, dir);
    mark.reset();
    // What a fill read while they were suspect may have had the client's name.
    BeginGuardsOnly(ctx, files).End();
    BeginGuardsOnly(ctx, {{dir}}).End();
    AfterSuspicion(ctx, request, files);
  }
  // Model: PopulateCommit.
  ctx.events->PopulateCommitted(ctx, dir, snapshot.seq, result.cached);
  if (result.waits) {
    if (result.cached) names.MarkRecorded(names.parts().size());
    ctx.interrupted_readings.Leave(dir, std::move(reading));
  }
  return result;
}

namespace {

// A refused boundary is served as its stub, which needs the stub's
// recorded row: a listing or probe that could not record its result (a
// mutation of the directory overlapped it, which only coroutines make
// possible) has none to give. EAGAIN then, as for a listing that keeps
// being invalidated (TODO(coroutines): wait for the mutation instead).
absl::StatusOr<LookupResult> WithStub(LookupResult result, InodeId parent,
                                      std::string_view name) {
  if (result.kind == LookupResult::Kind::kRefused && result.id == 0) {
    return ProducedErrnoToStatus(
        EAGAIN, absl::StrCat("Boundary ", EscapeBytes(name), " in ", parent,
                             ": its stub could not be recorded"));
  }
  return result;
}

}  // namespace

absl::Status AskAgainForNamesOfClient(Context &ctx, InodeId dir) {
  if (!ctx.hidden_files.has_value()) return absl::OkStatus();
  std::vector<std::string> names = ctx.hidden_files->ClientsNamesIn(dir);
  if (names.empty()) return absl::OkStatus();
  return MarkUnknown(ctx, dir, names);
}

namespace {

// CachedLookup, which knows no name that the NFS client removes when it will.
absl::StatusOr<LookupResult> CachedAnswer(Context &ctx, InodeId parent,
                                          std::string_view name) {
  if (MayHaveNameOfClient(ctx, name)) {
    RETURN_IF_ERROR(AskAgainForNamesOfClient(ctx, parent));
  }
  return CachedLookup(ctx, parent, name);
}

// A name longer than the backing's limit skips the cache and is resolved
// alone on the backing, which answers ENAMETOOLONG (ext4, xfs and btrfs
// check the length before any I/O: Linux v7.3-rc7 fs/ext4/namei.c:1768,
// fs/xfs/xfs_iops.c:322-323, fs/btrfs/inode.c:6094-6095; that no I/O is made
// is read, not pinned). A complete listing would answer ENOENT (pjdfstest
// chmod/02.t); the error is recorded nowhere (docs/design.md, "Name limits
// are the backing's"). Nor is anything recorded of one that IsNeverRecorded.
// Pinned: NameLimitFactsTest.ANameOverStatfsNamelenIsEnametoolong
bool IsUncached(const Context &ctx, InodeId parent, std::string_view name) {
  return name.size() > ctx.name_max || IsNeverRecorded(ctx, parent);
}

}  // namespace

absl::StatusOr<LookupResult> LookupOrPopulate(Context &ctx, Request &request,
                                              InodeId parent,
                                              std::string_view name) {
  bool uncached = IsUncached(ctx, parent, name);
  Scope scope(*ctx.events, ctx, &ProtocolEvents::LookupBegin,
              &ProtocolEvents::LookupEnd, parent, name);
  // The frame's result is its End's status.
  absl::StatusOr<LookupResult> answer =
      [&]() ABSL_EXCLUSIVE_LOCKS_REQUIRED(
          kMayWaitForDisk) -> absl::StatusOr<LookupResult> {
    LookupResult result{.kind = LookupResult::Kind::kUnknown, .id = 0};
    if (!uncached) {
      ASSIGN_OR_RETURN(result, CachedAnswer(ctx, parent, name));
    }
    // `name` is a persisted refusal (see ProbeChild/SetRefused): it
    // exists on the backing filesystem but dcfs will not cache across it, so
    // this must never be reported as absent -- it is its stub, straight from
    // the cache, every time.
    if (result.kind == LookupResult::Kind::kRefused) {
      ctx.events->LookupDecided(ctx, parent, name, LookupOutcome::kRefused, 0);
      return result;
    }
    if (result.kind != LookupResult::Kind::kUnknown) {
      // Model: LookupStep (or the request's Arrive) serving from the cache.
      ctx.events->LookupDecided(ctx, parent, name,
                                result.kind == LookupResult::Kind::kFound
                                    ? LookupOutcome::kFound
                                    : LookupOutcome::kNegative,
                                result.id);
      return result;
    }

    // Resolved alone, whether or not `parent` was listed: a request reads only
    // what it was asked for (docs/design.md, "Population policy").
    // Model: LookupStep (or the request's Arrive) going to the backing
    // filesystem; no syscall since the cache read.
    ctx.events->LookupDecided(ctx, parent, name, LookupOutcome::kResolve, 0);
    ASSIGN_OR_RETURN(result, ResolveName(ctx, request, parent, name));
    return WithStub(result, parent, name);
  }();
  // Model: the answer the request's reply carries.
  if (answer.ok()) {
    ctx.events->LookupAnswered(ctx, parent, name,
                               answer->kind == LookupResult::Kind::kFound
                                   ? LookupAnswer::kFound
                               : answer->kind == LookupResult::Kind::kRefused
                                   ? LookupAnswer::kRefused
                                   : LookupAnswer::kNegative,
                               answer->id);
  }
  return scope.Finish(std::move(answer));
}

namespace {

// The parent of `dir` (an inode or a subvolume stub) once its ".." is open
// as `up_fd`: identified, and recorded as a fill begun at `snapshot` (the
// root, or a row found or added).
absl::StatusOr<InodeId> ParentOf(Context &ctx, Request &request,
                                 const CacheFill &snapshot, InodeId dir,
                                 const FileDescriptor &up_fd)
    ABSL_EXCLUSIVE_LOCKS_REQUIRED(kMayWaitForDisk);

// The row of the directory `fd`, made if it has none, and whether it has the
// directory's attributes now. `what` says which it is, for an error.
struct FoundDirectory {
  InodeId id = 0;
  bool filled = false;
};
absl::StatusOr<FoundDirectory> RecordDirectory(Context &ctx, Request &request,
                                               const CacheFill &snapshot,
                                               const FileDescriptor &fd,
                                               std::string_view what)
    ABSL_EXCLUSIVE_LOCKS_REQUIRED(kMayWaitForDisk);

}  // namespace

absl::StatusOr<InodeId> ParentOf(
    Context &ctx, Request &request, InodeId dir,
    std::optional<InterruptionPoint> interruption_point) {
  ASSIGN_OR_RETURN(std::optional<InodeId> cached, CachedParentOf(ctx, dir));
  if (cached.has_value()) return *cached;

  // `dir`'s own dentry is unknown (audit F6): ask the backing filesystem,
  // recording the parent's row as PopulateDirectory records a child.
  if (interruption_point.has_value()) {
    RETURN_IF_ERROR(CheckInterrupted(ctx, request, *interruption_point));
  }
  const CacheFill snapshot = BeginFill(ctx);
  ctx.events->ParentLookupStarted(ctx, dir);
  ASSIGN_OR_RETURN(FileDescriptor dir_fd,
                   OpenNode(ctx, request, dir, O_PATH | O_DIRECTORY));
  // No database access until the GetAttr below.
  BackingCall(ctx, request, "openat, statx");
  ASSIGN_OR_RETURN(FileDescriptor up_fd,
                   BackingOpenat(dir_fd, "..", O_PATH | O_DIRECTORY));
  return ParentOf(ctx, request, snapshot, dir, up_fd);
}

namespace {

absl::StatusOr<InodeId> ParentOf(Context &ctx, Request &request,
                                 const CacheFill &snapshot, InodeId dir,
                                 const FileDescriptor &up_fd) {
  ASSIGN_OR_RETURN(
      FoundDirectory parent,
      RecordDirectory(ctx, request, snapshot, up_fd,
                      absl::StrCat("the parent of directory ", dir)));
  if (parent.id == kRootInode) return kRootInode;
  VLOG(1) << "directory " << dir
          << ": dentry unknown, resolved its parent from the backing "
             "filesystem";
  // Model: a whole getattr fill of the parent (see formal/README.md).
  ctx.events->ParentRecorded(ctx, dir, parent.id, snapshot.seq, parent.filled);
  return parent.id;
}

absl::StatusOr<FoundDirectory> RecordDirectory(Context &ctx, Request &request,
                                               const CacheFill &snapshot,
                                               const FileDescriptor &fd,
                                               std::string_view what) {
  ASSIGN_OR_RETURN(struct statx stx, StatFd(ctx, request, fd));
  RETURN_IF_ERROR(RefuseReservedIno(ctx.filesystem, stx, what));
  // The clone holds no mount below SOURCE, and a subvolume is a stub that is
  // never entered, so ".." is on `dir`'s filesystem; `dir` is not the root,
  // so ".." is at most the root.
  ASSIGN_OR_RETURN(CachedAttr root_attr, GetAttr(ctx, kRootInode));
  if (root_attr.backing_ino == stx.stx_ino) {
    return FoundDirectory{.id = kRootInode};
  }
  RETURN_IF_ERROR(RefuseIfNamesCannotBeKept(ctx.filesystem, fd, stx, what));
  BackingCall(ctx, request, "FileHandle::FromFd, ReadGeneration");
  ASSIGN_OR_RETURN(FileHandle handle, FileHandle::FromFd(fd));
  ASSIGN_OR_RETURN(uint64_t gen,
                   GenerationOf(ctx.filesystem, handle, fd, stx.stx_mode));
  FoundDirectory found;
  AnswerMark mountpoint_mark = ctx.MarkMountpointRow(stx.stx_ino);
  RETURN_IF_ERROR(ctx.db.Transaction([&]() -> absl::Status {
    ASSIGN_OR_RETURN(UpsertResult row,
                     UpsertInode(ctx, snapshot, handle, stx, gen,
                                 StatOnDisk::kNotKnownToDiffer));
    ASSIGN_OR_RETURN(bool may_change, MayChangeUnseen(ctx, row.id, stx));
    found.filled = CanFill(ctx, snapshot, row.id) && !may_change &&
                   StatxTimesAreTimes(stx);
    if (!found.filled) {
      RETURN_IF_ERROR(MarkAttrsUnknown(ctx, row.id));
    }
    // Step 23.11: a row inserted here is born dirty, whatever the
    // grandparent's mark (which this cannot see). Through dcfs it cannot be
    // a directory whose create is not yet durable: `dir` got into it by
    // that directory's nodeid, so its row came first (from phase 3 or
    // RecordChild, which mark it). An out-of-band move of `dir` into one
    // whose phase 3 never ran is what is left: rare, and the mark is cheap
    // (docs/design.md, "Born-dirty create").
    if (row.created) {
      InodeId born[] = {row.id};
      RETURN_IF_ERROR(MarkDirty(ctx, born));
    }
    RETURN_IF_ERROR(EnsureDirectory(ctx, row.id));
    found.id = row.id;
    return absl::OkStatus();
  }));
  return found;
}

absl::Status NoSuchObject(InodeId id, std::string_view why) {
  return ErrnoToStatus(ESTALE, absl::StrCat("Nodeid ", id, " ", why));
}

// Whether SOURCE, whose root has the inode number `root_ino`, is the whole
// filesystem (of btrfs, the whole subvolume): then no file of it is outside.
absl::StatusOr<bool> IsWholeFilesystem(Context &ctx, const ProcDir &proc,
                                       uint64_t root_ino) {
  if (ctx.filesystem.root_ino.has_value()) {
    return root_ino == *ctx.filesystem.root_ino;
  }
  ASSIGN_OR_RETURN(const FileDescriptor *asked, ToAskXfs(ctx, &proc));
  ASSIGN_OR_RETURN(uint64_t of_filesystem, XfsRootInode(*asked));
  return root_ino == of_filesystem;
}

// What RecordByNumber found at the number.
struct FoundByNumber {
  // The object, held until its row is in the cache (UpsertInode says why).
  FileDescriptor held;
  FileHandle handle;
  struct statx stx = {};
  uint64_t backing_gen = 0;
  StatOnDisk on_disk = StatOnDisk::kNotKnownToDiffer;
  // A file that may be outside SOURCE.
  bool unnamed = false;
};

// The object that `id` names, asked of the backing: ESTALE if there is none, or
// if it is a directory outside SOURCE.
absl::StatusOr<FoundByNumber> FindByNumber(Context &ctx, Request &request,
                                           const ProcDir &proc, InodeId id)
    ABSL_EXCLUSIVE_LOCKS_REQUIRED(kMayWaitForDisk) {
  RET_CHECK(ctx.filesystem.handle_format.has_value());
  HandleFormat format = *ctx.filesystem.handle_format;
  HandleIdentity wanted = {.ino =
                               static_cast<uint64_t>(id) - kDerivedNodeidBase};
  ASSIGN_OR_RETURN(AttrAndHandle root, GetAttrAndHandle(ctx, kRootInode));
  if (wanted.ino == root.attr.backing_ino) {
    return NoSuchObject(id, "is of SOURCE's root, which has nodeid 1");
  }
  ASSIGN_OR_RETURN(HandleIdentity of_root, ReadHandle(format, root.handle));
  wanted.tree_id = of_root.tree_id;
  // No database access below.
  BackingCall(ctx, request, "open_by_handle_at, statx, openat");
  if (format == HandleFormat::kXfs) {
    ASSIGN_OR_RETURN(const FileDescriptor *asked, ToAskXfs(ctx, &proc));
    absl::StatusOr<uint32_t> generation = XfsGeneration(*asked, wanted.ino);
    int error = ErrnoOf(generation.status());
    if (error == ENOENT || error == EINVAL) {
      return NoSuchObject(
          id, absl::StrCat("names no object: ", generation.status()));
    }
    ASSIGN_OR_RETURN(wanted.generation, std::move(generation));
  }
  ASSIGN_OR_RETURN(FileHandle made, MakeHandle(format, wanted));
  // ESTALE if no object has the number.
  FoundByNumber found;
  ASSIGN_OR_RETURN(found.held, made.OpenQuietly(ctx.mounts, O_PATH));
  const FileDescriptor &fd = found.held;
  ASSIGN_OR_RETURN(found.stx, BackingStatx(fd, "", AT_EMPTY_PATH, kAttrMask));
  if (found.stx.stx_nlink == 0) return NoSuchObject(id, "is removed");
  // The handle was made without the object's generation, or with one that may
  // have changed since.
  ASSIGN_OR_RETURN(found.handle, FileHandle::FromFd(fd));
  ASSIGN_OR_RETURN(found.backing_gen,
                   GenerationOf(ctx.filesystem, found.handle, fd,
                                static_cast<mode_t>(found.stx.stx_mode)));
  RET_CHECK_EQ(found.stx.stx_ino, wanted.ino);
  found.on_disk = CompareWithDisk(ctx, request, found.stx);
  if (S_ISDIR(found.stx.stx_mode)) {
    // Through the clone, a parent outside its root is ENOENT.
    // Pinned: HandleBytesTest.ADirectoryOutsideABindMountHasNoParentOnIt
    absl::Status up = BackingOpenat(fd, "..", O_PATH | O_DIRECTORY).status();
    if (ErrnoOf(up) == ENOENT) return NoSuchObject(id, "is outside SOURCE");
    RETURN_IF_ERROR(up);
    ASSIGN_OR_RETURN(std::optional<std::string_view> why,
                     WhyNamesCannotBeKept(ctx.filesystem, fd, found.stx));
    if (why.has_value()) return NoSuchObject(id, absl::StrCat("is ", *why));
    return found;
  }
  ASSIGN_OR_RETURN(bool whole,
                   IsWholeFilesystem(ctx, proc, root.attr.backing_ino));
  found.unnamed = !whole;
  return found;
}

void NoteSide(MountpointNames &mountpoints, const AnswerMark &mark,
              std::span<const InodeId> way, bool is_below) {
  auto &side = is_below ? mountpoints.below : mountpoints.outside;
  for (InodeId id : way) {
    mark.ExpectNames(id);
    side.insert(id);
  }
}

// Whether directory `id` is at or below a mountpoint name, by its way to the
// root as far as nothing is known of it. The directories on the way are then
// noted. EIO if the way leads back to itself: a damaged cache. ESTALE if the
// number of one of them went to another object before its side was known.
absl::StatusOr<bool> FindSide(Context &ctx, Request &request, InodeId id)
    ABSL_EXCLUSIVE_LOCKS_REQUIRED(kMayWaitForDisk) {
  MountpointNames &mountpoints = ctx.mountpoints;
  absl::btree_map<InodeId, uint32_t> way;  // Each with its generation.
  std::optional<bool> below;
  for (InodeId at = id; !below.has_value();) {
    ASSIGN_OR_RETURN(bool outside, KnownOutside(ctx, at));
    if (mountpoints.Covers(at) || mountpoints.below.contains(at)) {
      below = true;
    } else if (outside) {
      below = false;
    } else {
      ASSIGN_OR_RETURN(uint32_t generation, GetGeneration(ctx, at));
      if (!way.try_emplace(at, generation).second) {
        return ProducedErrnoToStatus(
            EIO,
            absl::StrCat("Corrupt cache: directory ", at, " is below itself"));
      }
      ASSIGN_OR_RETURN(at, ParentOf(ctx, request, at));
    }
  }
  std::vector<InodeId> ids;
  for (const auto &[dir, generation] : way) {
    ASSIGN_OR_RETURN(uint32_t now, GetGeneration(ctx, dir));
    if (now != generation) {
      return ErrnoToStatus(
          ESTALE, absl::StrCat("Inode ", dir, " is another object now"));
    }
    ids.push_back(dir);
  }
  NoteSide(mountpoints, AnswerMark(ctx.answers, ids), ids, *below);
  return *below;
}

bool SameDevice(const struct statx &a, const struct statx &b) {
  return a.stx_dev_major == b.stx_dev_major &&
         a.stx_dev_minor == b.stx_dev_minor;
}

absl::Status NotBelowSource(InodeId id, std::string_view why) {
  return ErrnoToStatus(
      ESTALE,
      absl::StrCat("Subvolume nodeid ", static_cast<uint64_t>(id), " ", why));
}

// The directory holding subvolume root `root` (`root_stx`) if it lies below
// SOURCE (`source`: clone's root) with no subvolume between (formal/ident.tla,
// Below); ESTALE otherwise. Through the clone, ".." outside its root is ENOENT
// (fs/namei.c:follow_dotdot, path_connected's is_subdir, Linux v6.18), so an
// openable parent is below SOURCE, and one on SOURCE's st_dev is in SOURCE's
// own tree with no subvolume between; one nested in a subvolume below SOURCE
// is on that subvolume's st_dev (ident_decode_crosses_subvols).
// Pinned: SubvolFactsTest.ASubvolumeOutsideTheCloneOpensByHandleButHasNoParent
// Pinned: SubvolFactsTest.DotDotOfANestedSubvolumeIsItsParentsRoot
absl::StatusOr<FileDescriptor> HolderBelowSource(InodeId id,
                                                 const FileDescriptor &root,
                                                 const struct statx &root_stx,
                                                 const struct statx &source) {
  // The root of the subvolume SOURCE is in: SOURCE itself, served as the
  // root (nodeid 1), whose ".." through the clone is itself (follow_dotdot,
  // in_root), or one above SOURCE (ident_decode_own_subvolume).
  if (SameDevice(root_stx, source)) {
    return NotBelowSource(id, "is SOURCE's own subvolume");
  }
  // ENOENT only: any other failure (EMFILE, ENOMEM) says nothing of where
  // the subvolume is, and is returned as it is.
  absl::StatusOr<FileDescriptor> up =
      BackingOpenat(root, "..", O_PATH | O_DIRECTORY);
  if (!up.ok() && ErrnoOf(up.status()) == ENOENT) {
    return NotBelowSource(
        id, absl::StrCat("is outside SOURCE (its \"..\" is ENOENT): ",
                         up.status()));
  }
  if (!up.ok()) return up.status();
  ASSIGN_OR_RETURN(struct statx stx, BackingStatx(*up, "", AT_EMPTY_PATH, 0));
  if (!SameDevice(stx, source)) {
    return NotBelowSource(id, "is inside another subvolume");
  }
  return *std::move(up);
}

}  // namespace

absl::StatusOr<FoundSubvolume> FindSubvolume(Context &ctx, Request &request,
                                             InodeId id) {
  uint64_t tree_id = static_cast<uint64_t>(id) - kSubvolumeNodeidBase;
  ASSIGN_OR_RETURN(const FileDescriptor *source, ctx.mounts.Get());
  // No database access below.
  BackingCall(ctx, request,
              "statx, open_by_handle_at, BTRFS_IOC_GET_SUBVOL_INFO, openat");
  ASSIGN_OR_RETURN(struct statx source_stx,
                   BackingStatx(*source, "", AT_EMPTY_PATH, 0));
  // ESTALE: no tree of that id, a deleted subvolume's (B7) or any handle off
  // btrfs (fs/fhandle.c:do_handle_to_path makes every decode error but
  // ENOMEM ESTALE, Linux v6.18). Any other failure (ENOMEM, EMFILE) says
  // nothing of the subvolume, and is returned as it is.
  // Pinned: CloneFactsTest.ASubvolumesHandleOfNoSubvolumeIsStale
  // Pinned: SubvolFactsTest.ASubvolumeDeletedWhileTheCloneIsHeldGoesStale
  absl::StatusOr<FileDescriptor> root = SubvolumeRootHandle(tree_id).Open(
      ctx.mounts, S_IFDIR, O_PATH | O_DIRECTORY);
  if (!root.ok() && ErrnoOf(root.status()) == ESTALE) {
    return NotBelowSource(id,
                          absl::StrCat("names no subvolume: ", root.status()));
  }
  if (!root.ok()) return root.status();
  ASSIGN_OR_RETURN(struct statx root_stx,
                   BackingStatx(*root, "", AT_EMPTY_PATH, kAttrMask));
  ASSIGN_OR_RETURN(FileDescriptor holder,
                   HolderBelowSource(id, *root, root_stx, source_stx));
  ASSIGN_OR_RETURN(SubvolumeInfo info, GetSubvolumeInfo(*root));
  // The tree btrfs opened, which fs/btrfs/export.c:btrfs_get_dentry takes
  // from the handle, so `id`'s; the kernel checks that a reply's nodeid is
  // the handle's (fs/fuse/inode.c:fuse_get_dentry).
  // Pinned: SubvolFactsTest.ASubvolumeRootsHandleIsInode256OfItsTree
  // Pinned: FuseRequestFactsTest.AHandleDecodeChecksTheReplysNodeid
  ASSIGN_OR_RETURN(SubvolumeIdentity identity, DeriveSubvolumeIdentity(info));
  // Its fields but these are `root_stx`'s (WithStatx).
  CachedAttr attr;
  attr.valid = true;
  attr.fuse_gen = identity.generation;
  attr.backing_ino = identity.nodeid;
  attr.st.st_ino = static_cast<ino_t>(identity.nodeid);
  return FoundSubvolume{.identity = identity,
                        .attr = WithStatx(attr, root_stx),
                        .holder = std::move(holder)};
}

namespace {

// LookAtSide of an inode that is not marked.
absl::Status SettleSide(Context &ctx, Request &request, InodeId id)
    ABSL_EXCLUSIVE_LOCKS_REQUIRED(kMayWaitForDisk) {
  ASSIGN_OR_RETURN(std::optional<mode_t> mode, ModeIfNotKnownOutside(ctx, id));
  if (!mode.has_value() || !S_ISDIR(*mode)) return absl::OkStatus();
  if (ctx.mountpoints.Guarded()) {
    ASSIGN_OR_RETURN(bool below, FindSide(ctx, request, id));
    if (below) return absl::OkStatus();
  }
  // It is outside (or no name can have anything below): its attributes show
  // that from now on, with rule C's mark, before any name in it is recorded.
  CacheFill snapshot = BeginFill(ctx);
  ASSIGN_OR_RETURN(struct statx stx, StatNode(ctx, request, id));
  // What an earlier look left goes, or the record would be refused. Not sooner:
  // until the mark is made it holds off every other record of this directory,
  // so there is no wait between the two.
  ctx.mountpoints.unsettled.erase(id);
  RETURN_IF_ERROR(FillAttrsFromStatx(ctx, id, snapshot, stx));
  ASSIGN_OR_RETURN(bool known, KnownOutside(ctx, id));
  if (known) return absl::OkStatus();
  return FailedPreconditionErrorBuilder()
         << "the attributes of directory " << id << " could not be recorded";
}

}  // namespace

absl::StatusOr<std::vector<BackingDirent>> ReadDirectoryFrom(
    Context &ctx, Request &request, InodeId id, off_t off, size_t size) {
  ASSIGN_OR_RETURN(FileDescriptor dir,
                   OpenNode(ctx, request, id, O_RDONLY | O_DIRECTORY));
  BackingCall(ctx, request, "lseek, getdents64");
  RETURN_IF_ERROR(BackingLseek(dir, off, SEEK_SET).status());
  absl::FixedArray<uint64_t> buf(size / sizeof(uint64_t));
  ASSIGN_OR_RETURN(ssize_t got, BackingGetdents64(dir, buf.data(),
                                                  buf.size() * sizeof(buf[0])));
  std::vector<BackingDirent> names;
  RETURN_IF_ERROR(
      ForEveryDirent(SpanOf(reinterpret_cast<const char *>(buf.data()),
                            static_cast<size_t>(got)),
                     [&](const Dirent &dirent) {
                       names.push_back({.name = std::string(dirent.name),
                                        .ino = dirent.ino,
                                        .type = ModeOfDirentType(dirent.type),
                                        .next = dirent.next});
                     }));
  return names;
}

absl::Status LookAtSide(Context &ctx, Request &request, InodeId id) {
  MountpointNames &mountpoints = ctx.mountpoints;
  if (!mountpoints.MarksFirstRecords() ||
      (mountpoints.Below(id) && !mountpoints.unsettled.contains(id))) {
    return absl::OkStatus();
  }
  absl::Status settled = SettleSide(ctx, request, id);
  if (settled.ok()) {
    mountpoints.unsettled.erase(id);
    return settled;
  }
  mountpoints.unsettled.insert(id);
  return settled;
}

absl::Status RecordByNumber(Context &ctx, Request &request, const ProcDir &proc,
                            InodeId id) {
  CacheFill snapshot = BeginFill(ctx);
  ASSIGN_OR_RETURN(FoundByNumber found, FindByNumber(ctx, request, proc, id));
  AnswerMark mountpoint_mark = ctx.MarkMountpointRow(found.stx.stx_ino);
  std::optional<AllAnswerMark> all;
  if (found.unnamed && !ctx.unnamed_rows) all.emplace(ctx.answers);
  RETURN_IF_ERROR(ctx.db.Transaction([&]() -> absl::Status {
    ASSIGN_OR_RETURN(UpsertResult row,
                     UpsertInode(ctx, snapshot, found.handle, found.stx,
                                 found.backing_gen, found.on_disk));
    RET_CHECK_EQ(row.id, id);
    // Born dirty, as ParentOf's.
    if (row.created) RETURN_IF_ERROR(MarkDirty(ctx, {{row.id}}));
    if (found.unnamed) {
      RETURN_IF_ERROR(ForgetSide(ctx, id));
      return ctx.unnamed_rows ? absl::OkStatus() : SetUnnamedRows(ctx.db);
    }
    // (UpsertInode has seen to a fill that may not.)
    if (MayStoreUnseen(ctx, id, found.stx.stx_mode) ||
        !StatxTimesAreTimes(found.stx)) {
      RETURN_IF_ERROR(MarkAttrsUnknown(ctx, id));
    }
    if (!S_ISDIR(found.stx.stx_mode)) return absl::OkStatus();
    return EnsureDirectory(ctx, id);
  }));
  if (all.has_value()) ctx.NoteUnnamedRows(*all);
  return absl::OkStatus();
}

// In ParentOf's order: the fill's snapshot and its event, then the backing
// reads.
absl::StatusOr<InodeId> SubvolumeParent(Context &ctx, Request &request,
                                        InodeId id) {
  CacheFill snapshot = BeginFill(ctx);
  ctx.events->ParentLookupStarted(ctx, id);
  ASSIGN_OR_RETURN(FoundSubvolume found, FindSubvolume(ctx, request, id));
  // The holder is on SOURCE's own st_dev (HolderBelowSource).
  return ParentOf(ctx, request, snapshot, id, found.holder);
}

namespace {

// What the probe of a name found: `child`, a `refused` boundary, or neither: it
// is not there.
struct ProbedName {
  std::string_view name;
  std::optional<ChildRecord> child = std::nullopt;
  std::optional<RefusedBoundary> refused = std::nullopt;
};

// Probes `name` in `parent` (openat O_PATH, statx, handle, generation, symlink
// target, xattrs), as a population probes each of its names. A subvolume that
// cannot be identified is an error: its name stays unknown.
absl::StatusOr<ProbedName> ProbeToResolve(Context &ctx, Request &request,
                                          const FileDescriptor &parent_fd,
                                          const struct statx &parent_stx,
                                          InodeId parent, std::string_view name)
    ABSL_EXCLUSIVE_LOCKS_REQUIRED(kMayWaitForDisk) {
  ProbedName probed = {.name = name};
  BackingCall(ctx, request, "ProbeChild");
  ASSIGN_OR_RETURN(probed.child,
                   ProbeChild(ctx, request, parent_fd, parent_stx, parent, name,
                              probed.refused, [&](const NameProbe &probe) {
                                // Model: ResolveProbe.
                                ctx.events->ResolveProbed(ctx, parent, name,
                                                          probe);
                              }));
  if (probed.refused.has_value()) {
    RETURN_IF_ERROR(probed.refused->identity.status());
  }
  return probed;
}

// Records what a probe found, in the caller's transaction: the dentry only if
// `dir_ok` (CanFill of `parent`). Returns the lookup's answer.
absl::StatusOr<LookupResult> RecordResolved(Context &ctx, CacheFill snapshot,
                                            InodeId parent,
                                            const ProbedName &probed,
                                            bool dir_ok, RootNameMarks &marks) {
  if (probed.child.has_value()) {
    std::optional<bool> parent_marked;
    ASSIGN_OR_RETURN(InodeId id,
                     RecordChild(ctx, snapshot, parent, *probed.child, dir_ok,
                                 parent_marked, marks));
    return LookupResult{.kind = LookupResult::Kind::kFound, .id = id};
  }
  if (probed.refused.has_value()) {
    InodeId stub = 0;  // None unless recorded (see LookupOrPopulate).
    // (Where nothing is recorded too: the stub is served from its row.)
    if (dir_ok || IsNeverRecorded(ctx, parent)) {
      ASSIGN_OR_RETURN(
          stub, SetRefused(ctx, parent, probed.name, probed.refused->root,
                           *probed.refused->identity));
    }
    return LookupResult{.kind = LookupResult::Kind::kRefused, .id = stub};
  }
  if (dir_ok) RETURN_IF_ERROR(SetNegative(ctx, parent, probed.name));
  if (ctx.hidden_files.has_value() && MayHaveNameOfClient(ctx, probed.name) &&
      ctx.hidden_files->MayHaveClientsName(parent)) {
    // The client removed it: a listing says whether it has another.
    RETURN_IF_ERROR(MarkDirComplete(ctx, parent, false));
  }
  return LookupResult{.kind = LookupResult::Kind::kNegative, .id = 0};
}

// RecordTogether's writes, in its transaction.
absl::Status RecordResolvedAll(Context &ctx, CacheFill snapshot, InodeId parent,
                               std::span<const ProbedName> probed,
                               ResolvedNames &resolved, RootNameMarks &marks) {
  resolved.changed = !CanFill(ctx, snapshot, parent);
  for (const ProbedName &name : probed) {
    ASSIGN_OR_RETURN(LookupResult result,
                     RecordResolved(ctx, snapshot, parent, name,
                                    /*dir_ok=*/!resolved.changed, marks));
    resolved.results.push_back(result);
  }
  return absl::OkStatus();
}

// Records `probed`, names of `parent`, as a fill (CanFill): all of them, in one
// transaction, or none.
absl::StatusOr<ResolvedNames> RecordTogether(
    Context &ctx, CacheFill snapshot, InodeId parent,
    std::span<const ProbedName> probed) {
  ResolvedNames resolved;
  std::vector<InodeId> marked;
  if (!ctx.mountpoints.names.empty()) {
    for (const ProbedName &name : probed) {
      if (!name.child.has_value()) continue;
      uint64_t ino = name.child->stx.stx_ino;
      if (parent == kRootInode && ctx.filesystem.handle_format.has_value() &&
          ctx.mountpoints.names.contains(name.name)) {
        marked.push_back(static_cast<InodeId>(kDerivedNodeidBase + ino));
      } else if (std::optional<InodeId> id = ctx.MountpointIdToClean(ino)) {
        marked.push_back(*id);
      }
    }
  }
  AnswerMark mark(ctx.answers, marked);
  RootNameMarks root_marks{.before = mark, .discovered = {}};
  absl::Status committed = ctx.db.Transaction([&] {
    return RecordResolvedAll(ctx, snapshot, parent, probed, resolved,
                             root_marks);
  });
  if (!committed.ok()) {
    ctx.events->ResolvesUndone(ctx, parent);
    return committed;
  }
  for (const ProbedName &name : probed) {
    // Model: ResolveCommit.
    ctx.events->ResolveCommitted(ctx, parent, name.name, snapshot.seq,
                                 !resolved.changed);
  }
  return resolved;
}

// Records `probed` alone. If that fails, a name that is there stops with it: it
// is answered with a node id, which is its row's. One that is not there needs
// none. A recovering start asks for the record alone (RereadNames counts those
// it could not make).
ResolvedNames RecordAlone(Context &ctx, CacheFill snapshot, InodeId parent,
                          const ProbedName &probed) {
  absl::StatusOr<ResolvedNames> recorded =
      RecordTogether(ctx, snapshot, parent, std::span(&probed, 1));
  if (recorded.ok()) return *std::move(recorded);
  if (probed.child.has_value() || probed.refused.has_value() || ctx.rereading) {
    return {.stopped = std::move(recorded).status()};
  }
  AnswerUnrecorded(ctx, parent, "absence of a name", recorded.status());
  return {.results = {{.kind = LookupResult::Kind::kNegative, .id = 0}},
          .changed = !CanFill(ctx, snapshot, parent)};
}

// Records `probed` together. If that fails, it may be for one name alone (a
// damaged row), which must not keep back the others: each is recorded alone,
// up to the first that stops. A listing so gets as far as it can.
ResolvedNames RecordNames(Context &ctx, CacheFill snapshot, InodeId parent,
                          std::span<const ProbedName> probed) {
  absl::StatusOr<ResolvedNames> together =
      RecordTogether(ctx, snapshot, parent, probed);
  if (together.ok()) return *std::move(together);
  ResolvedNames resolved;
  for (const ProbedName &name : probed) {
    ResolvedNames alone = RecordAlone(ctx, snapshot, parent, name);
    absl::c_copy(alone.results, std::back_inserter(resolved.results));
    resolved.stopped = std::move(alone.stopped);
    if (!resolved.stopped.ok()) break;
  }
  // Of them all, also of those before one that stopped.
  resolved.changed = !CanFill(ctx, snapshot, parent);
  return resolved;
}

// A directory opened for the probes of some of its names, and the fill's
// snapshot, taken before them.
struct OpenedToResolve {
  FileDescriptor fd;
  struct statx stx = {};
  CacheFill snapshot;
};

// EINTR if the request is interrupted and its listing has an entry: without
// one, the reply would be the listing's end.
absl::Status ListingInterrupted(Context &ctx, Request &request,
                                bool has_entry) {
  if (!has_entry) return absl::OkStatus();
  return CheckInterrupted(ctx, request,
                          InterruptionPoint("a listing's next name"));
}

// `parent`, for the probes of `names` names, of which `name` is the first.
absl::StatusOr<OpenedToResolve> OpenToResolve(Context &ctx, Request &request,
                                              InodeId parent,
                                              std::string_view name,
                                              size_t names)
    ABSL_EXCLUSIVE_LOCKS_REQUIRED(kMayWaitForDisk) {
  // (Not VLOG(1): the style check counts a VLOG as a const local.)
  LOG_IF(INFO, VLOG_IS_ON(1))
      << "resolving " << EscapeBytes(name) << " in directory " << parent
      << " (names: " << names << ")";
  // Before the fill begins, as in OpenToList: a name that goes back changes the
  // directory, so the fill would record nothing.
  RETURN_IF_ERROR(SettleNamesIn(ctx, request, parent));
  OpenedToResolve dir;
  ASSIGN_OR_RETURN(dir.fd,
                   OpenNode(ctx, request, parent, O_RDONLY | O_DIRECTORY));
  dir.snapshot = BeginFill(ctx);
  BackingCall(ctx, request, "statx");
  ASSIGN_OR_RETURN(dir.stx,
                   BackingStatx(dir.fd, "", AT_EMPTY_PATH, kDeviceMask));
  // As PopulateDirectory: its names may be asked for before it is listed.
  RETURN_IF_ERROR(RefuseIfNamesCannotBeKept(
      ctx.filesystem, dir.fd, dir.stx,
      absl::StrCat("the directory of inode ", parent)));
  return dir;
}

// ProbeToResolve for a listing's next `name`, unless it is interrupted.
absl::StatusOr<ProbedName> ProbeForListing(Context &ctx, Request &request,
                                           const OpenedToResolve &dir,
                                           InodeId parent,
                                           const std::string &name,
                                           bool has_entry)
    ABSL_EXCLUSIVE_LOCKS_REQUIRED(kMayWaitForDisk) {
  RETURN_IF_ERROR(ListingInterrupted(ctx, request, has_entry));
  // Model: RDPartFrom resolving a name.
  ctx.events->ListResolves(ctx, parent, name);
  return ProbeToResolve(ctx, request, dir.fd, dir.stx, parent, name);
}

}  // namespace

absl::StatusOr<LookupResult> ResolveName(Context &ctx, Request &request,
                                         InodeId parent,
                                         std::string_view name) {
  ASSIGN_OR_RETURN(OpenedToResolve dir,
                   OpenToResolve(ctx, request, parent, name, 1));
  ASSIGN_OR_RETURN(ProbedName probed,
                   ProbeToResolve(ctx, request, dir.fd, dir.stx, parent, name));
  ResolvedNames resolved = RecordAlone(ctx, dir.snapshot, parent, probed);
  RETURN_IF_ERROR(resolved.stopped);
  LOG_IF(INFO, resolved.changed && VLOG_IS_ON(1))
      << "directory " << parent << ": not caching " << EscapeBytes(name)
      << ", read concurrently with a mutation of it";
  return resolved.results.front();
}

absl::StatusOr<ResolvedNames> ResolveNames(Context &ctx, Request &request,
                                           InodeId parent,
                                           std::span<const std::string> names,
                                           bool has_entry) {
  // Before the directory is opened, and again before each name's probe.
  absl::Status interrupted = ListingInterrupted(ctx, request, has_entry);
  if (!interrupted.ok()) return ResolvedNames{.stopped = interrupted};
  ASSIGN_OR_RETURN(
      OpenedToResolve dir,
      OpenToResolve(ctx, request, parent, names.front(), names.size()));
  std::vector<ProbedName> found;
  absl::Status stopped = absl::OkStatus();
  for (const std::string &name : names) {
    absl::StatusOr<ProbedName> probed =
        ProbeForListing(ctx, request, dir, parent, name, has_entry);
    if (!probed.ok()) {
      stopped = std::move(probed).status();
      break;
    }
    has_entry |= probed->child.has_value() || probed->refused.has_value();
    found.push_back(*std::move(probed));
  }
  if (found.empty()) return ResolvedNames{.stopped = std::move(stopped)};
  ResolvedNames resolved = RecordNames(ctx, dir.snapshot, parent, found);
  resolved.stopped.Update(stopped);
  return resolved;
}

bool IsReadFailure(const absl::Status &status) {
  return !status.ok() && !ProducedByDcfs(status) &&
         CarriedErrno(status) != EINTR;
}

namespace {

// The next getdents64 of `dir` into `reading`, and its names into `names`, in
// order. Whether there may be more: not after an error, which `reading` has.
bool ReadMoreNames(Context &ctx, Request &request, const DirectoryToList &dir,
                   std::span<uint64_t> buf, DirectoryReading &reading,
                   std::vector<std::string> &names)
    ABSL_EXCLUSIVE_LOCKS_REQUIRED(kMayWaitForDisk) {
  BackingCall(ctx, request, "getdents64");
  absl::StatusOr<ssize_t> got =
      BackingGetdents64(dir.fd(), buf.data(), buf.size_bytes());
  NoteIfRootIsRefused(ctx, got.status());
  if (!got.ok()) {
    reading.end = std::move(got).status();
    return false;
  }
  reading.end = ForEveryDirent(
      SpanOf(reinterpret_cast<const char *>(buf.data()),
             static_cast<size_t>(*got)),
      [&](const Dirent &dirent) {
        if (dirent.name == "..") reading.dot_dot = dirent.ino;
        if (dirent.name == "." || dirent.name == "..") return;
        names.emplace_back(dirent.name);
        reading.names[dirent.name] = {.name = std::string(dirent.name),
                                      .ino = dirent.ino,
                                      .type = ModeOfDirentType(dirent.type),
                                      .next = dirent.next};
      });
  return reading.end.ok() && *got > 0;
}

// The names of `dir` that a listing from `cursor` on passes over with
// `reading`, there or unknown, by the cursors of their rows: those that it
// lacks, with a name that it has behind them.
absl::StatusOr<absl::btree_map<int64_t, std::string>> NamesPassedOver(
    Context &ctx, InodeId dir, int64_t cursor,
    const DirectoryReading &reading) {
  absl::btree_map<int64_t, std::string> names;
  RETURN_IF_ERROR(ListDir(ctx, dir, cursor,
                          [&](std::string_view name, InodeId /*child*/,
                              int64_t row) -> absl::StatusOr<bool> {
                            names.emplace(row, name);
                            return true;
                          }));
  ASSIGN_OR_RETURN(
      std::vector<UnknownRow> unknown,
      ListUnknownRows(ctx, dir, cursor, std::numeric_limits<int64_t>::max()));
  for (UnknownRow &row : unknown) {
    names.emplace(row.cursor, std::move(row.name));
  }
  auto read = [&](const auto &row) {
    return reading.names.contains(row.second);
  };
  names.erase(std::find_if(names.rbegin(), names.rend(), read).base(),
              names.end());
  absl::erase_if(names, read);
  return names;
}

}  // namespace

absl::StatusOr<DirectoryReading> ReadNamesAlone(Context &ctx, Request &request,
                                                InodeId dir, int64_t cursor) {
  DirectoryReading reading;
  ctx.events->NamesReadAlone(ctx, dir);
  absl::StatusOr<DirectoryToList> opened = OpenToList(ctx, request, dir);
  if (!opened.ok()) {
    if (!IsReadFailure(opened.status()) || !GetAttr(ctx, dir).ok()) {
      return std::move(opened).status();
    }
    reading.end = std::move(opened).status();
    return reading;
  }
  absl::FixedArray<uint64_t> buf(kDirentBufferBytes / sizeof(uint64_t));
  std::vector<std::string> names;
  // To its end, interrupted or not: an open directory asks for it once.
  while (ReadMoreNames(ctx, request, *opened, std::span<uint64_t>(buf), reading,
                       names)) {
  }
  // A network file system's own: no answer about the directory.
  if (CarriedErrno(reading.end) == EINTR) return reading.end;
  RETURN_IF_ERROR(ctx.db.Transaction([&]() -> absl::Status {
    for (const std::string &name : names) {
      RETURN_IF_ERROR(EnsureDentry(ctx, dir, name));
    }
    if (reading.end.ok()) return absl::OkStatus();
    // In their order, which a listing after this one has too.
    ASSIGN_OR_RETURN(auto passed_over,
                     NamesPassedOver(ctx, dir, cursor, reading));
    for (const auto &[row, name] : passed_over) {
      RETURN_IF_ERROR(MoveDentryToTheEnd(ctx, dir, name));
    }
    return absl::OkStatus();
  }));
  return reading;
}

absl::StatusOr<NewChild> RecordNewChild(Context &ctx, Request &request,
                                        const Mutation &mutation,
                                        InodeId parent,
                                        const FileDescriptor &parent_fd,
                                        std::string_view name,
                                        bool open_for_write, bool *probed) {
  DirtyNeeds needs =
      open_for_write ? DirtyNeeds::kWritten : DirtyNeeds::kCreated;
  const CacheFill snapshot = BeginFill(ctx);
  // Phase A: I/O -- probe the object just created, exactly like ProbeChild
  // does for an existing directory entry, minus the boundary check (a
  // subvolume cannot be what an ordinary create made).
  BackingCall(ctx, request, "openat, statx");
  absl::StatusOr<FileDescriptor> child_fd =
      BackingOpenat(parent_fd, name, O_PATH | O_NOFOLLOW);
  if (!child_fd.ok()) {
    if (ErrnoOf(child_fd.status()) == ENOENT) {
      // Model: CreateProbe finding nothing.
      ctx.events->NewChildProbed(ctx, parent, name,
                                 {.kind = NameProbe::Kind::kAbsent});
    }
    return child_fd.status();
  }
  ASSIGN_OR_RETURN(struct statx stx, StatFd(ctx, request, *child_fd));
  // The statx saw the object: from here on a failure is one to record an
  // object that exists (step 11.5b).
  if (probed != nullptr) *probed = true;
  // Model: CreateProbe (the read; the identity cannot change after it).
  ctx.events->NewChildProbed(ctx, parent, name, ProbeOf(stx));
  BackingCall(ctx, request, "ProbeObject");
  ASSIGN_OR_RETURN(ChildRecord record, ProbeObject(ctx, *child_fd, name, stx));
  // Done with the probe's descriptor: closed before the parent's statx, as
  // it was before row F1513 (the order test/qemu's syscall_traces goldens
  // pin). Its close fails only for a descriptor that is not open.
  RETURN_IF_ERROR(child_fd->Close());
  // The create changed `parent` too (mtime and ctime; nlink for a new
  // subdirectory): its statx, through `parent_fd`, with the mutation in
  // flight (the model's C_dstat). A failed one leaves its attributes
  // unknown, as phase 1 left them.
  absl::StatusOr<struct statx> parent_stx =
      ReadPhase3Attrs(ctx, request, parent, parent_fd);
  LogPhase3Failure("create", parent_stx.status());

  // Phase B: one transaction, no syscalls: the create's phase 3 (row
  // F1513). Its failure records nothing (the model's CRecFailed).
  NewChild result;
  bool created = false;
  AnswerMark mountpoint_mark = ctx.MarkMountpointRow(record.stx.stx_ino);
  RETURN_IF_ERROR(ctx.db.Transaction([&]() -> absl::Status {
    bool below = ctx.mountpoints.Below(parent);
    ASSIGN_OR_RETURN(UpsertResult row,
                     UpsertInode(ctx, snapshot, record.handle, record.stx,
                                 record.backing_gen, record.on_disk,
                                 below ? Born::kHereBelow : Born::kHere));
    created = row.created;
    RETURN_IF_ERROR(NoteNamedInLateDirectory(ctx, parent, row.id));
    // The new object is a fill (another request may already have reached
    // it, e.g. by listing `parent`); its dentry in `parent` is this
    // mutation's own phase-3 write.
    const bool child_ok = CanFill(ctx, snapshot, row.id);
    if (S_ISDIR(record.stx.stx_mode)) {
      RETURN_IF_ERROR(EnsureDirectory(ctx, row.id));
    }
    if (S_ISDIR(record.stx.stx_mode) && child_ok && !below) {
      // Unlike EnsureDirectory's usual caller (PopulateDirectory,
      // discovering a pre-existing, not-yet-listed subdirectory), a
      // directory RecordNewChild is recording was *just* created by this
      // same op: nothing has had a chance to put anything in it yet, so it
      // is already known to have zero children -- no separate populate is
      // needed before a listing of it can be served from the cache.
      RETURN_IF_ERROR(MarkDirComplete(ctx, row.id, true));
    }
    if (mutation.Owns(parent)) {
      RETURN_IF_ERROR(LinkDentry(ctx, parent, name, row.id));
      RETURN_IF_ERROR(RecordNamed(ctx, snapshot, row.id, record.stx));
    }
    if (child_ok) {
      if (record.symlink_target.has_value()) {
        RETURN_IF_ERROR(SetSymlink(ctx, row.id, *record.symlink_target));
      }
    }
    RETURN_IF_ERROR(RecordXattrs(ctx, snapshot, row.id, record));
    // The new row is dirty too: if a power loss keeps this transaction but
    // the backing filesystem loses the create, recovery must not serve its
    // attributes. (Its parent was made durably dirty by the caller's phase
    // 1; this insert cannot outlive the row, being in the same
    // transaction.)
    // Its data may grow it once it is open for writing; else its directory's
    // durability covers its create (schema.sql's dirty.needs).
    const InodeId new_id[] = {row.id};
    RETURN_IF_ERROR(MarkDirty(ctx, new_id, needs));
    if (open_for_write || !child_ok ||
        MayStoreUnseen(ctx, row.id, record.stx.stx_mode)) {
      RETURN_IF_ERROR(MarkAttrsUnknown(ctx, row.id));
    }
    result =
        NewChild{.id = row.id, .fuse_gen = row.fuse_gen, .stx = record.stx};
    // The child's records above are the create's own: without them it
    // cannot name the object, so their failure fails phase 3 (EEXIST, step
    // 11.4). The parent's attributes are a step that may fail alone.
    // A failed statx (logged above) leaves the attributes unknown.
    if (parent_stx.ok()) {
      return Phase3Step(ctx, "create", [&] {
        return RecordPhase3Attrs(ctx, mutation, parent, *parent_stx);
      });
    }
    return absl::OkStatus();
  }));
  // Born dirty (step 23.11, rule 1; the model's BornHere): a row this
  // transaction inserted is durably dirty, although the commit was not
  // synced. The row and its mark are one commit, which a later commit
  // (BeginWriting's) cannot outlive, the WAL being ordered: in every state
  // of the database that has the row, it has the mark too, until a sync
  // point clears it, and a sync point empties ctx.dirty.durable. So the
  // writable open of a create needs no WAL fsync of its own (BeginMutation's
  // fast path). Only a row inserted here: one that a fill inserted first
  // (another request reached the object between the syscall and this
  // transaction, e.g. by a lookup) may have had its mark cleared by a sync
  // point since, and a mark this transaction writes again is not durable
  // until a later synced commit (formal/known_bugs/borndirty_not_born_here).
  if (created) ctx.dirty.durable.insert_or_assign(result.id, needs);
  return result;
}

namespace {

// What the making of a file needs beside what `caller` holds: CAP_FSETID, if
// dcfs does not know its groups. The kernel has taken setgid from the mode
// where they do not allow it (fs/namei.c:vfs_prepare_mode, Linux v6.18); the
// backing filesystem, which would from each, has nothing left to take.
// Pinned: FuseRequestFactsTest.SetgidIsAskedForByAMemberOfTheGroupAlone
CapabilitySet RequiredToMakeAFile(const Context &ctx,
                                  const Credentials &caller) {
  CapabilitySet required;
  if (caller.groups_unknown && !ctx.filesystem.checks_the_requester) {
    required.Add(CAP_FSETID);
  }
  return required;
}

}  // namespace

absl::Status MkdirAt(Context &ctx, Request &request, const Mutation &,
                     const Credentials &caller, const FileDescriptor &parent_fd,
                     std::string_view name, mode_t mode) {
  BackingCall(ctx, request, "mkdirat");
  return AsCaller(caller,
                  [&] { return BackingMkdirat(parent_fd, name, mode); });
}

absl::Status MknodAt(Context &ctx, Request &request, const Mutation &,
                     const Credentials &caller, const FileDescriptor &parent_fd,
                     std::string_view name, mode_t mode, dev_t rdev) {
  BackingCall(ctx, request, "mknodat");
  return AsCallerRaising(
      caller, RequiredToMakeAFile(ctx, caller), RootCapabilities::kTheDaemons,
      [&] { return BackingMknodat(parent_fd, name, mode, rdev); });
}

absl::Status SymlinkAt(Context &ctx, Request &request, const Mutation &,
                       const Credentials &caller,
                       const FileDescriptor &parent_fd, std::string_view name,
                       std::string_view target) {
  BackingCall(ctx, request, "symlinkat");
  return AsCaller(caller,
                  [&] { return BackingSymlinkat(target, parent_fd, name); });
}

absl::StatusOr<FileDescriptor> CreateAt(Context &ctx, Request &request,
                                        const Mutation &,
                                        const Credentials &caller,
                                        const FileDescriptor &parent_fd,
                                        std::string_view name, int flags,
                                        mode_t mode) {
  int how = O_EXCL;
  bool may_find_another = false;
  if (!ctx.filesystem.exclusive_create_keeps_times) {
    may_find_another = (flags & O_EXCL) == 0;
    how = may_find_another ? O_NOFOLLOW | O_NONBLOCK : O_DIRECT;
    // The client refuses O_DIRECT beside O_APPEND, which it may do only where
    // the program has asked for both.
    if (!may_find_another && (flags & O_DIRECT) == 0) flags &= ~O_APPEND;
  }
  BackingCall(ctx, request, "openat O_CREAT");
  absl::StatusOr<FileDescriptor> made = AsCallerRaising(
      caller, RequiredToMakeAFile(ctx, caller), RootCapabilities::kTheDaemons,
      [&] {
        return BackingOpenat(parent_fd, name, flags | O_CREAT | how, mode);
      });
  if (!may_find_another) return made;
  // The open of what is no regular file succeeds (a FIFO), or fails in many
  // ways: EISDIR, ELOOP, ENXIO, and EIO where the server says that it is none.
  BackingCall(ctx, request, "fstatat");
  absl::StatusOr<struct stat> there =
      made.ok() ? BackingFstat(*made)
                : BackingFstatat(parent_fd, name, AT_SYMLINK_NOFOLLOW);
  if (there.ok() && !S_ISREG(there->st_mode)) {
    return ErrnoToStatus(EEXIST, "What is at the name to create is no file");
  }
  return made;
}

absl::StatusOr<FileDescriptor> OpenFileAt(
    Context &ctx, Request &request, const Mutation &, const Credentials &caller,
    const FileDescriptor &parent_fd, std::string_view name, int flags,
    bool kill_suidgid) ABSL_EXCLUSIVE_LOCKS_REQUIRED(kMayWaitForDisk) {
  Credentials as = caller;
  // The kernel saw it lack the capability, whatever /proc shows.
  if (kill_suidgid) as.capabilities.Remove(CAP_FSETID);
  BackingCall(ctx, request, "openat, statx");
  return AsCallerRaising(
      as, CapabilitySet(),
      kill_suidgid ? RootCapabilities::kTheDaemonsButCapFsetid
                   : RootCapabilities::kTheDaemons,
      [&]() ABSL_EXCLUSIVE_LOCKS_REQUIRED(
          kMayWaitForDisk) -> absl::StatusOr<FileDescriptor> {
        ASSIGN_OR_RETURN(FileDescriptor there,
                         BackingOpenat(parent_fd, name, O_PATH | O_NOFOLLOW));
        ASSIGN_OR_RETURN(
            struct statx stx,
            BackingStatx(there, "", AT_EMPTY_PATH, STATX_TYPE | STATX_UID));
        if (!S_ISREG(stx.stx_mode)) {
          return ErrnoToStatus(EEXIST,
                               "The name to create is not a regular file");
        }
        if ((flags & O_TRUNC) != 0 && stx.stx_uid != caller.uid) {
          ASSIGN_OR_RETURN(struct statx parent,
                           BackingStatx(parent_fd, "", AT_EMPTY_PATH,
                                        STATX_MODE | STATX_UID));
          if ((parent.stx_mode & S_ISVTX) != 0 &&
              stx.stx_uid != parent.stx_uid) {
            return ErrnoToStatus(EEXIST, "The name to create may be protected");
          }
        }
        return ReopenFd(there, flags & ~(O_CREAT | O_NOFOLLOW));
      });
}

absl::StatusOr<FileDescriptor> TmpfileAt(Context &ctx, Request &request,
                                         const Credentials &caller,
                                         const FileDescriptor &parent_fd,
                                         int flags, mode_t mode) {
  BackingCall(ctx, request, "openat O_TMPFILE");
  return AsCallerRaising(caller, RequiredToMakeAFile(ctx, caller),
                         RootCapabilities::kTheDaemons, [&] {
                           return BackingOpenat(
                               parent_fd, ".",
                               O_TMPFILE | O_RDWR | (flags & O_EXCL), mode);
                         });
}

absl::StatusOr<NewChild> RecordTmpfile(Context &ctx, Request &request,
                                       const FileDescriptor &fd) {
  const CacheFill snapshot = BeginFill(ctx);
  BackingCall(ctx, request, "statx");
  ASSIGN_OR_RETURN(struct statx stx, StatFd(ctx, request, fd));
  BackingCall(ctx, request, "ProbeObject");
  ASSIGN_OR_RETURN(ChildRecord record, ProbeObject(ctx, fd, "", stx));
  NewChild result;
  AnswerMark mountpoint_mark = ctx.MarkMountpointRow(record.stx.stx_ino);
  RETURN_IF_ERROR(ctx.db.Transaction([&]() -> absl::Status {
    ASSIGN_OR_RETURN(UpsertResult row,
                     UpsertInode(ctx, snapshot, record.handle, record.stx,
                                 record.backing_gen, record.on_disk));
    RETURN_IF_ERROR(RecordXattrs(ctx, snapshot, row.id, record));
    // Dirty as a created row is (RecordNewChild): a power loss that keeps
    // this transaction and loses the file must not serve its attributes.
    const InodeId ids[] = {row.id};
    RETURN_IF_ERROR(MarkDirty(ctx, ids, DirtyNeeds::kWritten));
    RETURN_IF_ERROR(MarkAttrsUnknown(ctx, row.id));
    result =
        NewChild{.id = row.id, .fuse_gen = row.fuse_gen, .stx = record.stx};
    return absl::OkStatus();
  }));
  return result;
}

absl::Status LinkFd(Context &ctx, Request &request, const Mutation &,
                    const Credentials &caller, const FileDescriptor &fd,
                    InodeId newparent, std::string_view newname) {
  ASSIGN_OR_RETURN(FileDescriptor newparent_fd,
                   OpenNode(ctx, request, newparent, O_RDONLY | O_DIRECTORY));
  CapabilitySet judged;
  judged.Add(CAP_DAC_OVERRIDE);
  judged.Add(CAP_DAC_READ_SEARCH);
  judged.Add(CAP_FOWNER);
  BackingCall(ctx, request, "linkat");
  return AsCallerRaising(caller, judged, RootCapabilities::kTheDaemons, [&] {
    return BackingLinkat(fd, "", newparent_fd, newname, AT_EMPTY_PATH);
  });
}

absl::Status LinkAt(Context &ctx, Request &request, const Mutation &mutation,
                    const Credentials &caller, InodeId src, InodeId newparent,
                    std::string_view newname) {
  ASSIGN_OR_RETURN(FileDescriptor src_fd,
                   OpenNode(ctx, request, src, O_PATH | O_NOFOLLOW));
  return LinkFd(ctx, request, mutation, caller, src_fd, newparent, newname);
}

absl::StatusOr<struct statx> RecordRelinked(
    Context &ctx, Request &request, const Mutation &mutation,
    const AnswerMark &mark, InodeId id, uint32_t fuse_gen,
    const FileDescriptor &fd, InodeId newparent, std::string_view newname) {
  CacheFill snapshot = BeginFill(ctx);
  BackingCall(ctx, request, "statx");
  ASSIGN_OR_RETURN(struct statx stx, StatFd(ctx, request, fd));
  BackingCall(ctx, request, "ProbeObject");
  ASSIGN_OR_RETURN(ChildRecord record, ProbeObject(ctx, fd, "", stx));
  // The link changed `newparent` too: its statx, with the mutation in
  // flight (the model's C_dstat of a linkcreate). A failed one leaves its
  // attributes unknown.
  absl::StatusOr<struct statx> parent_stx =
      ReadPhase3Attrs(ctx, request, newparent);
  LogPhase3Failure("Link", parent_stx.status());
  RETURN_IF_ERROR(ctx.db.Transaction([&]() -> absl::Status {
    // The kernel holds the nodeid (the LINK names it): a written hold.
    RETURN_IF_ERROR(ReinstateInode(ctx, mark, id, fuse_gen, record.handle,
                                   record.stx, record.backing_gen,
                                   ReinstatedHold::kWritten));
    // (ReinstateInode marks the row dirty, as a created row is:
    // RecordNewChild; a power loss that keeps this transaction and loses
    // the link must not serve the row.)
    RETURN_IF_ERROR(RecordXattrs(ctx, snapshot, id, record));
    if (mutation.Owns(newparent)) {
      RETURN_IF_ERROR(Phase3Step(ctx, "Link", [&] {
        return LinkDentry(ctx, newparent, newname, id);
      }));
    }
    // A failed statx (logged above) leaves the attributes unknown.
    if (parent_stx.ok()) {
      return Phase3Step(ctx, "Link", [&] {
        return RecordPhase3Attrs(ctx, mutation, newparent, *parent_stx);
      });
    }
    return absl::OkStatus();
  }));
  return record.stx;
}

absl::Status RecordNamedRemoved(Context &ctx, Request &request,
                                const AnswerMark &mark, InodeId id,
                                uint32_t fuse_gen, const FileDescriptor &fd,
                                ReinstatedHold hold) {
  CacheFill snapshot = BeginFill(ctx);
  BackingCall(ctx, request, "statx");
  ASSIGN_OR_RETURN(struct statx stx, StatFd(ctx, request, fd));
  BackingCall(ctx, request, "ProbeObject");
  ASSIGN_OR_RETURN(ChildRecord record, ProbeObject(ctx, fd, "", stx));
  return ctx.db.Transaction([&]() -> absl::Status {
    RETURN_IF_ERROR(ReinstateInode(ctx, mark, id, fuse_gen, record.handle,
                                   record.stx, record.backing_gen, hold));
    // (Dirty as RecordRelinked's row: ReinstateInode.)
    return RecordXattrs(ctx, snapshot, id, record);
  });
}

absl::StatusOr<struct statx> RecordNewLink(Context &ctx, Request &request,
                                           const Mutation &mutation,
                                           InodeId src, InodeId newparent,
                                           std::string_view newname) {
  // Both reads first, with the mutation in flight: `src` (its nlink and
  // ctime changed), then `newparent` (the model's C_dstat). The source's
  // statx is the reply's, so its failure is returned; the parent's leaves
  // its attributes unknown.
  ASSIGN_OR_RETURN(struct statx stx, ReadPhase3Attrs(ctx, request, src));
  absl::StatusOr<struct statx> parent_stx =
      ReadPhase3Attrs(ctx, request, newparent);
  LogPhase3Failure("Link", parent_stx.status());
  RETURN_IF_ERROR(ctx.db.Transaction([&]() -> absl::Status {
    if (mutation.Owns(newparent)) {
      RETURN_IF_ERROR(Phase3Step(ctx, "Link", [&] {
        return LinkDentry(ctx, newparent, newname, src);
      }));
    }
    RETURN_IF_ERROR(Phase3Step(ctx, "Link", [&] {
      return RecordPhase3Attrs(ctx, mutation, src, stx);
    }));
    // A failed statx (logged above) leaves the attributes unknown.
    if (parent_stx.ok()) {
      return Phase3Step(ctx, "Link", [&] {
        return RecordPhase3Attrs(ctx, mutation, newparent, *parent_stx);
      });
    }
    return absl::OkStatus();
  }));
  return stx;
}

absl::Status UnlinkAt(Context &ctx, Request &request, const Mutation &,
                      const Credentials &caller, InodeId parent,
                      std::string_view name, int flags) {
  ASSIGN_OR_RETURN(FileDescriptor parent_fd,
                   OpenNode(ctx, request, parent, O_RDONLY | O_DIRECTORY));
  BackingCall(ctx, request, "unlinkat");
  return AsCaller(caller,
                  [&] { return BackingUnlinkat(parent_fd, name, flags); });
}

namespace {

// The handle of what `name` in `dir_fd` holds, or nullopt.
absl::StatusOr<std::optional<FileHandle>> HeldBy(Context &ctx, Request &request,
                                                 const FileDescriptor &dir_fd,
                                                 std::string_view name)
    ABSL_EXCLUSIVE_LOCKS_REQUIRED(kMayWaitForDisk) {
  BackingCall(ctx, request, "openat, FileHandle::FromFd");
  absl::StatusOr<FileDescriptor> fd =
      BackingOpenat(dir_fd, name, O_PATH | O_NOFOLLOW);
  if (ErrnoOf(fd.status()) == ENOENT) return std::nullopt;
  RETURN_IF_ERROR(fd.status());
  return FileHandle::FromFd(*fd);
}

// What `name` in `dir` holds on the server now, whatever its client remembers.
absl::StatusOr<std::optional<FileHandle>> HeldOnServer(Context &ctx,
                                                       Request &request,
                                                       InodeId dir,
                                                       std::string_view name)
    ABSL_EXCLUSIVE_LOCKS_REQUIRED(kMayWaitForDisk) {
  ASSIGN_OR_RETURN(FileDescriptor dir_fd,
                   OpenNode(ctx, request, dir, O_RDONLY | O_DIRECTORY));
  RETURN_IF_ERROR(AskForNamesAgain(ctx, request, dir_fd));
  return HeldBy(ctx, request, dir_fd, name);
}

}  // namespace

absl::StatusOr<bool> ServerHasName(Context &ctx, Request &request, InodeId dir,
                                   std::string_view name) {
  ASSIGN_OR_RETURN(std::optional<FileHandle> held,
                   HeldOnServer(ctx, request, dir, name));
  return held.has_value();
}

absl::StatusOr<bool> ServerHasAsBefore(Context &ctx, Request &request,
                                       InodeId dir, std::string_view name,
                                       const LookupResult &before) {
  // A name that dcfs took is the file's again first.
  RETURN_IF_ERROR(SettleNamesIn(ctx, request, dir));
  ASSIGN_OR_RETURN(std::optional<FileHandle> held,
                   HeldOnServer(ctx, request, dir, name));
  if (!held.has_value() || before.kind != LookupResult::Kind::kFound) {
    return !held.has_value() && before.kind == LookupResult::Kind::kNegative;
  }
  ASSIGN_OR_RETURN(AttrAndHandle row, GetAttrAndHandle(ctx, before.id));
  return held == row.handle;
}

absl::Status UnlessDone(Context &ctx, Request &request, InodeId parent,
                        std::string_view name, absl::Status answered) {
  if (answered.ok() || !ctx.hidden_files.has_value()) return answered;
  absl::StatusOr<bool> there = ServerHasName(ctx, request, parent, name);
  LogIfFailed(there, "whether a removal that failed was done");
  return there.value_or(true) ? answered : absl::OkStatus();
}

namespace {

// Keeps the modification time of the directory `dir` before dcfs changes it by
// itself (rule 7), unless one is kept: whether it did. `before` is its row from
// before phase 1 of that.
absl::StatusOr<bool> KeepTime(Context &ctx, Request &request,
                              HiddenFiles &hidden_files, InodeId dir,
                              const CachedAttr &before,
                              const FileDescriptor &dir_fd)
    ABSL_EXCLUSIVE_LOCKS_REQUIRED(kMayWaitForDisk) {
  if (hidden_files.KeptTime(before.backing_ino).has_value()) return false;
  std::optional<StatxTimeSet> times = before.times;
  if (!before.valid) {
    BackingCall(ctx, request, "statx");
    ASSIGN_OR_RETURN(struct statx stx,
                     BackingStatx(dir_fd, "", AT_EMPTY_PATH, kAttrMask));
    times = StatxTimes(stx);
  }
  if (!times.has_value()) return false;
  hidden_files.KeepTime(before.backing_ino, dir, times->mtime);
  return true;
}

// A hidden name for a file, from before the server is asked for it.
struct NewHiddenName {
  FileDescriptor dir_fd;
  HiddenNameFile file;
  std::string name;
  // Whether the directory's time is kept for this name alone.
  bool keeps_time = false;
};

// `hidden` was not made in `parent`, whose times nothing moved then.
void WasNotMade(HiddenFiles &hidden_files, InodeId parent,
                const NewHiddenName &hidden) {
  hidden_files.Remove(hidden.file.ino,
                      {.directory = parent, .name = hidden.name});
  if (hidden.keeps_time) hidden_files.DropTime(parent);
}

// Notes for a later run that directory `dir`, open as `dir_fd`, will have a
// hidden name of a file, which has another name if `linked`: its handle.
// nullopt if that cannot be done and the file has: its count would then stay
// one too high after a power loss.
absl::StatusOr<std::optional<FileHandle>> NoteHiddenNameIn(
    Context &ctx, Request &request, HiddenFiles &hidden_files, InodeId dir,
    const FileDescriptor &dir_fd, bool linked)
    ABSL_EXCLUSIVE_LOCKS_REQUIRED(kMayWaitForDisk) {
  // As a later run will read it.
  BackingCall(ctx, request, "FileHandle::FromFd");
  ASSIGN_OR_RETURN(FileHandle directory, FileHandle::FromFd(dir_fd));
  absl::Status noted =
      hidden_files.Note(directory, linked ? sqlite3::Durability::kSync
                                          : sqlite3::Durability::kNormal);
  if (noted.ok()) return directory;
  LOG(WARNING) << "could not note that directory " << dir
               << " will hold a removed file, which a run after a kill may "
                  "then not find: "
               << noted;
  if (linked) return std::nullopt;
  return directory;
}

// One for `child` in `parent`, noted there. nullopt if NoteHiddenNameIn is. The
// row's count is never below the file's (schema.sql).
absl::StatusOr<std::optional<NewHiddenName>> PrepareHiddenName(
    Context &ctx, Request &request, HiddenFiles &hidden_files, InodeId parent,
    const FileLosingName &child)
    ABSL_EXCLUSIVE_LOCKS_REQUIRED(kMayWaitForDisk) {
  ASSIGN_OR_RETURN(AttrAndHandle row, GetAttrAndHandle(ctx, child.id));
  ASSIGN_OR_RETURN(FileDescriptor dir_fd,
                   OpenNode(ctx, request, parent, O_RDONLY | O_DIRECTORY));
  ASSIGN_OR_RETURN(std::optional<FileHandle> directory,
                   NoteHiddenNameIn(ctx, request, hidden_files, parent, dir_fd,
                                    row.attr.st.st_nlink > 1));
  if (!directory.has_value()) return std::nullopt;
  ASSIGN_OR_RETURN(bool keeps_time, KeepTime(ctx, request, hidden_files, parent,
                                             child.directory, dir_fd));
  HiddenNameFile file = {.ino = row.attr.backing_ino,
                         .handle = std::move(row.handle),
                         .directory = *std::move(directory)};
  std::string name = hidden_files.Make(file, child.id, parent,
                                       absl::Uniform<uint64_t>(ctx.rng));
  return NewHiddenName{.dir_fd = std::move(dir_fd),
                       .file = std::move(file),
                       .name = std::move(name),
                       .keeps_time = keeps_time};
}

// Whether the file of `name` in `parent` has the hidden name `hidden` after
// `asked`, the answer to the call that was to give it. The server may have done
// that call though it says no: it started again, say, and the client sent the
// call twice. An error if it cannot be asked, or has neither name: the hidden
// one then stays known.
absl::StatusOr<bool> IsHidden(Context &ctx, Request &request,
                              HiddenFiles &hidden_files, InodeId parent,
                              std::string_view name,
                              const NewHiddenName &hidden,
                              const absl::Status &asked)
    ABSL_EXCLUSIVE_LOCKS_REQUIRED(kMayWaitForDisk) {
  if (asked.ok()) return true;
  NameInDirectory hidden_name = {.directory = parent, .name = hidden.name};
  hidden_files.Doubt(hidden.file.ino, hidden_name);
  RETURN_IF_ERROR(AskForNamesAgain(ctx, request, hidden.dir_fd));
  ASSIGN_OR_RETURN(std::optional<FileHandle> there,
                   HeldBy(ctx, request, hidden.dir_fd, hidden.name));
  if (there == hidden.file.handle) {
    hidden_files.EndDoubt(hidden.file.ino, hidden_name);
    return true;
  }
  ASSIGN_OR_RETURN(there, HeldBy(ctx, request, hidden.dir_fd, name));
  if (there != hidden.file.handle) return asked;
  WasNotMade(hidden_files, parent, hidden);
  return false;
}

// Renames `name` to `hidden`, as `caller`: IsHidden of that.
absl::StatusOr<bool> RenameToHidden(Context &ctx, Request &request,
                                    const Mutation &, HiddenFiles &hidden_files,
                                    const Credentials &caller, InodeId parent,
                                    std::string_view name,
                                    const NewHiddenName &hidden)
    ABSL_EXCLUSIVE_LOCKS_REQUIRED(kMayWaitForDisk) {
  BackingCall(ctx, request, "renameat2");
  absl::Status renamed = AsCaller(caller, [&] {
    return BackingRenameat2(hidden.dir_fd, name, hidden.dir_fd, hidden.name, 0);
  });
  return IsHidden(ctx, request, hidden_files, parent, name, hidden, renamed);
}

// Gives the file `child` of `name` in `parent` a hidden name beside it, as dcfs
// itself: the caller, who may replace the name, may not be let link the file
// (proc(5), protected_hardlinks). nullopt if that is refused: the file goes
// without.
absl::StatusOr<std::optional<NewHiddenName>> LinkToHidden(
    Context &ctx, Request &request, const Mutation &, HiddenFiles &hidden_files,
    InodeId parent, std::string_view name, const FileLosingName &child)
    ABSL_EXCLUSIVE_LOCKS_REQUIRED(kMayWaitForDisk) {
  ASSIGN_OR_RETURN(
      std::optional<NewHiddenName> hidden,
      PrepareHiddenName(ctx, request, hidden_files, parent, child));
  if (!hidden.has_value()) return std::nullopt;
  BackingCall(ctx, request, "linkat");
  absl::Status linked =
      BackingLinkat(hidden->dir_fd, name, hidden->dir_fd, hidden->name, 0);
  ASSIGN_OR_RETURN(bool is_hidden, IsHidden(ctx, request, hidden_files, parent,
                                            name, *hidden, linked));
  if (!is_hidden) return std::nullopt;
  return hidden;
}

// After a rename over `name` in `parent`, whose file had got the hidden name
// `hidden`, failed as `renamed` says: OK if the server had done it all the
// same. Else the file has its name, and loses the hidden one.
absl::Status AfterRefusedRename(Context &ctx, Request &request,
                                const Mutation &mutation,
                                HiddenFiles &hidden_files, InodeId parent,
                                std::string_view name,
                                const NewHiddenName &hidden,
                                absl::Status renamed)
    ABSL_EXCLUSIVE_LOCKS_REQUIRED(kMayWaitForDisk) {
  RETURN_IF_ERROR(AskForNamesAgain(ctx, request, hidden.dir_fd));
  ASSIGN_OR_RETURN(std::optional<FileHandle> there,
                   HeldBy(ctx, request, hidden.dir_fd, name));
  if (there.has_value() && there != hidden.file.handle) return absl::OkStatus();
  // Nothing has the name: not by this rename, which leaves it one file's or the
  // other's.
  if (!there.has_value()) return renamed;
  NameInDirectory hidden_name = {.directory = parent, .name = hidden.name};
  if (absl::Status removed = RemoveHiddenAt(
          ctx, request, mutation, hidden_files, hidden.file.ino, hidden_name);
      !removed.ok()) {
    LOG(WARNING)
        << "could not remove a hidden name that a refused rename made: "
        << removed;
    hidden_files.Wait(hidden.file.ino, hidden_name);
  }
  return renamed;
}

// The name that was taken is a file's again, for good.
void GiveBack(HiddenFiles &hidden_files)
    ABSL_EXCLUSIVE_LOCKS_REQUIRED(kMayWaitForDisk) {
  if (absl::Status given = hidden_files.GiveBack(); !given.ok()) {
    LOG(WARNING) << "could not note that a file need not get its name back: "
                 << given;
  }
}

// Takes `name` in `parent` from the file `child` for the moment before another
// gets it, noted for a run after a kill. False if that cannot be done and it
// has the name still.
absl::StatusOr<bool> TakeName(Context &ctx, Request &request,
                              const Mutation &mutation,
                              HiddenFiles &hidden_files,
                              const Credentials &caller, InodeId parent,
                              std::string_view name,
                              const FileLosingName &child)
    ABSL_EXCLUSIVE_LOCKS_REQUIRED(kMayWaitForDisk) {
  ASSIGN_OR_RETURN(
      std::optional<NewHiddenName> hidden,
      PrepareHiddenName(ctx, request, hidden_files, parent, child));
  if (!hidden.has_value()) return false;
  HiddenFiles::Unreturned unreturned = {
      .name = {.directory = parent, .name = std::string(name)},
      .hidden_name = hidden->name,
      .ino = hidden->file.ino};
  if (absl::Status taken =
          hidden_files.Take(std::move(unreturned), hidden->file.directory);
      !taken.ok()) {
    LOG(WARNING) << "could not note that a file is to get its name back: "
                 << taken;
    WasNotMade(hidden_files, parent, *hidden);
    return false;
  }
  ASSIGN_OR_RETURN(bool is_hidden,
                   RenameToHidden(ctx, request, mutation, hidden_files, caller,
                                  parent, name, *hidden));
  if (!is_hidden) GiveBack(hidden_files);
  return is_hidden;
}

// After a rename over `taken` failed: whether its file has the name back. If
// not, the other file has it, as the server had done the rename all the same.
// After an error the note of it stays.
absl::StatusOr<bool> ReturnName(Context &ctx, Request &request,
                                const Mutation &, HiddenFiles &hidden_files,
                                const HiddenFiles::Unreturned &taken)
    ABSL_EXCLUSIVE_LOCKS_REQUIRED(kMayWaitForDisk) {
  hidden_files.BeginChange();
  absl::Cleanup end = [&hidden_files] { hidden_files.EndChange(); };
  InodeId parent = taken.name.directory;
  std::string_view name = taken.name.name;
  ASSIGN_OR_RETURN(FileDescriptor dir_fd,
                   OpenNode(ctx, request, parent, O_RDONLY | O_DIRECTORY));
  RETURN_IF_ERROR(AskForNamesAgain(ctx, request, dir_fd));
  ASSIGN_OR_RETURN(std::optional<FileHandle> there,
                   HeldBy(ctx, request, dir_fd, name));
  if (there.has_value()) return false;
  BackingCall(ctx, request, "renameat2");
  absl::Status renamed =
      BackingRenameat2(dir_fd, taken.hidden_name, dir_fd, name, 0);
  NameInDirectory hidden_name = {.directory = parent,
                                 .name = taken.hidden_name};
  if (!renamed.ok()) {
    hidden_files.Doubt(taken.ino, hidden_name);
    RETURN_IF_ERROR(AskForNamesAgain(ctx, request, dir_fd));
    ASSIGN_OR_RETURN(there, HeldBy(ctx, request, dir_fd, name));
    if (!there.has_value()) return renamed;
  }
  hidden_files.Remove(taken.ino, hidden_name);
  return true;
}

// What a rename over the name that was taken comes to, which answered
// `renamed`.
absl::Status AfterTakenName(Context &ctx, Request &request,
                            const Mutation &mutation, HiddenFiles &hidden_files,
                            absl::Status renamed)
    ABSL_EXCLUSIVE_LOCKS_REQUIRED(kMayWaitForDisk) {
  std::optional<HiddenFiles::Unreturned> taken = hidden_files.unreturned();
  RET_CHECK(taken.has_value());
  if (!renamed.ok()) {
    ASSIGN_OR_RETURN(bool returned,
                     ReturnName(ctx, request, mutation, hidden_files, *taken));
    if (!returned) renamed = absl::OkStatus();
  }
  GiveBack(hidden_files);
  return renamed;
}

// Opens the directory `id` and has the client ask the server again for its
// names. What is reached is not compared with the row (OpenOnce): that would
// have doubts settled, which this is for.
OpenedOnce OpenToAsk(Context &ctx, Request &request, InodeId id)
    ABSL_EXCLUSIVE_LOCKS_REQUIRED(kMayWaitForDisk) {
  OpenedOnce opened = {.row = {}, .fd = FileDescriptor()};
  if (id == kRootInode) {
    opened.fd =
        OpenRoot(ctx, request, O_RDONLY | O_DIRECTORY, /*quietly=*/true);
  } else {
    absl::StatusOr<AttrAndHandle> row = GetAttrAndHandle(ctx, id);
    if (!row.ok()) return {.row = {}, .fd = row.status()};
    BackingCall(ctx, request, "open_by_handle_at");
    opened.fd = row->handle.OpenQuietly(ctx.mounts, O_RDONLY | O_DIRECTORY);
    opened.row = *std::move(row);
  }
  if (!opened.fd.ok()) return opened;
  if (absl::Status asked = AskForNamesAgain(ctx, request, *opened.fd);
      !asked.ok()) {
    opened.fd = std::move(asked);
  }
  return opened;
}

}  // namespace

bool IsGoneOnServer(Context &ctx, Request &request, InodeId dir) {
  if (absl::IsNotFound(GetAttr(ctx, dir).status())) return true;
  absl::StatusOr<AttrAndHandle> row = GetAttrAndHandle(ctx, dir);
  auto open = [&ctx, &request](InodeId id) ABSL_EXCLUSIVE_LOCKS_REQUIRED(
                  kMayWaitForDisk) { return OpenToAsk(ctx, request, id); };
  return row.ok() &&
         GoneWithItsName(ctx, request, {.id = dir, .row = *std::move(row)},
                         DiskRef<OpenedOnce(InodeId)>(open))
             .ok();
}

namespace {

// Whether the server has the hidden name `name`. It has none in a directory
// that is gone, which a client that still has the directory in memory hears
// only when it asks for the names. An error if that cannot be told: the doubt
// stays, and is asked about again.
absl::StatusOr<bool> ServerHasHiddenName(Context &ctx, Request &request,
                                         const NameInDirectory &name)
    ABSL_EXCLUSIVE_LOCKS_REQUIRED(kMayWaitForDisk) {
  OpenedOnce dir = OpenToAsk(ctx, request, name.directory);
  absl::Status asked = dir.fd.status();
  // Both are also said of one that is there: NotFound where its row has no
  // handle.
  bool may_be_gone = ErrnoOf(asked) == ESTALE || absl::IsNotFound(asked);
  if (may_be_gone && IsGoneOnServer(ctx, request, name.directory)) return false;
  RETURN_IF_ERROR(asked);
  ASSIGN_OR_RETURN(std::optional<FileHandle> there,
                   HeldBy(ctx, request, *dir.fd, name.name));
  return there.has_value();
}

// Has the doubts about hidden names of the file `ino` settled by the server.
absl::Status SettleDoubts(Context &ctx, Request &request,
                          HiddenFiles &hidden_files, uint64_t ino)
    ABSL_EXCLUSIVE_LOCKS_REQUIRED(kMayWaitForDisk) {
  for (const NameInDirectory &name : hidden_files.DoubtedOf(ino)) {
    ASSIGN_OR_RETURN(bool there, ServerHasHiddenName(ctx, request, name));
    if (there) {
      hidden_files.EndDoubt(ino, name);
    } else {
      hidden_files.Remove(ino, name);
      NoteMutationRow(ctx);
    }
  }
  return absl::OkStatus();
}

// Gives the directory `fd`, whose attributes are `stx`, the modification time
// `modified`, that of the last change which a program made in it, and its
// attributes from then.
absl::StatusOr<struct statx> PutTimeBack(Context &ctx, Request &request,
                                         const Mutation &mutation,
                                         const FileDescriptor &fd,
                                         const struct statx &stx,
                                         absl::Time modified)
    ABSL_EXCLUSIVE_LOCKS_REQUIRED(kMayWaitForDisk) {
  struct timespec times[] = {{.tv_sec = 0, .tv_nsec = UTIME_OMIT},
                             absl::ToTimespec(modified)};
  BackingCall(ctx, request, "utimensat, statx");
  if (absl::Status put = FutimensOPath(mutation, fd, times); !put.ok()) {
    LOG(WARNING) << "could not give a directory its modification time back, "
                    "which the removal of a hidden name moved: "
                 << put;
    return stx;
  }
  return BackingStatx(fd, "", AT_EMPTY_PATH, kAttrMask);
}

}  // namespace

bool MayUnlinkPlainly(const HiddenFiles &hidden_files, InodeId parent,
                      std::string_view name, const CachedAttr &child,
                      InodeId id) {
  return child.valid && child.st.st_nlink > 1 &&
         !hidden_files.MayBeOpenBy(
             id, {.directory = parent, .name = std::string(name)});
}

absl::StatusOr<bool> HideAt(Context &ctx, Request &request,
                            const Mutation &mutation, HiddenFiles &hidden_files,
                            const Credentials &caller, InodeId parent,
                            std::string_view name, const FileLosingName &file) {
  ASSIGN_OR_RETURN(std::optional<NewHiddenName> hidden,
                   PrepareHiddenName(ctx, request, hidden_files, parent, file));
  if (!hidden.has_value()) return false;
  return RenameToHidden(ctx, request, mutation, hidden_files, caller, parent,
                        name, *hidden);
}

namespace {

// Keeps the time of the directory of `taken` before its name goes back: a read
// since it was taken may have given the directory its time back already.
absl::Status KeepTimeOfTaken(Context &ctx, Request &request,
                             HiddenFiles &hidden_files,
                             const HiddenFiles::Unreturned &taken)
    ABSL_EXCLUSIVE_LOCKS_REQUIRED(kMayWaitForDisk) {
  InodeId directory = taken.name.directory;
  ASSIGN_OR_RETURN(CachedAttr before, GetAttr(ctx, directory));
  return KeepTimeOf(ctx, request, hidden_files, directory, before);
}

}  // namespace

absl::Status SettleTakenName(Context &ctx, Request &request,
                             HiddenFiles &hidden_files) {
  std::optional<HiddenFiles::Unreturned> taken = hidden_files.unreturned();
  if (!taken.has_value()) return absl::OkStatus();
  RETURN_IF_ERROR(KeepTimeOfTaken(ctx, request, hidden_files, *taken));
  // This runs inside another request, which may be filling either: the
  // rename changes the directory and the file, so CanFill refuses both.
  InodeId directories[] = {taken->name.directory};
  ASSIGN_OR_RETURN(Mutation mutation,
                   BeginHiddenNameChange(ctx, directories, taken->ino));
  RETURN_IF_ERROR(
      ReturnName(ctx, request, mutation, hidden_files, *taken).status());
  return hidden_files.GiveBack();
}

absl::Status SettleNameTakenBefore(Context &ctx, Request &request,
                                   HiddenFiles &hidden_files) {
  std::optional<HiddenFiles::Unreturned> resumed = hidden_files.unreturned();
  RET_CHECK(resumed.has_value());
  RETURN_IF_ERROR(KeepTimeOfTaken(ctx, request, hidden_files, *resumed));
  // Only guards, unlike SettleTakenName: this runs at the start, before
  // anything is served, so no fill is under way that the rename could pass.
  InodeId directories[] = {resumed->name.directory};
  Mutation mutation = BeginGuardsOnly(ctx, directories);
  RETURN_IF_ERROR(
      ReturnName(ctx, request, mutation, hidden_files, *resumed).status());
  return hidden_files.GiveBack();
}

absl::Status SettleNamesIn(Context &ctx, Request &request, InodeId dir) {
  if (!ctx.hidden_files.has_value()) return absl::OkStatus();
  HiddenFiles &hidden_files = *ctx.hidden_files;
  const std::optional<HiddenFiles::Unreturned> &taken =
      hidden_files.unreturned();
  if (!taken.has_value() || taken->name.directory != dir) {
    return absl::OkStatus();
  }
  return SettleTakenName(ctx, request, hidden_files);
}

absl::Status ReplaceAt(Context &ctx, Request &request, const Mutation &mutation,
                       HiddenFiles &hidden_files, const Credentials &caller,
                       const RenamedNames &names, const FileLosingName &file) {
  hidden_files.BeginChange();
  absl::Cleanup end = [&hidden_files] { hidden_files.EndChange(); };
  const auto &[parent, name, newparent, newname] = names;
  bool opened_by_it = hidden_files.MayBeOpenBy(
      file.id, {.directory = newparent, .name = std::string(newname)});
  if (opened_by_it && (file.is_open || file.before.st.st_nlink > 1)) {
    ASSIGN_OR_RETURN(bool taken, TakeName(ctx, request, mutation, hidden_files,
                                          caller, newparent, newname, file));
    if (taken) {
      absl::Status renamed = RenameAt(ctx, request, mutation, caller, parent,
                                      name, newparent, newname, 0);
      return AfterTakenName(ctx, request, mutation, hidden_files,
                            std::move(renamed));
    }
  }
  std::optional<NewHiddenName> hidden;
  if (!file.before.valid || file.before.st.st_nlink <= 1) {
    ASSIGN_OR_RETURN(hidden, LinkToHidden(ctx, request, mutation, hidden_files,
                                          newparent, newname, file));
  }
  absl::Status renamed = RenameAt(ctx, request, mutation, caller, parent, name,
                                  newparent, newname, 0);
  if (!hidden.has_value()) {
    return UnlessDone(ctx, request, parent, name, std::move(renamed));
  }
  if (renamed.ok()) return renamed;
  return AfterRefusedRename(ctx, request, mutation, hidden_files, newparent,
                            newname, *hidden, std::move(renamed));
}

absl::Status KeepTimeOf(Context &ctx, Request &request,
                        HiddenFiles &hidden_files, InodeId dir,
                        const CachedAttr &before) {
  ASSIGN_OR_RETURN(FileDescriptor dir_fd,
                   OpenNode(ctx, request, dir, O_RDONLY | O_DIRECTORY));
  return KeepTime(ctx, request, hidden_files, dir, before, dir_fd).status();
}

absl::StatusOr<FileDescriptor> OpenHidden(Context &ctx, Request &request,
                                          const NameInDirectory &hidden) {
  ASSIGN_OR_RETURN(FileDescriptor dir, OpenNode(ctx, request, hidden.directory,
                                                O_PATH | O_DIRECTORY));
  BackingCall(ctx, request, "openat");
  return BackingOpenat(dir, hidden.name, O_PATH | O_NOFOLLOW);
}

namespace {

// Removes `name`, whose directory is open as `dir`. OK too if the directory is
// gone, and the name with it: the client opens one that it still has in memory
// without asking the server.
absl::Status UnlinkHiddenName(Context &ctx, Request &request, const Mutation &,
                              const FileDescriptor &dir,
                              const NameInDirectory &name)
    ABSL_EXCLUSIVE_LOCKS_REQUIRED(kMayWaitForDisk) {
  BackingCall(ctx, request, "unlinkat");
  absl::Status removed = BackingUnlinkat(dir, name.name, 0);
  // It may be the file's.
  if (ErrnoOf(removed) == ESTALE &&
      IsGoneOnServer(ctx, request, name.directory)) {
    return absl::OkStatus();
  }
  return removed;
}

}  // namespace

absl::Status RemoveHiddenAt(Context &ctx, Request &request,
                            const Mutation &mutation, HiddenFiles &hidden_files,
                            uint64_t ino, const NameInDirectory &name) {
  absl::StatusOr<FileDescriptor> dir =
      OpenNode(ctx, request, name.directory, O_RDONLY | O_DIRECTORY);
  // The name went with its directory.
  bool is_gone = ErrnoOf(dir.status()) == ESTALE && !MayBeGone(dir.status());
  if (!is_gone) RETURN_IF_ERROR(dir.status());
  absl::Status removed =
      is_gone ? absl::OkStatus()
              : UnlinkHiddenName(ctx, request, mutation, *dir, name);
  // ENOENT: an earlier try did it, or this one, which the client sent twice.
  if (!removed.ok() && ErrnoOf(removed) != ENOENT) {
    // The server may have done it all the same.
    hidden_files.Doubt(ino, name);
    return removed;
  }
  hidden_files.Remove(ino, name);
  // Their rows may be cleared from now on.
  NoteMutationRow(ctx);
  return absl::OkStatus();
}

namespace {

// Whether `status`, of a call on a directory, says that it was removed. The
// client opens one that it still has in memory without asking the server.
bool SaysRemoved(const absl::Status &status) {
  return ErrnoOf(status) == ESTALE || ErrnoOf(status) == ENOENT;
}

// The directory of `handle`, which a run before this one noted, or nullopt if
// the server has none any more.
absl::StatusOr<std::optional<InodeId>> NotedDirectoryRow(
    Context &ctx, Request &request, const FileHandle &handle)
    ABSL_EXCLUSIVE_LOCKS_REQUIRED(kMayWaitForDisk) {
  CacheFill snapshot = BeginFill(ctx);
  BackingCall(ctx, request, "open_by_handle_at");
  absl::StatusOr<FileDescriptor> fd =
      handle.OpenQuietly(ctx.mounts, O_RDONLY | O_DIRECTORY);
  if (ErrnoOf(fd.status()) == ESTALE) return std::nullopt;
  RETURN_IF_ERROR(fd.status());
  BackingCall(ctx, request, "statx");
  absl::StatusOr<struct statx> stx =
      BackingStatx(*fd, "", AT_EMPTY_PATH, STATX_NLINK);
  if (SaysRemoved(stx.status())) return std::nullopt;
  RETURN_IF_ERROR(stx.status());
  if (stx->stx_nlink == 0) return std::nullopt;
  absl::StatusOr<FoundDirectory> found = RecordDirectory(
      ctx, request, snapshot, *fd, "a directory of hidden names");
  if (SaysRemoved(found.status())) return std::nullopt;
  RETURN_IF_ERROR(found.status());
  return found->id;
}

// Has a name given back that an earlier run took from its file, and did not
// say that another has it.
absl::Status ReturnNameTakenBefore(Context &ctx, Request &request,
                                   HiddenFiles &hidden_files)
    ABSL_EXCLUSIVE_LOCKS_REQUIRED(kMayWaitForDisk) {
  ASSIGN_OR_RETURN(std::optional<TakenName> taken, hidden_files.TakenBefore());
  if (!taken.has_value()) return absl::OkStatus();
  ASSIGN_OR_RETURN(std::optional<InodeId> dir,
                   NotedDirectoryRow(ctx, request, taken->directory));
  if (!dir.has_value()) return hidden_files.GiveBack();
  // No file is known by its hidden name yet, so the number is of none.
  hidden_files.Resume({.name = {.directory = *dir, .name = taken->name},
                       .hidden_name = taken->hidden_name});
  return SettleNameTakenBefore(ctx, request, hidden_files);
}

// Every name in the directory `opened`, from the server.
absl::StatusOr<DirectoryNames> NamesNow(Context &ctx, Request &request,
                                        DirectoryToList opened)
    ABSL_EXCLUSIVE_LOCKS_REQUIRED(kMayWaitForDisk) {
  RETURN_IF_ERROR(AskForNamesAgain(ctx, request, opened.fd()));
  absl::FixedArray<uint64_t> buf(kDirentBufferBytes / sizeof(uint64_t));
  DirectoryNames names = std::move(opened).ReadFrom(/*epoch=*/0);
  for (bool more = true; more;) {
    ASSIGN_OR_RETURN(more,
                     ReadNames(ctx, request, std::span<uint64_t>(buf), names));
  }
  return names;
}

// What `names` has read.
absl::StatusOr<std::vector<ListedName>> AllOf(const DirectoryNames &names) {
  std::vector<ListedName> listed;
  RETURN_IF_ERROR(ListParts(names, 0, names.parts().size(), listed));
  return listed;
}

// Those of `names`, all that directory `dir`, open as `dir_fd`, has, that are
// hidden, known from here on.
absl::StatusOr<std::vector<HiddenFiles::HiddenName>> HiddenAmong(
    Context &ctx, Request &request, const FileDescriptor &dir_fd, InodeId dir,
    std::span<const ListedName> names)
    ABSL_EXCLUSIVE_LOCKS_REQUIRED(kMayWaitForDisk) {
  std::vector<HiddenFiles::HiddenName> hidden;
  for (const ListedName &listed : names) {
    if (!MayBeHiddenName(listed.name)) continue;
    BackingCall(ctx, request, "openat, statx");
    ASSIGN_OR_RETURN(FileDescriptor fd,
                     BackingOpenat(dir_fd, listed.name, O_PATH | O_NOFOLLOW));
    ASSIGN_OR_RETURN(bool is_hidden,
                     IsHiddenFile(ctx, dir_fd, dir, listed.name, fd));
    if (!is_hidden) continue;
    hidden.push_back(
        {.ino = listed.ino,
         .name = {.directory = dir, .name = std::string(listed.name)}});
  }
  return hidden;
}

// The hidden names in directory `dir`: none if it was removed.
absl::StatusOr<std::vector<HiddenFiles::HiddenName>> HiddenNamesIn(
    Context &ctx, Request &request, InodeId dir)
    ABSL_EXCLUSIVE_LOCKS_REQUIRED(kMayWaitForDisk) {
  ASSIGN_OR_RETURN(DirectoryToList opened, OpenToList(ctx, request, dir));
  absl::StatusOr<DirectoryNames> names =
      NamesNow(ctx, request, std::move(opened));
  if (SaysRemoved(names.status())) {
    return std::vector<HiddenFiles::HiddenName>();
  }
  RETURN_IF_ERROR(names.status());
  ASSIGN_OR_RETURN(std::vector<ListedName> listed, AllOf(*names));
  return HiddenAmong(ctx, request, names->fd(), dir, listed);
}

// Has every name in `dir` recorded, and those that the NFS client may have made
// probed. Whether `dir` is there: false if it was removed.
absl::StatusOr<bool> FindNamesOfClient(Context &ctx, Request &request,
                                       InodeId dir)
    ABSL_EXCLUSIVE_LOCKS_REQUIRED(kMayWaitForDisk) {
  Populated populated = {.waits = true};
  while (populated.waits) {
    absl::StatusOr<Populated> part = PopulateDirectory(ctx, request, dir);
    if (SaysRemoved(part.status())) return false;
    ASSIGN_OR_RETURN(populated, std::move(part));
  }
  constexpr int64_t kEvery = std::numeric_limits<int64_t>::max();
  ASSIGN_OR_RETURN(std::vector<UnknownRow> unknown,
                   ListUnknownRows(ctx, dir, 0, kEvery));
  for (const UnknownRow &row : unknown) {
    if (!MayHaveNameOfClient(ctx, row.name)) continue;
    absl::Status found = LookupOrPopulate(ctx, request, dir, row.name).status();
    // The client removed it during the probe: that says nothing of `dir`, which
    // may have another.
    if (SaysRemoved(found)) continue;
    RETURN_IF_ERROR(found);
  }
  return true;
}

// Lists the dirty directories, one of which may have a name of the NFS client's
// that an earlier run left (rules 8 and 10): so those names are known, and the
// files' link counts are not recorded, before a program is told of any.
absl::Status ListForNamesOfClient(Context &ctx, Request &request,
                                  HiddenFiles &hidden_files)
    ABSL_EXCLUSIVE_LOCKS_REQUIRED(kMayWaitForDisk) {
  constexpr DirtyStretch kAll = {.last = std::numeric_limits<InodeId>::max()};
  ASSIGN_OR_RETURN(std::vector<DirtyRow> dirty,
                   NextDirty(ctx, kAll, DirtyKind::kDirectories));
  for (const DirtyRow &row : dirty) {
    // An access time marks none that has such a name.
    if (row.reason != DirtyReason::kMutation) continue;
    hidden_files.Suspect(AnswerMark(ctx.answers, row.id), row.id, {});
    ASSIGN_OR_RETURN(bool is_there, FindNamesOfClient(ctx, request, row.id),
                     _ << "looking for the NFS client's names of removed files "
                          "in directory "
                       << row.id);
    if (!is_there) {
      hidden_files.EndSuspicion(hidden_files.MarkSuspected(ctx.answers, row.id),
                                row.id);
    }
  }
  return absl::OkStatus();
}

}  // namespace

absl::Status FindNamesOfEarlierRuns(Context &ctx, Request &request,
                                    HiddenFiles &hidden_files,
                                    std::string_view boot_id) {
  RETURN_IF_ERROR(ReturnNameTakenBefore(ctx, request, hidden_files))
      << "giving a file the name back that dcfs took from it";
  ASSIGN_OR_RETURN(std::vector<NotedDirectory> noted,
                   hidden_files.Directories());
  // Whether a run of this boot noted each.
  absl::flat_hash_map<FileHandle, bool> of_this_boot;
  for (const NotedDirectory &note : noted) {
    of_this_boot[note.directory] |= note.boot_id == boot_id;
  }
  for (const NotedDirectory &note : noted) {
    const FileHandle &handle = note.directory;
    // Noted by several runs, it is looked at once.
    auto looked = of_this_boot.extract(handle);
    if (looked.empty()) continue;
    ASSIGN_OR_RETURN(std::optional<InodeId> dir,
                     NotedDirectoryRow(ctx, request, handle),
                     _ << "looking for the hidden names of removed files");
    std::vector<HiddenFiles::HiddenName> hidden;
    if (dir.has_value()) {
      ASSIGN_OR_RETURN(hidden, HiddenNamesIn(ctx, request, *dir),
                       _ << "looking for the hidden names of removed files in "
                            "directory "
                         << *dir);
    }
    if (hidden.empty()) {
      RETURN_IF_ERROR(hidden_files.ForgetDirectory(handle));
      continue;
    }
    // Those of another boot wait as they are: no program has the files, and
    // their removal would move the directory's times by itself.
    if (!looked.mapped()) continue;
    for (const HiddenFiles::HiddenName &name : hidden) {
      hidden_files.KeepPrior(name);
    }
  }
  return hidden_files.before().on_this_boot
             ? ListForNamesOfClient(ctx, request, hidden_files)
             : absl::OkStatus();
}

absl::StatusOr<std::optional<std::vector<HiddenFiles::HiddenName>>>
OnlyHiddenNamesIn(Context &ctx, Request &request, InodeId dir) {
  ASSIGN_OR_RETURN(DirectoryToList opened, OpenToList(ctx, request, dir));
  ASSIGN_OR_RETURN(DirectoryNames names,
                   NamesNow(ctx, request, std::move(opened)));
  ASSIGN_OR_RETURN(std::vector<ListedName> listed, AllOf(names));
  ASSIGN_OR_RETURN(std::vector<HiddenFiles::HiddenName> hidden,
                   HiddenAmong(ctx, request, names.fd(), dir, listed));
  if (hidden.size() < listed.size()) return std::nullopt;
  return hidden;
}

absl::Status MoveHiddenTo(Context &ctx, Request &request, const Mutation &,
                          HiddenFiles &hidden_files,
                          const HiddenFiles::HiddenName &hidden, InodeId to) {
  const auto &[ino, from] = hidden;
  ASSIGN_OR_RETURN(
      FileDescriptor from_fd,
      OpenNode(ctx, request, from.directory, O_RDONLY | O_DIRECTORY));
  ASSIGN_OR_RETURN(FileDescriptor to_fd,
                   OpenNode(ctx, request, to, O_RDONLY | O_DIRECTORY));
  // A name in doubt may be gone, and the client open it from its memory.
  RETURN_IF_ERROR(AskForNamesAgain(ctx, request, from_fd));
  BackingCall(ctx, request, "openat, statx, FileHandle::FromFd");
  ASSIGN_OR_RETURN(FileDescriptor fd,
                   BackingOpenat(from_fd, from.name, O_PATH | O_NOFOLLOW));
  ASSIGN_OR_RETURN(struct statx stx,
                   BackingStatx(fd, "", AT_EMPTY_PATH, STATX_NLINK));
  ASSIGN_OR_RETURN(FileHandle handle, FileHandle::FromFd(fd));
  ASSIGN_OR_RETURN(std::optional<FileHandle> directory,
                   NoteHiddenNameIn(ctx, request, hidden_files, to, to_fd,
                                    stx.stx_nlink > 1));
  if (!directory.has_value()) {
    return FailedPreconditionErrorBuilder()
           << "directory " << to << " could not be noted";
  }
  HiddenNameFile file = {.ino = ino,
                         .handle = std::move(handle),
                         .directory = *std::move(directory)};
  NameInDirectory moved = {
      .directory = to,
      .name = MakeHiddenName(hidden_files.key(), file,
                             absl::Uniform<uint64_t>(ctx.rng))};
  hidden_files.Add(ino, moved);
  BackingCall(ctx, request, "renameat2");
  absl::Status renamed =
      BackingRenameat2(from_fd, from.name, to_fd, moved.name, 0);
  if (!renamed.ok()) {
    hidden_files.Doubt(ino, from);
    hidden_files.Doubt(ino, moved);
    RETURN_IF_ERROR(AskForNamesAgain(ctx, request, from_fd));
    ASSIGN_OR_RETURN(std::optional<FileHandle> there,
                     HeldBy(ctx, request, from_fd, from.name));
    if (there.has_value()) {
      hidden_files.EndDoubt(ino, from);
      hidden_files.Remove(ino, moved);
      return renamed;
    }
    hidden_files.EndDoubt(ino, moved);
  }
  hidden_files.Move(ino, from, moved);
  NoteMutationRow(ctx);
  return absl::OkStatus();
}

absl::StatusOr<bool> HasShownName(Context &ctx, Request &request,
                                  const HiddenFiles::HiddenName &hidden) {
  ASSIGN_OR_RETURN(
      FileDescriptor dir,
      OpenNode(ctx, request, hidden.name.directory, O_PATH | O_DIRECTORY));
  BackingCall(ctx, request, "openat, statx");
  ASSIGN_OR_RETURN(FileDescriptor fd,
                   BackingOpenat(dir, hidden.name.name, O_PATH | O_NOFOLLOW));
  ASSIGN_OR_RETURN(struct statx stx, StatFd(ctx, request, fd));
  return stx.stx_nlink > 0;
}

absl::Status RenameAt(Context &ctx, Request &request, const Mutation &,
                      const Credentials &caller, InodeId parent,
                      std::string_view name, InodeId newparent,
                      std::string_view newname, unsigned flags) {
  ASSIGN_OR_RETURN(FileDescriptor parent_fd,
                   OpenNode(ctx, request, parent, O_RDONLY | O_DIRECTORY));
  ASSIGN_OR_RETURN(FileDescriptor newparent_fd,
                   OpenNode(ctx, request, newparent, O_RDONLY | O_DIRECTORY));
  BackingCall(ctx, request, "renameat2");
  return AsCaller(caller, [&] {
    return BackingRenameat2(parent_fd, name, newparent_fd, newname, flags);
  });
}

absl::StatusOr<std::optional<uint64_t>> BackingNlink(Context &ctx,
                                                     Request &request,
                                                     InodeId id) {
  OpenedOnce opened =
      OpenOnce(ctx, request, id, O_PATH | O_NOFOLLOW, OpenBy::kHandleQuietly);
  const absl::StatusOr<FileDescriptor> &fd = opened.fd;
  if (ErrnoOf(fd.status()) == ESTALE) return std::nullopt;
  RETURN_IF_ERROR(fd.status());
  BackingCall(ctx, request, "statx");
  ASSIGN_OR_RETURN(struct statx stx, BackingStatx(*fd, "", AT_EMPTY_PATH,
                                                  STATX_NLINK | STATX_INO));
  return static_cast<uint64_t>(WithoutHiddenLinks(ctx, stx).stx_nlink);
}

absl::StatusOr<RemovedRead> ReadRemovedAttrs(Context &ctx, Request &request,
                                             InodeId id) {
  ASSIGN_OR_RETURN(AttrAndHandle row, GetAttrAndHandle(ctx, id));
  BackingCall(ctx, request, "open_by_handle_at");
  absl::StatusOr<FileDescriptor> fd =
      row.handle.OpenQuietly(ctx.mounts, O_PATH | O_NOFOLLOW);
  if (!fd.ok()) {
    int err = ErrnoOf(fd.status());
    if (err != ESTALE && err != ENOENT) return fd.status();
    return RemovedRead{.stx = std::nullopt, .stale = true};
  }
  absl::StatusOr<struct statx> stx = ReadPhase3Attrs(ctx, request, id, *fd);
  // An NFS client that still has the inode opens it, and hears of the server
  // that it is gone only here.
  if (ErrnoOf(stx.status()) == ESTALE) {
    return RemovedRead{.stx = std::nullopt, .stale = true};
  }
  RETURN_IF_ERROR(stx.status());
  return RemovedRead{.stx = *stx};
}

absl::StatusOr<struct statx> StatFd(Context &ctx, Request &request,
                                    const FileDescriptor &fd) {
  ASSIGN_OR_RETURN(struct statx stx,
                   BackingStatx(fd, "", AT_EMPTY_PATH, kAttrMask));
  return SettleStat(ctx, request, fd, stx);
}

co::Co<absl::StatusOr<struct statx>> CoStatFd(Context &ctx, Request &request,
                                              const FileDescriptor &fd) {
  BackingCall(ctx, request, "StatFd");
  absl::StatusOr<struct statx> stx =
      co_await co::syscalls::statx(fd, "", AT_EMPTY_PATH, kAttrMask);
  if (!stx.ok()) co_return stx.status();
  co_return SettleStat(ctx, request, fd, *stx);
}

absl::StatusOr<struct statx> SettleStat(Context &ctx, Request &request,
                                        const FileDescriptor &fd,
                                        struct statx stx) {
  if (!ctx.hidden_files.has_value()) return stx;
  HiddenFiles &hidden_files = *ctx.hidden_files;
  RETURN_IF_ERROR(SettleDoubts(ctx, request, hidden_files, stx.stx_ino));
  if (std::optional<absl::Time> kept = hidden_files.KeptTime(stx.stx_ino);
      kept.has_value() && !hidden_files.Changing()) {
    // If this run is killed meanwhile, the server may do it later: the next
    // one knows by the mark, as for any change (NoteLateObjects).
    // The Mutation marks the directory dirty and its attributes unknown, and
    // has CanFill refuse what a fill that this runs inside of read before.
    ASSIGN_OR_RETURN(
        Mutation mutation,
        BeginAttrChange(ctx, hidden_files.DirectoryOfTime(stx.stx_ino)));
    ASSIGN_OR_RETURN(stx, PutTimeBack(ctx, request, mutation, fd, stx, *kept));
    hidden_files.DropTimeOf(stx.stx_ino);
  }
  return WithoutHiddenLinks(ctx, stx);
}

namespace {

// `stub`'s name no longer holds its subvolume (gone, or another object): an
// out-of-band change. The name is marked unknown, so that the kernel's
// LOOKUP_REVAL retry probes it again; ESTALE.
absl::Status StubNameMoved(Context &ctx, const SubvolumeRow &stub) {
  LOG(WARNING) << "boundary stub " << static_cast<uint64_t>(stub.id) << " ("
               << EscapeBytes(stub.name) << " in directory " << stub.parent
               << "): out-of-band change on the backing filesystem "
                  "(unsupported): the name no longer holds its subvolume; "
                  "marking it unknown (ESTALE)";
  RETURN_IF_ERROR(MarkUnknown(ctx, stub.parent,
                              std::span<const std::string>(&stub.name, 1)));
  // Not a step of the model (it has no out-of-band changes).
  ctx.events->OutOfBandChange(ctx, stub.parent);
  return ErrnoToStatus(
      ESTALE, absl::StrCat("Boundary stub ", static_cast<uint64_t>(stub.id),
                           " no longer stands for what its name holds"));
}

}  // namespace

absl::StatusOr<PinnedRoot> PinBoundary(Context &ctx, Request &request,
                                       const SubvolumeRow &stub) {
  BoundaryIdentity want =
      SubvolumeIdentity{.nodeid = static_cast<uint64_t>(stub.id),
                        .generation = stub.attr.fuse_gen};
  ASSIGN_OR_RETURN(FileDescriptor dir,
                   OpenNode(ctx, request, stub.parent, O_PATH | O_DIRECTORY));
  BackingCall(ctx, request, "openat");
  absl::StatusOr<FileDescriptor> root =
      BackingOpenat(dir, stub.name, O_PATH | O_NOFOLLOW | O_DIRECTORY);
  // ENOENT: the name is gone; ENOTDIR: it holds a file or a symlink now.
  if (!root.ok() &&
      (ErrnoOf(root.status()) == ENOENT || ErrnoOf(root.status()) == ENOTDIR)) {
    return StubNameMoved(ctx, stub);
  }
  RETURN_IF_ERROR(root.status());
  BackingCall(ctx, request,
              "statx, BTRFS_IOC_GET_SUBVOL_INFO, name_to_handle_at");
  ASSIGN_OR_RETURN(struct statx stx,
                   BackingStatx(*root, "", AT_EMPTY_PATH, kAttrMask));
  ASSIGN_OR_RETURN(BoundaryIdentity found,
                   IdentifyBoundary(ctx.filesystem, *root, stx));
  if (found != want) return StubNameMoved(ctx, stub);
  // Reopened through the clone of SOURCE, as every handle is.
  ASSIGN_OR_RETURN(FileHandle handle, FileHandle::FromFd(*root));
  return PinnedRoot{.fd = *std::move(root), .stx = stx, .handle = handle};
}

absl::StatusOr<bool> PinGone(Context &ctx, Request &request,
                             const FileHandle &handle) {
  BackingCall(ctx, request, kPinnedRootCall);
  absl::StatusOr<FileDescriptor> root = handle.OpenQuietly(ctx.mounts, O_PATH);
  if (root.ok()) return false;
  if (ErrnoOf(root.status()) == ESTALE) return true;
  return root.status();
}

absl::Status CheckPinLive(Context &ctx, Request &request,
                          const SubvolumeRow &stub, const FileHandle &handle) {
  ASSIGN_OR_RETURN(bool gone, PinGone(ctx, request, handle));
  return gone ? StubNameMoved(ctx, stub) : absl::OkStatus();
}

absl::StatusOr<std::string> ReadAclFd(const FileDescriptor &fd) {
  ASSIGN_OR_RETURN(struct statx stx,
                   BackingStatx(fd, "", AT_EMPTY_PATH, STATX_TYPE));
  return AclOf(fd, stx.stx_mode);
}

co::Co<absl::StatusOr<std::optional<XattrBytes>>> ReadXattrFdSized(
    const FileDescriptor &fd, std::string_view name, size_t size) {
  absl::StatusOr<XattrBytes> read = co_await CoGetXattr(fd, name, size);
  if (!read.ok()) {
    if (IsNoSuchXattr(read.status())) co_return std::nullopt;
    co_return read.status();
  }
  co_return *std::move(read);
}

co::Co<absl::StatusOr<std::optional<XattrBytes>>> ReadXattrFdSized(
    Context &ctx, Request &request, const FileDescriptor &fd,
    std::string_view name, size_t size) {
  BackingCall(ctx, request, "ReadXattrFdSized");
  co_return co_await ReadXattrFdSized(fd, name, size);
}

absl::StatusOr<XattrBytes> ListXattrsFdSized(const FileDescriptor &fd,
                                             size_t size) {
  absl::StatusOr<XattrBytes> read = ListXattrOPath(fd, size);
  if (!read.ok()) {
    // A filesystem without xattrs has no names (as XattrsOf).
    if (IsXattrUnsupported(read.status())) return XattrBytes();
    return read.status();
  }
  return *std::move(read);
}

namespace {

// ListXattrsFdSized as `caller`, for co::Blocking: its answer is in `read`.
int ListXattrsAs(const Credentials &caller, const FileDescriptor &fd,
                 size_t size, absl::StatusOr<XattrBytes> &read)
    ABSL_EXCLUSIVE_LOCKS_REQUIRED(kMayWaitForDisk) {
  read = AsCaller(caller, [&]() ABSL_EXCLUSIVE_LOCKS_REQUIRED(kMayWaitForDisk) {
    return ListXattrsFdSized(fd, size);
  });
  return 0;
}

}  // namespace

co::Co<absl::StatusOr<XattrBytes>> ListXattrsFdSized(Context &ctx,
                                                     Request &request,
                                                     const Credentials &caller,
                                                     const FileDescriptor &fd,
                                                     size_t size) {
  BackingCall(ctx, request, "ListXattrsFdSized");
  absl::StatusOr<XattrBytes> read = XattrBytes();
  // One step on one thread, as ReadDerivedXattr's.
  absl::StatusOr<int> made = co_await co::Blocking(
      // NOLINTNEXTLINE(bedrock-unseen-lock-call): awaited by a marked coroutine
      [&]() ABSL_EXCLUSIVE_LOCKS_REQUIRED(kMayWaitForDisk) {
        return ListXattrsAs(caller, fd, size, read);
      });
  CO_RETURN_IF_ERROR(made.status());
  co_return read;
}

co::Co<absl::StatusOr<std::string>> ReadSymlinkFd(Context &ctx,
                                                  Request &request,
                                                  const FileDescriptor &fd) {
  BackingCall(ctx, request, "statx, readlinkat");
  CO_ASSIGN_OR_RETURN(struct statx stx, co_await co::syscalls::statx(
                                            fd, "", AT_EMPTY_PATH, STATX_SIZE));
  co_return co_await ReadLinkAt(fd, stx.stx_size);
}

absl::Status StampOnSource(Context &ctx, Request &request, InodeId id) {
  // The read moves the source's access time, so a fill that read the times
  // before may not record them. Guards only: the row is left as it is
  // (DirCacheFS::StampAtime).
  InodeId ids[] = {id};
  return StampWithin(ctx, request, BeginGuardsOnly(ctx, ids), id);
}

absl::StatusOr<FileDescriptor> ReopenFd(const FileDescriptor &fd, int flags) {
  // Opens /proc/self/fd/<fd> with the given flags (| O_CLOEXEC). This is
  // needed because xattr/ioctl syscalls reject O_PATH fds.
  return BackingOpenat(DirFd::Cwd(), ProcFdPath(fd), flags);
}

absl::StatusOr<bool> NoOpenFileLeft(const FileDescriptor &path_fd) {
  ASSIGN_OR_RETURN(FileDescriptor reader, OpenToAsk(path_fd));
  return NoOpenFileBeside(reader);
}

absl::StatusOr<FileDescriptor> OpenToAsk(const FileDescriptor &path_fd) {
  return ReopenFd(path_fd, O_RDONLY | O_NONBLOCK | O_CLOEXEC);
}

absl::StatusOr<bool> NoOpenFileBeside(const FileDescriptor &reader) {
  // First the signal that would tell of the lease's break, SIGIO unless set,
  // which would end the daemon: no lease without it (ENOMEM: fs/fcntl.c:
  // f_owner_sig).
  // Pinned: LeaseFactsTest.AnOpenMeanwhileIsToldToWaitAndTheHolderGoesOn
  RETURN_IF_ERROR(syscalls::fcntl<F_SETSIG>(reader, SignalIgnoredByDefault()));
  absl::Status lease = syscalls::fcntl<F_SETLEASE>(reader, F_WRLCK);
  // Another open file (fs/locks.c:check_conflicting_open, Linux v6.18).
  // Pinned: SyscallsTest.FcntlTakesALeaseAndItsSignal
  if (ErrnoOf(lease) == EAGAIN) return false;
  RETURN_IF_ERROR(lease);
  return true;
  // (The close of `reader`, the lease's last descriptor, gives it up.)
}

namespace {

// A capability and the name capabilities(7) gives it.
struct NamedCapability {
  int cap;
  std::string_view name;
};

// Every capability the kernel headers name (credentials.h's kEveryCapability),
// in order: include/uapi/linux/capability.h (Linux v6.18.68).
// Pinned: SyscallsCredentialsTest.PrctlAndUnshareRefuseWhatTheKernelDoes
constexpr std::array<NamedCapability, CAP_LAST_CAP + 1> kNamedCapabilities = {{
    {.cap = CAP_CHOWN, .name = "CAP_CHOWN"},
    {.cap = CAP_DAC_OVERRIDE, .name = "CAP_DAC_OVERRIDE"},
    {.cap = CAP_DAC_READ_SEARCH, .name = "CAP_DAC_READ_SEARCH"},
    {.cap = CAP_FOWNER, .name = "CAP_FOWNER"},
    {.cap = CAP_FSETID, .name = "CAP_FSETID"},
    {.cap = CAP_KILL, .name = "CAP_KILL"},
    {.cap = CAP_SETGID, .name = "CAP_SETGID"},
    {.cap = CAP_SETUID, .name = "CAP_SETUID"},
    {.cap = CAP_SETPCAP, .name = "CAP_SETPCAP"},
    {.cap = CAP_LINUX_IMMUTABLE, .name = "CAP_LINUX_IMMUTABLE"},
    {.cap = CAP_NET_BIND_SERVICE, .name = "CAP_NET_BIND_SERVICE"},
    {.cap = CAP_NET_BROADCAST, .name = "CAP_NET_BROADCAST"},
    {.cap = CAP_NET_ADMIN, .name = "CAP_NET_ADMIN"},
    {.cap = CAP_NET_RAW, .name = "CAP_NET_RAW"},
    {.cap = CAP_IPC_LOCK, .name = "CAP_IPC_LOCK"},
    {.cap = CAP_IPC_OWNER, .name = "CAP_IPC_OWNER"},
    {.cap = CAP_SYS_MODULE, .name = "CAP_SYS_MODULE"},
    {.cap = CAP_SYS_RAWIO, .name = "CAP_SYS_RAWIO"},
    {.cap = CAP_SYS_CHROOT, .name = "CAP_SYS_CHROOT"},
    {.cap = CAP_SYS_PTRACE, .name = "CAP_SYS_PTRACE"},
    {.cap = CAP_SYS_PACCT, .name = "CAP_SYS_PACCT"},
    {.cap = CAP_SYS_ADMIN, .name = "CAP_SYS_ADMIN"},
    {.cap = CAP_SYS_BOOT, .name = "CAP_SYS_BOOT"},
    {.cap = CAP_SYS_NICE, .name = "CAP_SYS_NICE"},
    {.cap = CAP_SYS_RESOURCE, .name = "CAP_SYS_RESOURCE"},
    {.cap = CAP_SYS_TIME, .name = "CAP_SYS_TIME"},
    {.cap = CAP_SYS_TTY_CONFIG, .name = "CAP_SYS_TTY_CONFIG"},
    {.cap = CAP_MKNOD, .name = "CAP_MKNOD"},
    {.cap = CAP_LEASE, .name = "CAP_LEASE"},
    {.cap = CAP_AUDIT_WRITE, .name = "CAP_AUDIT_WRITE"},
    {.cap = CAP_AUDIT_CONTROL, .name = "CAP_AUDIT_CONTROL"},
    {.cap = CAP_SETFCAP, .name = "CAP_SETFCAP"},
    {.cap = CAP_MAC_OVERRIDE, .name = "CAP_MAC_OVERRIDE"},
    {.cap = CAP_MAC_ADMIN, .name = "CAP_MAC_ADMIN"},
    {.cap = CAP_SYSLOG, .name = "CAP_SYSLOG"},
    {.cap = CAP_WAKE_ALARM, .name = "CAP_WAKE_ALARM"},
    {.cap = CAP_BLOCK_SUSPEND, .name = "CAP_BLOCK_SUSPEND"},
    {.cap = CAP_AUDIT_READ, .name = "CAP_AUDIT_READ"},
    {.cap = CAP_PERFMON, .name = "CAP_PERFMON"},
    {.cap = CAP_BPF, .name = "CAP_BPF"},
    {.cap = CAP_CHECKPOINT_RESTORE, .name = "CAP_CHECKPOINT_RESTORE"},
}};

// Whether entry n names capability n, so that a header with a capability the
// table lacks fails the build rather than the check skipping it.
consteval bool NamedInOrder() {
  int expected = 0;
  for (const NamedCapability &named : kNamedCapabilities) {
    if (named.cap != expected || named.name.empty()) return false;
    ++expected;
  }
  return true;
}
static_assert(NamedInOrder(), "kNamedCapabilities must name CAP_0..LAST");

}  // namespace

absl::Status RequireFullPrivileges(std::string_view program) {
  ASSIGN_OR_RETURN(syscalls::CapabilitySets sets, syscalls::capget());
  std::vector<std::string> lacking;
  for (const auto &[cap, name] : kNamedCapabilities) {
    std::vector<std::string_view> sets_without;
    if (!sets.effective.Has(cap)) sets_without.emplace_back("effective");
    if (!sets.permitted.Has(cap)) sets_without.emplace_back("permitted");
    if (sets_without.empty()) continue;
    lacking.emplace_back(
        absl::StrCat(name, " (", absl::StrJoin(sets_without, ", "), ")"));
  }
  if (lacking.empty()) return absl::OkStatus();
  return FailedPreconditionErrorBuilder()
         << program << " lacks " << absl::StrJoin(lacking, ", ")
         << "; dcfs requires a fully privileged root, holding every "
            "capability: it uses CAP_SYS_ADMIN, CAP_DAC_READ_SEARCH, "
            "CAP_SETUID, CAP_SETGID, CAP_FSETID and CAP_SYS_PTRACE itself, "
            "and a caller's backing call carries the caller's own "
            "capabilities, which only a daemon holding them can give it";
}

absl::StatusOr<size_t> ReadInotifyEvents(const FileDescriptor &fd, void *buf,
                                         size_t size) {
  return BackingRead(fd, buf, size);
}

std::vector<const struct inotify_event *> InotifyEvents(
    std::span<const char> bytes) {
  std::vector<const struct inotify_event *> events;
  for (size_t at = 0; at < bytes.size();) {
    const auto *event =
        reinterpret_cast<const struct inotify_event *>(&bytes[at]);
    events.push_back(event);
    at += sizeof(struct inotify_event) + event->len;
  }
  return events;
}

namespace {

// A writeback setting's file in /proc/sys/vm, and how its value becomes a
// duration.
struct WritebackFile {
  std::string_view name;
  absl::Duration WritebackSettings::*field;
  // The value's unit: a centisecond or a second.
  absl::Duration unit;
};

constexpr std::string_view kWritebackDir = "/proc/sys/vm/";
constexpr auto kWritebackFiles = std::to_array<WritebackFile>({
    {.name = "dirty_writeback_centisecs",
     .field = &WritebackSettings::period,
     .unit = absl::Milliseconds(10)},
    {.name = "dirty_expire_centisecs",
     .field = &WritebackSettings::expiry,
     .unit = absl::Milliseconds(10)},
    {.name = "dirtytime_expire_seconds",
     .field = &WritebackSettings::atime_expiry,
     .unit = absl::Seconds(1)},
});

// `text`, a setting's file as the kernel prints it, as a duration. The
// kernel keeps each in an unsigned int that proc_dointvec reads and writes
// as an int (mm/page-writeback.c:dirty_writeback_interval,
// dirty_expire_interval; fs/fs-writeback.c:dirtytime_expire_interval), so
// a negative value printed is its unsigned value: dirty_writeback_centisecs
// takes one (proc_dointvec, no minimum), the others have a minimum of 0.
// The conversion is exact, in 64 bits.
// Pinned: WritebackSysctlFactsTest.OnlyThePeriodTakesANegativeValue
absl::StatusOr<absl::Duration> ParseWritebackValue(const WritebackFile &file,
                                                   std::string_view text) {
  int32_t value = 0;
  if (!absl::SimpleAtoi(text, &value)) {
    return InvalidArgumentErrorBuilder()
           << kWritebackDir << file.name << ": not a number: \""
           << absl::CEscape(text) << "\"";
  }
  return file.unit * static_cast<int64_t>(static_cast<uint32_t>(value));
}

}  // namespace

absl::StatusOr<WritebackWatch> WritebackWatch::Open(
    WritebackSettings &settings) {
  static_assert(kWritebackFiles.size() == kSettings);
  WritebackWatch watch(settings);
  ASSIGN_OR_RETURN(watch.inotify_, syscalls::inotify_init1(IN_NONBLOCK));
  for (size_t which = 0; which < kSettings; ++which) {
    std::string path = absl::StrCat(kWritebackDir, kWritebackFiles[which].name);
    File &file = watch.files_[which];
    ASSIGN_OR_RETURN(file.fd, BackingOpenat(DirFd::Cwd(), path, O_RDONLY),
                     _ << path);
    ASSIGN_OR_RETURN(
        file.watch,
        syscalls::inotify_add_watch(watch.inotify_, path, IN_MODIFY),
        _ << path);
    RETURN_IF_ERROR(watch.Read(which)) << path;
  }
  LOG(INFO) << "the kernel's writeback: every "
            << absl::FormatDuration(settings.period) << ", dirty data after "
            << absl::FormatDuration(settings.expiry) << ", access times after "
            << absl::FormatDuration(settings.atime_expiry);
  return watch;
}

absl::Status WritebackWatch::Read(size_t which) {
  const WritebackFile &file = kWritebackFiles[which];
  // Enough for any int the kernel prints (11 characters), and its newline.
  constexpr size_t kValueBytes = 32;
  char buf[kValueBytes];
  ASSIGN_OR_RETURN(size_t n,
                   BackingPread(files_[which].fd, buf, sizeof(buf), 0));
  ASSIGN_OR_RETURN(absl::Duration value,
                   ParseWritebackValue(file, absl::StripAsciiWhitespace(
                                                 std::string_view(buf, n))));
  absl::Duration &kept = settings_->*file.field;
  if (value != kept) {
    LOG(INFO) << "vm." << file.name << ": " << absl::FormatDuration(value)
              << " (was " << absl::FormatDuration(kept) << ")";
  }
  kept = value;
  return absl::OkStatus();
}

absl::Status WritebackWatch::OnChanges() {
  // inotify(7) needs room for one event only; a page holds many.
  constexpr size_t kEventBytes = 4096;
  alignas(struct inotify_event) char buf[kEventBytes];
  std::array<bool, kSettings> changed = {};
  while (true) {
    absl::StatusOr<size_t> n = ReadInotifyEvents(inotify_, buf, sizeof(buf));
    if (!n.ok()) {
      if (StatusToErrno(n.status()) == EAGAIN) break;
      return n.status();
    }
    for (const struct inotify_event *event :
         InotifyEvents(std::span(buf).first(*n))) {
      for (size_t which = 0; which < kSettings; ++which) {
        // An overflow lost some: read every one.
        changed[which] = changed[which] || (event->mask & IN_Q_OVERFLOW) != 0 ||
                         event->wd == files_[which].watch;
      }
    }
  }
  absl::Status status = absl::OkStatus();
  for (size_t which = 0; which < kSettings; ++which) {
    if (changed[which]) status.Update(Read(which));
  }
  return status;
}

absl::Status FsyncDirFd(const FileDescriptor &fd, bool datasync) {
  ASSIGN_OR_RETURN(FileDescriptor dir,
                   ReopenFd(fd, O_RDONLY | O_DIRECTORY | O_CLOEXEC));
  return FsyncFd(dir, datasync);
}

namespace {

// Fails if the filesystem of `fd` went read-only during the run: it then makes
// nothing durable, though its syncfs and fsync return 0. One read-only from the
// start answers a sync as natively, OK, but no row is cleared by it
// (CanMakeDurable).
absl::Status NotGoneReadOnly(Context &ctx, Request &request,
                             const FileDescriptor &fd)
    ABSL_EXCLUSIVE_LOCKS_REQUIRED(kMayWaitForDisk) {
  BackingCall(ctx, request, "fstatvfs");
  ASSIGN_OR_RETURN(struct statvfs vfs, BackingFstatvfs(fd));
  if ((vfs.f_flag & ST_RDONLY) != 0) {
    if (ctx.source_read_only_at_start) return absl::OkStatus();
    // An errno dcfs chose (its sync point refuses), not the backing's answer.
    return ProducedErrnoToStatus(
        EROFS,
        "Backing filesystem went read-only during the run (after an error, "
        "or a remount of another mount of it), so a sync makes nothing "
        "durable; keeping the dirty set");
  }
  ctx.source_read_only_at_start = false;
  return absl::OkStatus();
}

// The same for a sync point's own use, before it clears a row: also a
// filesystem read-only from the start on may have an earlier run's change in
// memory alone, if a disk error made it so (row F3121).
absl::Status CanMakeDurable(Context &ctx, Request &request,
                            const FileDescriptor &fd)
    ABSL_EXCLUSIVE_LOCKS_REQUIRED(kMayWaitForDisk) {
  RETURN_IF_ERROR(NotGoneReadOnly(ctx, request, fd));
  if (!ctx.source_read_only_at_start) return absl::OkStatus();
  return ProducedErrnoToStatus(
      EROFS,
      "Backing filesystem has been read-only since the start, so a sync makes "
      "nothing durable; the dirty set stays until it is writable, or a start "
      "after the machine's");
}

absl::StatusOr<uint64_t> StartCommit(Context &ctx, Request &request,
                                     const FileDescriptor &fd)
    ABSL_EXCLUSIVE_LOCKS_REQUIRED(kMayWaitForDisk) {
  BackingCall(ctx, request, "BTRFS_IOC_START_SYNC");
  return StartFilesystemCommit(fd);
}

// After a sync point's syncfs succeeded on `fd`: whether that success means
// what the sync point takes it to. Invariant: a dirty row goes only once a
// syncfs has made its mutation durable, and two kinds of filesystem answer
// syncfs with success while writing nothing: one that went read-only during
// the run (a btrfs transaction abort, or a remount of another mount of it),
// and a stopped ext4 on Linux 6.12, or a stopped f2fs, whose root then fails
// fsync. From 6.13 on a stopped ext4's syncfs fails itself, and a stopped
// xfs's from 5.17 (BackingFilesystem::syncfs_fails_when_stopped), so the root
// of any other source is fsynced. docs/design.md, "A crashed backing
// filesystem" and "A filesystem that went read-only by itself", has the
// kernel's code for both. A source read-only from the start is not fsynced:
// some read-only filesystems have no fsync of a directory (erofs: EINVAL).
absl::Status SyncfsMadeDurable(Context &ctx, Request &request,
                               const FileDescriptor &fd)
    ABSL_EXCLUSIVE_LOCKS_REQUIRED(kMayWaitForDisk) {
  RETURN_IF_ERROR(NotGoneReadOnly(ctx, request, fd));
  if (ctx.source_read_only_at_start) return absl::OkStatus();
  if (ctx.filesystem.sync_scheme == SyncScheme::kOneCommit) {
    // (The read-only flag shows no shutdown of such a one.)
    return StartCommit(ctx, request, fd).status();
  }
  // The fsync only catches a stopped filesystem whose syncfs succeeded. Since
  // 150c174a6053 (v6.13-rc1) the syncfs of a stopped ext4 fails, and a stopped
  // xfs's from v5.17, so for them the fsync would only cost a backing
  // call (BackingFilesystem::syncfs_fails_when_stopped); every other
  // filesystem keeps it.
  if (ctx.syncfs_fails_if_stopped) return absl::OkStatus();
  BackingCall(ctx, request, "fsync");
  RETURN_IF_ERROR(BackingFsync(fd))
      << "the backing filesystem refuses an fsync after its syncfs "
         "succeeded (a stopped ext4 does), so the syncfs may have made "
         "nothing durable; keeping the dirty set";
  return absl::OkStatus();
}

// syncfs(2) of every backing filesystem (every fd in ctx.mounts), each
// checked to have made it durable (SyncfsMadeDurable): a sync point's, and
// the one a fresh start owes (SyncIfOwed). On NFS two, by one descriptor
// (BackingFilesystem::syncfs_leaves_commits; formal/nfs_sync.tla, Start). They
// miss a page that the client had to write again, as the server had restarted
// before the COMMIT (formal/limitations/nfs_sync_restart).
absl::Status SyncEveryBacking(Context &ctx, Request &request)
    ABSL_EXCLUSIVE_LOCKS_REQUIRED(kMayWaitForDisk) {
  ASSIGN_OR_RETURN(const FileDescriptor *absl_nonnull fd, ctx.mounts.Get());
  BackingCall(ctx, request, "syncfs");
  RETURN_IF_ERROR(BackingSyncfs(*fd));
  if (ctx.filesystem.syncfs_leaves_commits) {
    BackingCall(ctx, request, "syncfs");
    RETURN_IF_ERROR(BackingSyncfs(*fd));
  }
  return SyncfsMadeDurable(ctx, request, *fd);
}

// A statx of the root answers EIO once an xfs has shut down
// (fs/xfs/xfs_iops.c:xfs_vn_getattr, Linux v6.12, v6.18, v7.3-rc7), and fills
// the stat from the inode in memory, so with no I/O while dcfs's descriptor
// keeps the inode there. That half is read, not pinned: the test fails the
// writes, and a statx that read the disk would pass it too.
// Pinned: XfsLogFailureFactsTest.ADirectoryFsyncAnswersZeroAfterASyncfsFailed
absl::Status RootAnswers(Context &ctx, Request &request,
                         const FileDescriptor &root)
    ABSL_EXCLUSIVE_LOCKS_REQUIRED(kMayWaitForDisk) {
  BackingCall(ctx, request, "statx");
  absl::Status asked =
      BackingStatx(root, "", AT_EMPTY_PATH, STATX_INO).status();
  if (asked.ok() || ErrnoOf(asked) != EIO) return asked;
  return absl::StatusBuilder(std::move(asked))
         << "the backing filesystem has shut down, so a sync makes nothing "
            "durable; keeping the dirty set";
}

}  // namespace

absl::Status EndUnseenReads(Context &ctx, Request &request) {
  if (!ctx.files_unseen) return absl::OkStatus();
  RETURN_IF_ERROR(SyncEveryBacking(ctx, request))
      << "the sync after the last read through a dead mount";
  ctx.ClearFilesUnseen(AllAnswerMark(ctx.answers));
  return absl::OkStatus();
}

absl::Status CheckStillRunning(Context &ctx, Request &request) {
  ASSIGN_OR_RETURN(const FileDescriptor *absl_nonnull fd, ctx.mounts.Get());
  RETURN_IF_ERROR(CanMakeDurable(ctx, request, *fd));
  if (ctx.filesystem.sync_scheme != SyncScheme::kEachObjectAndAsk) {
    return absl::OkStatus();
  }
  return RootAnswers(ctx, request, *fd);
}

absl::Status CommitAll(Context &ctx, Request &request) {
  ASSIGN_OR_RETURN(const FileDescriptor *absl_nonnull fd, ctx.mounts.Get());
  if (ctx.filesystem.sync_scheme == SyncScheme::kOneCommitProvedLater) {
    // A directory's fsync is a commit of the whole journal
    // (fs/ext4/fsync.c:ext4_fsync_journal, Linux v6.18).
    // Pinned: AppendAcrossTheRootsFsyncTest.IsKept
    BackingCall(ctx, request, "fsync");
    RETURN_IF_ERROR(BackingFsync(*fd));
    return CanMakeDurable(ctx, request, *fd);
  }
  ASSIGN_OR_RETURN(uint64_t transaction, StartCommit(ctx, request, *fd));
  BackingCall(ctx, request, "BTRFS_IOC_WAIT_SYNC");
  return WaitFilesystemCommit(*fd, transaction);
}

absl::Status UnheardWriteError(Context &ctx, Request &request,
                               const FileDescriptor &fd) {
  BackingCall(ctx, request, "sync_file_range");
  return BackingUnheardError(fd);
}

bool FsyncTellsOnce(const Context &ctx, mode_t mode) {
  return S_ISREG(mode) || (S_ISDIR(mode) && ctx.filesystem.sync_scheme ==
                                                SyncScheme::kEachObject);
}

bool LookForHeldTimes(Context &ctx) {
  // (btrfs puts a time that changes in a transaction, lazytime or not:
  // fs/btrfs/inode.c:btrfs_update_time, Linux v6.18.)
  // Pinned: BtrfsCommitFactsTest.ATimeChangeUnderLazytimeStartsATransaction
  if (ctx.filesystem.sync_scheme == SyncScheme::kOneCommit) {
    ctx.writeback.holds_times_back = false;
    return false;
  }
  absl::StatusOr<uint32_t> flags =
      syscalls::statmount_sb_flags(ctx.source_mount_id);
  ctx.writeback.holds_times_back = !flags.ok() || (*flags & MS_LAZYTIME) != 0;
  return ctx.writeback.holds_times_back;
}

absl::Status FilesystemHasNotFailed(Context &ctx, Request &request) {
  ASSIGN_OR_RETURN(const FileDescriptor *absl_nonnull fd, ctx.mounts.Get());
  return StartCommit(ctx, request, *fd).status();
}

namespace {

// After a syncfs that ended with `synced`: a failed one may speak of any
// written file's data.
absl::Status MarkedWritten(Context &ctx, absl::Status synced) {
  if (synced.ok()) return synced;
  if (absl::Status marked = MarkWrittenFailed(ctx); !marked.ok()) {
    LOG(WARNING) << "marking the written files, one of which a failed syncfs "
                    "may speak of: "
                 << marked;
  }
  return synced;
}

absl::Status SyncOrMarkWritten(Context &ctx, Request &request)
    ABSL_EXCLUSIVE_LOCKS_REQUIRED(kMayWaitForDisk) {
  return MarkedWritten(ctx, SyncEveryBacking(ctx, request));
}

// How long ago `began` was, for a log line, or why that is not known: no sync
// fails over it.
std::string TimeSince(const Context &ctx, ClockReading began) {
  ClockReading now = ctx.now();
  for (ClockReading read : {began, now}) {
    if (!read.ok()) return read.ToStatusOr().status().ToString();
  }
  return absl::FormatDuration(*now - *began);
}

}  // namespace

absl::Status SyncfsAfterFsyncs(Context &ctx, Request &request) {
  ASSIGN_OR_RETURN(const FileDescriptor *absl_nonnull fd, ctx.mounts.Get());
  BackingCall(ctx, request, "syncfs");
  RETURN_IF_ERROR(MarkedWritten(ctx, BackingSyncfs(*fd)));
  return CanMakeDurable(ctx, request, *fd);
}

absl::Status SyncBacking(Context &ctx, Request &request, SyncPointLog log) {
  // On the generic scheme a syncfs says nothing of a directory whose block
  // could not be written, once it has failed for that: each row waits for its
  // own fsync (formal/known_bugs/writeback_syncfs_clears_dirs).
  if (ctx.filesystem.sync_scheme == SyncScheme::kEachObject) {
    return SyncOrMarkWritten(ctx, request);
  }
  // Where a sync needs the proof of a later change, the program has the
  // syncfs's own answer, as natively, and the rows wait: dcfs makes no change
  // to prove it, since a change waits for as long as the filesystem is frozen
  // (include/linux/fs.h:sb_start_write, which the freeze of
  // fs/super.c:freeze_super holds; Linux v6.18), and every request with it.
  // Read, not pinned: nothing rests on it.
  if (ctx.filesystem.sync_scheme == SyncScheme::kOneCommitProvedLater) {
    return SyncOrMarkWritten(ctx, request);
  }
  ClockReading began = ctx.now();
  Scope scope(*ctx.events, ctx, &ProtocolEvents::SyncBegin,
              &ProtocolEvents::SyncEnd);
  // The frame's result is its End's status.
  return scope.Finish(
      [&]() ABSL_EXCLUSIVE_LOCKS_REQUIRED(kMayWaitForDisk) -> absl::Status {
        // A failed sync point returns before ClearDirty, which empties
        // Context::dirty.durable; this empties it, before the frame's End,
        // whatever the result, as the model's S2 does whichever steps failed
        // (formal/dcfs_sync.tla, SyncKeepsDurable). Kept, the set would grow
        // by every inode a phase 1 marks for as long as the backing cannot be
        // synced (row F150); emptied, a phase 1 pays the WAL fsync it pays
        // after any sync point. Dropping entries is safe: the set only lets a
        // phase 1 skip that fsync (BeginMutation).
        absl::Cleanup forget_durable = [&] { ctx.dirty.durable.clear(); };
        // Taken before the first syncfs: whatever is dirty now, is not mutated
        // again before ClearDirty and is not open for writing at either end is
        // covered by the syncfs calls below (see BeginSync).
        SyncSnapshot synced = BeginSync(ctx);
        // Model: the sync request's first step (S1From).
        ctx.events->SyncSnapshotTaken(ctx);
        ctx.events->SyncfsStarting(ctx);
        RETURN_IF_ERROR(SyncOrMarkWritten(ctx, request));
        ctx.events->SyncfsDone(ctx);
        // The program has the source's own answer; the rows stay
        // (CanMakeDurable).
        if (ctx.source_read_only_at_start) return absl::OkStatus();
        // Kept: open for writing now, held with no held_inodes row
        // (Context::unmarked_holds), or kept for a dead connection
        // (Context::dead_held; formal/dcfs_sync.tla, SyncKeepsWriting).
        std::vector<InodeId> keep;
        if (ctx.open_for_write != nullptr) {
          keep.insert(keep.end(), ctx.open_for_write->begin(),
                      ctx.open_for_write->end());
        }
        if (ctx.unmarked_holds != nullptr) {
          keep.insert(keep.end(), ctx.unmarked_holds->begin(),
                      ctx.unmarked_holds->end());
        }
        keep.insert(keep.end(), ctx.dead_held.begin(), ctx.dead_held.end());
        int64_t cleared = 0;
        RETURN_IF_ERROR(ClearDirty(ctx, synced, keep, &cleared));
        // Model: SyncClearDirty.
        ctx.events->SyncCleared(ctx);
        // A VLOG_IS_ON guard on LOG(INFO), not VLOG(1): the style check counts
        // a VLOG as a const local (tools/style_checks_allow.txt).
        if (log == SyncPointLog::kInfo || VLOG_IS_ON(1)) {
          LOG(INFO) << "sync point: cleared " << cleared << " dirty rows in "
                    << TimeSince(ctx, began);
        }
        return absl::OkStatus();
      }());
}

namespace {

// What the start's probe of a recovered row found.
enum class RowProbe {
  kAlive,
  kGone,     // its row went
  kUnknown,  // its handle says ESTALE
};

absl::StatusOr<RowProbe> ProbeRecoveredRow(Context &ctx, Request &request,
                                           InodeId id)
    ABSL_EXCLUSIVE_LOCKS_REQUIRED(kMayWaitForDisk) {
  ASSIGN_OR_RETURN(std::optional<uint64_t> nlink,
                   BackingNlink(ctx, request, id));
  if (nlink.has_value() && *nlink > 0) return RowProbe::kAlive;
  if (nlink.has_value()) {
    RETURN_IF_ERROR(ForgetStale(ctx, id));
    return RowProbe::kGone;
  }
  // ESTALE. The row went if the handle reached another object
  // (VerifyBackingIdentity). Else the object is gone, or cannot be read
  // (fs/exportfs/expfs.c:exportfs_decode_fh_raw, Linux v6.18), and natively its
  // handle works again once it can: the row stays.
  // Pinned: RemountFactsTest.AnUnreadableFilesHandleSaysEstale
  absl::Status row = GetAttr(ctx, id).status();
  if (absl::IsNotFound(row)) return RowProbe::kGone;
  RETURN_IF_ERROR(row);
  return RowProbe::kUnknown;
}

// The lifetime model's probe (formal/lifetime.tla's ProbeRow), once it is
// known whether `id`'s object is gone: a new process keeps nothing for the
// nodeid.
void NoteProbed(Context &ctx, InodeId id, bool gone) {
  ctx.events->LifetimeChanged(ctx, id, LifetimeStep::kProbed, gone ? 1 : 0,
                              [] { return Lifetime{}; });
}

// The probe of one row ProbeRecoveredRows lists, or nullopt if its row went
// already (the sweep, or a cascade from its directory's row). The root is not
// probed: it never goes.
absl::StatusOr<std::optional<RowProbe>> ProbeListedRow(Context &ctx,
                                                       Request &request,
                                                       InodeId id)
    ABSL_EXCLUSIVE_LOCKS_REQUIRED(kMayWaitForDisk) {
  if (id == kRootInode) return RowProbe::kAlive;
  absl::StatusOr<CachedAttr> row = GetAttr(ctx, id);
  if (absl::IsNotFound(row.status())) return std::nullopt;
  RETURN_IF_ERROR(row.status());
  ASSIGN_OR_RETURN(RowProbe probe, ProbeRecoveredRow(ctx, request, id));
  if (probe != RowProbe::kUnknown) {
    NoteProbed(ctx, id, probe == RowProbe::kGone);
  }
  return probe;
}

// At a start after an unclean shutdown: the rows that were dirty (a
// mutation's phase 1, or a write, since the last sync point) may stand for
// objects their mutation removed, if the crash fell between its backing
// syscall and its phase 3 (formal/known_bugs/lifetime_crash_before_settle,
// step 12.4b): no name leads to them any more (RecoverDirty made every
// name of a dirty inode unknown, so none has a present dentry), and their
// nlink column is not 0, so ForgetUnnamedRows keeps them. Each is probed by
// handle: with no link left its row goes, directories included; any other keeps
// its row, its attributes unknown since RecoverDirty, for the next access to
// read (a refresh here would be a fill outside any request).
// Bounded by the dirty set. It needs the source's mount fd
// (open_by_handle_at's), so Startup runs it after InitRoot, never StartRun
// (review of 12.4b: run before it, every probe failed).
//
// The rows stay in the dirty set (RecoverDirty keeps them), probed or not,
// until the first sync point's syncfs and ClearDirty: the crashed run's
// backing changes may not be durable yet, and a power loss before that
// syncfs must find them dirty (step 12.6b). So a crash during the probe
// leaves the rows not yet probed to the next start
// (formal/known_bugs/lifetime_probe_list_in_memory: before, it lost them).
// Best effort, as the sweep: a row left behind only costs a probe later.
//
// Returns the rows found alive (the root, which is not probed, included), for
// the re-read.
std::vector<InodeId> ProbeRecoveredRows(Context &ctx, Request &request,
                                        std::span<const InodeId> dirty)
    ABSL_EXCLUSIVE_LOCKS_REQUIRED(kMayWaitForDisk) {
  std::vector<InodeId> alive;
  int64_t gone = 0;
  int64_t unknown = 0;
  int64_t failed = 0;
  for (InodeId id : dirty) {
    absl::StatusOr<std::optional<RowProbe>> probe =
        ProbeListedRow(ctx, request, id);
    if (!probe.ok()) {
      ++failed;
      // The summary below counts them all; a few lines say why.
      LOG_FIRST_N(ERROR, 10)
          << "could not probe recovered inode " << id
          << " (its row stays, dirty until the next sync point): "
          << probe.status();
      continue;
    }
    if (!probe->has_value()) continue;
    switch (**probe) {
      case RowProbe::kAlive:
        alive.push_back(id);
        break;
      case RowProbe::kGone:
        ++gone;
        break;
      case RowProbe::kUnknown:
        ++unknown;
        break;
    }
  }
  // Model: ProbesDone (formal/dcfs.tla), and lifetime.tla's ProbesDone.
  ctx.events->RecoveryDone(ctx);
  if (!dirty.empty()) {
    LOG(INFO) << "recovery: probed " << dirty.size() << " recovered rows, "
              << gone << " gone, " << failed << " could not be probed";
  }
  if (unknown > 0) {
    LOG(WARNING)
        << "recovery: kept " << unknown
        << " rows whose handles answer ESTALE: their objects are gone, "
           "or cannot be read";
  }
  if (gone > 0) {
    LOG(WARNING) << "forgot " << gone
                 << " rows of objects removed by mutations the last run's "
                    "end cut short";
  }
  return alive;
}

// Puts `ids` in the order of their backing inode numbers, in which a start
// reads them: on a disk that is mostly the order of the inodes. For the disk's
// arm alone, so an id whose row went, or cannot be read, may stand anywhere:
// what reads it next says so.
void OrderByPlace(Context &ctx, std::vector<InodeId> &ids) {
  std::vector<std::pair<uint64_t, InodeId>> placed;
  placed.reserve(ids.size());
  for (InodeId id : ids) {
    absl::StatusOr<CachedAttr> row = GetAttr(ctx, id);
    placed.emplace_back(row.ok() ? row->backing_ino : 0, id);
  }
  absl::c_sort(placed);
  absl::c_transform(placed, ids.begin(),
                    [](const auto &entry) { return entry.second; });
}

}  // namespace

absl::Status LateClose(Context &ctx, Request &request, InodeId id,
                       bool rebooted) {
  // A mutation's row is the recovery's own (RecoverDirty made it unknown, a
  // sync point clears it): the close only ends the hold.
  ASSIGN_OR_RETURN(bool mutation, HasMutationMark(ctx, id));
  // After a power loss (`rebooted`) the backing's state is all on its disk
  // (formal/dcfs_steps.tla, PowerLoss: only what BCrash allows survives),
  // so nothing the hold left can be lost later: the hold ends, the
  // attributes stay unknown, no mark, no backing read (the model's
  // LateCloseCode); the start's re-read makes them known
  // (RereadRecovered). That holds
  // where the filesystem honours flushes (ext4, xfs, btrfs: journal or
  // commit replay behind barriers); nobarrier or a VM disk with
  // cache=unsafe breaks it, as it breaks every durability claim of dcfs.
  if (rebooted || mutation) {
    return ctx.db.Transaction([&] { return EndHold(ctx, id); });
  }
  // On the same boot: what the last release would have recorded
  // (FillReleasedAttrs's DecideReleaseRecord; CloseRow, CloseClean), from
  // a statx by handle, which can read the disk: the daemon's held
  // descriptor died with it, and once the dead mount's holder has exited
  // the backing inode may have been evicted.
  CacheFill snapshot = BeginFill(ctx);
  absl::StatusOr<struct statx> stx = StatNode(ctx, request, id);
  if (!stx.ok()) {
    // The row, not the error, says whether the object is gone: StatNode
    // forgot it, and the held_inodes row with it (ON DELETE CASCADE), or it
    // went since the list was read. Nothing is left to record then.
    if (absl::IsNotFound(GetAttr(ctx, id).status())) return absl::OkStatus();
    LOG(WARNING) << "the start's late close of inode " << id
                 << " could not read it, so its attributes stay unknown and "
                    "its row dirty: "
                 << stx.status();
  }
  ReleaseRecord record =
      DecideReleaseRecord(ctx, id, snapshot, stx.ok() ? &*stx : nullptr);
  return ctx.db.Transaction([&]() -> absl::Status {
    if (record.fill) RETURN_IF_ERROR(WriteAttrs(ctx, id, *stx));
    if (!record.clean) {
      RETURN_IF_ERROR(MarkAtimeDirty(ctx, id));
      // A mark after a clean shutdown (a hold a dead mount kept through
      // it): the database stops saying clean in the same commit.
      RETURN_IF_ERROR(SetCleanShutdown(ctx.db, false));
    }
    return EndHold(ctx, id);
  });
}

namespace {

// Why a start after a clean stop recovers its dirty rows instead of carrying
// them (StartRun): a reboot, another instance of the backing filesystem, or
// else a live dead connection.
std::string_view WhyACleanStopsRowsAreRecovered(bool rebooted,
                                                bool same_instance) {
  if (rebooted) return "the machine rebooted meanwhile";
  if (!same_instance) {
    return "the backing filesystem was mounted again meanwhile";
  }
  return "a FUSE connection of an earlier run lives";
}

std::vector<InodeId> IdsOf(std::span<const HeldRow> held) {
  std::vector<InodeId> ids;
  ids.reserve(held.size());
  for (const HeldRow &row : held) ids.push_back(row.id);
  return ids;
}

// Adds the files the last run left held (`held`), whose attributes are
// unknown whatever their dirty rows, to rows.accessed: each once, and none
// of rows.mutated, which are read again whole. All in inode order. (A
// written file whose mutation row a sync point cleared is among them by its
// written hold alone: rows F3014, F3056.)
void AddHeld(std::span<const HeldRow> held, RowsToRecover &rows) {
  std::vector<InodeId> unknown;
  absl::c_set_union(rows.accessed, IdsOf(held), std::back_inserter(unknown));
  rows.accessed.clear();
  absl::c_set_difference(unknown, rows.mutated,
                         std::back_inserter(rows.accessed));
}

// The start's late close of the written holds the last run left, with no
// mapping left (formal/dcfs_steps.tla, WrittenCloseCode), in one
// transaction. Reads nothing: the attributes and capability are unknown
// already (WrittenUnknown). On the same boot a mapping's stores since the
// last sync point may not be on the disk yet, so each row is marked an
// unseen store's (a mutation's row stays one); after a power loss what the
// backing has is durable. A stop that leaves a written hold is clean, so a
// start that trusts it comes here too: it distrusts these files alone.
absl::Status CloseWrittenHolds(Context &ctx, std::span<const InodeId> ids,
                               bool rebooted) {
  if (ids.empty()) return absl::OkStatus();
  return ctx.db.Transaction([&]() -> absl::Status {
    for (InodeId id : ids) {
      if (!rebooted) RETURN_IF_ERROR(MarkUnseenStore(ctx, id));
      RETURN_IF_ERROR(EndHold(ctx, id));
    }
    return absl::OkStatus();
  });
}

// The holds the last run left, each closed now, with no connection of it
// alive: no open or mapping of it is left. An open's hold by LateClose,
// through the source's mount fd (Startup registers it first), the written
// holds by CloseWrittenHolds. A failure fails the start before it writes its
// boot id, so the next start still knows whether the machine rebooted
// (formal/MC_atime_reboot_crash.cfg).
absl::Status CloseHolds(Context &ctx, Request &request,
                        std::span<const HeldRow> held, bool rebooted)
    ABSL_EXCLUSIVE_LOCKS_REQUIRED(kMayWaitForDisk) {
  std::vector<InodeId> written;
  for (const HeldRow &row : held) {
    if (row.written) {
      written.push_back(row.id);
      continue;
    }
    RETURN_IF_ERROR(LateClose(ctx, request, row.id, rebooted))
        << "the late close of inode " << row.id << ", held when the last "
        << "run ended";
  }
  RETURN_IF_ERROR(CloseWrittenHolds(ctx, written, rebooted))
      << "the late close of " << written.size() << " written file(s)";
  return absl::OkStatus();
}

// Forgets the rows whose last release never came (review L5; ForgetUnnamedRows)
// and returns how many. At every start, clean or not: a DESTROY with an
// unlinked file still open for reading ends in a clean shutdown
// (formal/known_bugs/lifetime_destroy_with_open_files, step 12.4b); the partial
// index keeps it from reading the whole table. Best effort: a row left behind
// only costs a re-probe, so a failure is logged and startup goes on.
int64_t SweepUnnamedRows(Context &ctx) {
  absl::StatusOr<int64_t> forgotten = ForgetUnnamedRows(ctx);
  if (forgotten.ok()) return *forgotten;
  LOG(WARNING) << "could not forget the rows of unnamed or unlinked "
                  "files left by the last run (they stay until a probe "
                  "finds them gone): "
               << forgotten.status();
  return 0;
}

// The names that cache_state.closed_mountpoints has, and whether another was
// taken out on the boot of the last start.
struct ClosedMountpoints {
  absl::btree_set<std::string> names;
  bool taken_out = false;
  // Of v0.3.0, which recorded what is below a name as anything else. If `names`
  // is empty, it may still have had one, whose row it did not find.
  bool unguarded = false;
};

// The record's form: a '.' if a name was taken out; then a '/', and one after
// each name. Or v0.3.0's: the names' rows, with a ',' between; empty for none.
constexpr char kTakenOut = '.';

std::string FormatClosedMountpoints(const ClosedMountpoints &closed) {
  std::string record = closed.taken_out ? std::string(1, kTakenOut) : "";
  record += '/';
  for (const std::string &name : closed.names) {
    absl::StrAppend(&record, name, "/");
  }
  return record;
}

// `ids`, v0.3.0's record. A row that has no name any more leads nowhere, so its
// name is not missed.
absl::StatusOr<ClosedMountpoints> ClosedByIds(Context &ctx,
                                              std::string_view ids) {
  ClosedMountpoints closed;
  closed.unguarded = true;
  for (std::string_view text : absl::StrSplit(ids, ',')) {
    InodeId id = 0;
    if (!absl::SimpleAtoi(text, &id)) {
      return InvalidArgumentErrorBuilder()
             << "Corrupt cache: cache_state.closed_mountpoints is "
             << EscapeBytes(ids);
    }
    ASSIGN_OR_RETURN(std::optional<NamedIn> named, PresentName(ctx, id));
    if (named.has_value() && named->parent == kRootInode) {
      closed.names.insert(std::move(named->name));
    }
  }
  return closed;
}

absl::StatusOr<ClosedMountpoints> ReadClosedMountpoints(Context &ctx) {
  ASSIGN_OR_RETURN(std::string record, GetClosedMountpoints(ctx.db));
  std::string_view rest = record;
  ClosedMountpoints closed;
  closed.taken_out =
      absl::ConsumePrefix(&rest, std::string_view(&kTakenOut, 1));
  closed.unguarded = record.empty();
  if (closed.unguarded) return closed;
  if (!rest.starts_with('/')) return ClosedByIds(ctx, record);
  for (std::string_view name : absl::StrSplit(rest, '/', absl::SkipEmpty())) {
    closed.names.emplace(name);
  }
  return closed;
}

// What a start does for mountpoints= before it reads anything (formal/
// names_below.tla, rule B, and `since`): forgets what may be below one of the
// last start's names or of its own, if it has one that is new, or doubts where
// an object is, having to recover it. Returns the record for the next start,
// for the transaction that ends this one's: until then it is all done again.
absl::StatusOr<std::string> ForgetForMountpoints(Context &ctx, Request &request,
                                                 bool rebooted)
    ABSL_EXCLUSIVE_LOCKS_REQUIRED(kMayWaitForDisk) {
  MountpointNames &mountpoints = ctx.mountpoints;
  ASSIGN_OR_RETURN(ClosedMountpoints last, ReadClosedMountpoints(ctx));
  ClosedMountpoints now;
  absl::c_set_difference(mountpoints.names, mountpoints.subvolumes,
                         std::inserter(now.names, now.names.end()));
  now.taken_out =
      (last.taken_out && !rebooted) || !absl::c_includes(now.names, last.names);
  bool added = last.unguarded || !absl::c_includes(last.names, now.names);
  absl::btree_set<std::string> either = now.names;
  either.insert(last.names.begin(), last.names.end());
  if (last.unguarded) {
    // Once in a cache's life: no power loss undoes any more what was changed
    // below a name of v0.3.0's, which is read again without a mark. No sync
    // vouches for that on a read-only source: after a disk error the changes
    // may be in memory alone. So what is read again there gets a mark.
    ASSIGN_OR_RETURN(bool has_rows, HasRowBelowRoot(ctx));
    if (has_rows && ctx.source_read_only_at_start) {
      now.taken_out = true;
    } else if (has_rows) {
      RETURN_IF_ERROR(SyncEveryBacking(ctx, request))
          << "the sync an update owes";
    }
  }
  bool forget = added;
  if (!forget && !either.empty()) {
    ASSIGN_OR_RETURN(forget, HasDoubtedRow(ctx));
  }
  if (forget) {
    ASSIGN_OR_RETURN(std::vector<InodeId> rows,
                     ListNotShownOutside(ctx, either));
    RETURN_IF_ERROR(ForgetSides(ctx, rows));
    LOG(INFO) << "mountpoints: " << rows.size()
              << " cached rows may be below a name, or may have been; they are "
                 "read again when used";
  }
  // Startup runs before any request can take an answer snapshot.
  mountpoints.taken_out = now.taken_out;
  return FormatClosedMountpoints(now);
}

// Forgets what SOURCE's mount shows by its id mapping, unless that is known to
// be as at the last start, and the ids shown for what it does not map are too.
// Where the kernel does not show the maps, it is if the mount is the same one:
// no one can change the mapping of an attached mount
// (fs/namespace.c:can_idmap_mount, Linux v6.18). That vouches for the owners
// only as the last start looked at their mapping too, which v0.3.0 did not.
// Pinned: MountIdFactsTest.AnAttachedMountsIdMappingCannotChange
absl::Status ForgetOwnersMappedOtherwise(Context &ctx, bool first_start,
                                         bool same_mount)
    ABSL_EXCLUSIVE_LOCKS_REQUIRED(kMayWaitForDisk) {
  if (first_start) return absl::OkStatus();  // Nothing is cached.
  bool shown = ctx.mounts.source_id_map() != kIdMapNotShown;
  ASSIGN_OR_RETURN(std::optional<std::string> last, GetSourceIdMap(ctx.db));
  if (last == IdMapRecord(ctx.mounts.source_id_map(), ctx.overflow_ids) &&
      (shown || same_mount)) {
    return absl::OkStatus();
  }
  LOG(INFO) << "SOURCE's mount is not known to map ids as at the last start: "
               "owners, groups and xattrs are read again when used";
  // A start that ends before it records its own mapping leaves it all to the
  // next.
  WriteLock lock(ctx.cache);
  return lock.db().Transaction([&]() -> absl::Status {
    RETURN_IF_ERROR(ForgetEveryOwner(ctx));
    return ForgetSourceIdMap(lock.db());
  });
}

// How many of the objects a killed run was changing the log names at a start.
constexpr int kLateObjectsNamed = 3;

// Says what a killed run's last request may still change, once SOURCE can be
// read. After a second kill that is also all that was made there in between.
void LogLateObjects(Context &ctx, Request &request,
                    const HiddenFiles &hidden_files)
    ABSL_EXCLUSIVE_LOCKS_REQUIRED(kMayWaitForDisk) {
  int64_t changed = absl::c_count_if(hidden_files.late(), [](const auto &late) {
    return late.second.changed;
  });
  if (changed == 0) return;
  LOG(WARNING) << "a run was killed during a change that the NFS server may "
                  "still do: dcfs caches nothing of "
               << changed << " objects until this machine has booted";
  int named = 0;
  for (const auto &[handle, late] : hidden_files.late()) {
    if (!late.changed) continue;
    if (++named > kLateObjectsNamed) return;
    BackingCall(ctx, request, "open_by_handle_at");
    absl::StatusOr<FileDescriptor> fd = handle.OpenQuietly(ctx.mounts, O_PATH);
    absl::StatusOr<std::string> path =
        fd.ok() ? syscalls::readlink(ProcFdPath(*fd)) : fd.status();
    LOG(WARNING) << "one of them is "
                 << (path.ok() ? EscapeBytes(*path) : path.status().ToString())
                 << ", inode number " << late.ino;
  }
}

// Without its mark (dcfs/cache_mark.h) the cache may lack the record of a file
// that a program had open for reading: the kernel read it with no request and
// moved its access time, on SOURCE's disk or not yet. So no file's attributes
// are known, and SOURCE is synced before the cache records any (InitRoot).
// With a dead connection that may still read (`dead_open`), this goes on
// (Context::files_unseen; formal/full_cache.tla, Start). The mark stays away
// until this is durable (DirCacheFS::RemakeMark), so a start that ends early
// leaves it all to the next.
absl::Status ForgetUnrecordedReads(Context &ctx, bool dead_open)
    ABSL_EXCLUSIVE_LOCKS_REQUIRED(kMayWaitForDisk) {
  // Startup runs before any request can take an answer snapshot.
  ctx.files_unseen = false;
  if (ctx.mark == nullptr) return absl::OkStatus();
  ASSIGN_OR_RETURN(bool there, ctx.mark->IsThere());
  if (there) return absl::OkStatus();
  ctx.files_unseen = dead_open;
  LOG(WARNING) << "the last run read files that it could not record, as the "
                  "cache's disk was full: the attributes of every file are "
                  "read again when used";
  WriteLock lock(ctx.cache);
  return lock.db().Transaction([&]() -> absl::Status {
    RETURN_IF_ERROR(ForgetEveryFilesAttrs(ctx));
    return SetSyncOwed(lock.db(), true);
  });
}

// A cache knows nothing of a write that failed before it was made: the kernel
// has told of it, and goes on showing what the disk does not have, and the sync
// that the cache owed may have said nothing (formal/writeback.tla, NewCache).
// Another boot shows the disk; another mount on the same boot may show either.
absl::Status ForgetAFreshCache(Context &ctx, bool same_instance)
    ABSL_EXCLUSIVE_LOCKS_REQUIRED(kMayWaitForDisk) {
  if (same_instance) return absl::OkStatus();
  ASSIGN_OR_RETURN(bool fresh, GetMadeOnBoot(ctx.db));
  if (!fresh) return absl::OkStatus();
  {
    WriteLock lock(ctx.cache);
    RETURN_IF_ERROR(ForgetEverySide(ctx));
  }
  LOG(INFO) << "the cache was made on the last boot, or over another mount of "
               "SOURCE: its rows are read again when used";
  return absl::OkStatus();
}

LastRun HowItEnded(bool unclean, bool rebooted) {
  if (rebooted) return LastRun::kAnotherBoot;
  return unclean ? LastRun::kDied : LastRun::kStopped;
}

// What the server may still change of the last run's, whose rows `mutated` have
// a mark, and of those before it.
absl::Status FindLateObjects(Context &ctx, LastRun last,
                             std::span<const InodeId> mutated) {
  if (!ctx.hidden_files.has_value()) return absl::OkStatus();
  if (last == LastRun::kDied) {
    RETURN_IF_ERROR(NoteLateObjects(ctx, *ctx.hidden_files, mutated));
  }
  return FindLateRows(ctx, *ctx.hidden_files);
}

// Another instance of the backing filesystem than the last run's, if there was
// one, may have brought back what that run saw removed.
absl::Status DoubtUnlinkedAfter(Context &ctx, bool had_last_run,
                                bool same_instance) {
  if (!had_last_run || same_instance) return absl::OkStatus();
  return DoubtUnlinkedRows(ctx);
}

}  // namespace

std::string IdMapRecord(const SourceIdMap &id_map, const OverflowIds &shown) {
  if (id_map.empty()) return "";
  return absl::StrCat(id_map, "\nunmapped shown as ", shown.uid, " ",
                      shown.gid);
}

absl::StatusOr<RowsToRecover> StartRun(Context &ctx, Request &request,
                                       std::string_view boot_id,
                                       uint64_t mount_id,
                                       bool dead_connection_lives) {
  // Model: Crash (after an unclean shutdown) and Restart.
  ctx.events->RunStarting(ctx);
  ctx.source_mount_id = mount_id;
  // Startup runs before any request can take an answer snapshot.
  ASSIGN_OR_RETURN(ctx.unnamed_rows, GetUnnamedRows(ctx.db));
  ASSIGN_OR_RETURN(bool clean, GetCleanShutdown(ctx.db));
  ASSIGN_OR_RETURN(std::optional<std::string> last_boot_id, GetBootId(ctx.db));
  ASSIGN_OR_RETURN(std::optional<uint64_t> last_mount_id, GetMountId(ctx.db));
  const bool unclean = !clean;
  const bool rebooted = last_boot_id.has_value() && *last_boot_id != boot_id;
  // The same instance of the backing filesystem as the last run's: the same
  // boot, and the same unique mount id of SOURCE's mount (a mount keeps its
  // superblock, and no id comes twice in a boot:
  // test/qemu/guest/kernel_facts_mount_id_test.cc). A fresh database has
  // neither, and nothing to carry.
  bool same_instance = last_boot_id == boot_id && last_mount_id == mount_id;
  // After a clean stop on the same instance, with no dead connection that
  // could still change a row's object, the start is as if dcfs had never
  // stopped (formal/dcfs_steps.tla, StartTrusts): the cache holds what that
  // instance shows, so the dirty rows are carried as they are and nothing is
  // forgotten or probed. Neither the stop nor the start syncs: a change the
  // instance never made durable is lost only when another instance or boot
  // shows its disk, and then the rows are recovered
  // (known_bugs/start_trusts_new_instance, start_trusts_after_reboot), as
  // they are when a dead connection lives (DeadOpenRow).
  bool carries = same_instance && !dead_connection_lives;
  bool trusted = clean && carries;
  // After a crash of the daemon alone, so on the same terms but the stop's,
  // the start recovers only the rows the crashed run touched: the ones it
  // carried from an orderly stop and never marked again are what that stop
  // left, and so are their objects (dcfs_steps.tla, CarriedAcross). So a
  // crash of a run that wrote nothing costs its start no disk read.
  if (!carries) RETURN_IF_ERROR(UncarryDirty(ctx));
  // Before ForgetUnrecordedReads, which makes a cache with rows owe one.
  ASSIGN_OR_RETURN(bool made_now, GetSyncOwed(ctx.db));
  RETURN_IF_ERROR(ForgetOwnersMappedOtherwise(
      ctx, /*first_start=*/!last_boot_id.has_value(), same_instance));
  // A dead connection of this cache lives (formal/dcfs_steps.tla,
  // DeadConnectionMayLive): every file open when a run ended may still be
  // read or written through its dead mount, so RecoverDirty makes each such
  // row a mutation's with its held_inodes row, durably (DeadOpenRow), and
  // this run keeps them unknown until every such connection has gone
  // (Context::dead_held; DirCacheFS::CheckDeadConnections). None of an
  // earlier boot lives: a connection that seems to (its number's directory
  // in fusectl) is another mount's, and the held_mounts rows go below.
  bool dead_open = dead_connection_lives && !rebooted;
  RETURN_IF_ERROR(ForgetUnrecordedReads(ctx, dead_open));
  // What the start probes (ProbeRecoveredRows) and reads again
  // (RereadRecovered) once the mount fds exist: nothing of the rows it
  // carries.
  RowsToRecover rows;
  if (!trusted) {
    ASSIGN_OR_RETURN(rows, ListRowsToRecover(ctx));
    ASSIGN_OR_RETURN(rows.names, ListNamesToForget(ctx, dead_open));
  }
  // Before the recovery makes the attributes of every such row unknown.
  LastRun last = HowItEnded(unclean, rebooted);
  RETURN_IF_ERROR(FindLateObjects(ctx, last, rows.mutated));
  int64_t recovered = 0;
  if (trusted) {
    ASSIGN_OR_RETURN(recovered, CarryDirty(ctx));
  }
  // Before the recovery forgets the names that this goes by.
  ASSIGN_OR_RETURN(std::string mountpoints,
                   ForgetForMountpoints(ctx, request, rebooted));
  RETURN_IF_ERROR(ForgetAFreshCache(ctx, same_instance));
  if (!trusted) {
    ASSIGN_OR_RETURN(recovered, RecoverDirty(ctx, dead_open));
  }
  ASSIGN_OR_RETURN(std::vector<HeldRow> held, ListHeld(ctx));
  // A start that trusts reads the files held for reading at their late
  // closes below, and of a written file nothing: its first access does.
  if (!trusted) AddHeld(held, rows);
  if (dead_open) {
    // Every hold an open's now (RecoverDirty: DeadOpenRow), a written
    // hold's included: a mapping that outlived the last run may be what
    // keeps the connection alive (row F3014).
    std::vector<InodeId> ids = IdsOf(held);
    // Startup runs before any request can take an answer snapshot.
    ctx.dead_held.insert(ids.begin(), ids.end());
    // Their rows drive no sync point (row F3020).
    RETURN_IF_ERROR(RecountDirty(ctx));
  } else {
    RETURN_IF_ERROR(CloseHolds(ctx, request, held, rebooted));
  }
  // Within one boot, whatever mount SOURCE is now, the superblock may be the
  // last run's: another mount of the device may have kept it, with its page
  // cache and the errors it has told (formal/writeback.tla, Remounts).
  rows.last_run_died = last == LastRun::kDied;
  RETURN_IF_ERROR(ReviseNeeds(ctx, last, same_instance));
  // Model: Recover (with its LateClose).
  ctx.events->Recovered(ctx);
  RETURN_IF_ERROR(
      DoubtUnlinkedAfter(ctx, last_boot_id.has_value(), same_instance));
  int64_t forgotten = SweepUnnamedRows(ctx);
  LOG(INFO) << "recovery: the last run ended "
            << (unclean ? "uncleanly" : "cleanly") << "; " << recovered
            << (trusted ? " dirty entries carried as they are (same boot and "
                          "instance of the backing filesystem), "
                        : " dirty entries made unknown, ")
            << forgotten << " rows of unnamed or unlinked files forgotten";
  if (unclean) {
    LOG(WARNING) << "the last run did not shut down cleanly ("
                 << (rebooted ? "the machine rebooted meanwhile: a crash or "
                                "power loss"
                              : "the daemon died; same boot")
                 << "); recovered " << recovered
                 << " dirty cache entries (their cached state will be "
                    "re-read from the backing filesystem)";
  } else if (!trusted && recovered > 0) {
    LOG(WARNING) << "the last run stopped cleanly, but "
                 << WhyACleanStopsRowsAreRecovered(rebooted, same_instance)
                 << "; recovered " << recovered
                 << " dirty cache entries (their cached state will be "
                    "re-read from the backing filesystem)";
  }
  {
    WriteLock lock(ctx.cache);
    RETURN_IF_ERROR(lock.db().Transaction(
        [&]() -> absl::Status {
          RETURN_IF_ERROR(SetCleanShutdown(lock.db(), false));
          if (rebooted) {
            // Every row is of an earlier boot (this run's mount comes later).
            ASSIGN_OR_RETURN(std::vector<uint32_t> mounts,
                             ListHeldMounts(lock.db()));
            for (uint32_t number : mounts) {
              RETURN_IF_ERROR(RemoveHeldMount(lock.db(), number));
            }
          }
          if (made_now) {
            RETURN_IF_ERROR(SetMadeOnBoot(lock.db(), boot_id));
          } else if (rebooted) {
            RETURN_IF_ERROR(SetMadeOnBoot(lock.db(), std::nullopt));
          }
          RETURN_IF_ERROR(SetBootId(lock.db(), boot_id));
          RETURN_IF_ERROR(SetMountId(lock.db(), mount_id));
          RETURN_IF_ERROR(SetSourceIdMap(
              lock.db(),
              IdMapRecord(ctx.mounts.source_id_map(), ctx.overflow_ids)));
          return SetClosedMountpoints(lock.db(), mountpoints);
        },
        sqlite3::Durability::kSync));
  }
  // No row an earlier run left drives a sync point, so that a start wakes no
  // disk; the next change's point clears them too (russ, 2026-12-22: "we're
  // allowed to have dirty sets that live indefinitely").
  RETURN_IF_ERROR(SetDriving(ctx, {}));
  // Model: StartRun.
  ctx.events->RunStarted(ctx);
  ctx.events->CheckRunStarting(ctx);
  return rows;
}

absl::Status ChangeOverflowIds(Context &ctx, const AllAnswerMark &,
                               const OverflowIds &now) {
  LOG(INFO) << "kernel.overflowuid and kernel.overflowgid are now " << now.uid
            << " and " << now.gid
            << ": owners, groups and xattrs are read again when used";
  RETURN_IF_ERROR(ctx.db.Transaction([&]() -> absl::Status {
    RETURN_IF_ERROR(ForgetEveryOwner(ctx));
    return SetSourceIdMap(ctx.db, IdMapRecord(ctx.mounts.source_id_map(), now));
  }));
  ctx.overflow_ids = now;
  ctx.owner_is_mapped.clear();
  return absl::OkStatus();
}

namespace {

// kDataLoss if the filesystem tells that a write may have failed before the
// cache was made; any other error if it can tell and gave no answer.
absl::Status NoWriteFailedBefore(Context &ctx, Request &request)
    ABSL_EXCLUSIVE_LOCKS_REQUIRED(kMayWaitForDisk) {
  if (!ctx.filesystem.tells_of_failed_writes) return absl::OkStatus();
  ASSIGN_OR_RETURN(const FileDescriptor *source, ctx.mounts.Get());
  bool writable = !ctx.source_read_only_at_start;
  BackingCall(ctx, request, "openat");
  if (!writable || !ctx.mounts.source_is_idmapped()) {
    return AskForFailedWrites(ctx.filesystem, *source, writable);
  }
  // An idmapped mount may map no id to dcfs's own, which then makes no file
  // (fs/namei.c:vfs_tmpfile, Linux v6.18).
  // Read, not pinned: over such a mount dcfs would only not be told.
  if (ctx.proc == nullptr) {
    return FailedPreconditionErrorBuilder() << "no /proc to find its mount in";
  }
  ASSIGN_OR_RETURN(FileDescriptor unmapped,
                   OpenUnmapped(*ctx.proc, *source, MountFor::kWriting));
  return AskForFailedWrites(ctx.filesystem, unmapped, writable);
}

// The sync that a fresh database owes (cache_state.sync_owed, which every fresh
// database starts with: migrate.cc, CreateSchema), and one that may lack a
// record of what was read (ForgetUnrecordedReads): each backing filesystem
// synced and checked as a sync point's (SyncEveryBacking), before
// the start caches anything (InitRoot), then the debt cleared durably. A
// failure fails the start and leaves the debt for the next. If a write may have
// failed that somebody was told of before, the cache is read again after the
// next boot (made_on_boot, StartRun). If the filesystem gives no answer it is
// kept, as a sound one may give none (docs/design.md).
absl::Status SyncIfOwed(Context &ctx, Request &request) {
  ASSIGN_OR_RETURN(bool owed, GetSyncOwed(ctx.db));
  if (!owed) return absl::OkStatus();
  RETURN_IF_ERROR(SyncEveryBacking(ctx, request)) << "the sync the start owes";
  absl::Status asked = NoWriteFailedBefore(ctx, request);
  bool doubted = absl::IsDataLoss(asked);
  if (doubted) {
    LOG(WARNING) << "a write to SOURCE's filesystem may have failed before "
                    "this cache was made, so it is read again after the next "
                    "reboot: "
                 << asked;
  } else if (!asked.ok()) {
    LOG(WARNING) << "SOURCE's filesystem did not say whether a write failed "
                    "before this cache was made: "
                 << asked;
  }
  {
    WriteLock lock(ctx.cache);
    RETURN_IF_ERROR(lock.db().Transaction(
        [&]() -> absl::Status {
          RETURN_IF_ERROR(SetSyncOwed(lock.db(), false));
          if (!doubted) return SetMadeOnBoot(lock.db(), std::nullopt);
          return absl::OkStatus();
        },
        sqlite3::Durability::kSync));
  }
  LOG(INFO) << "startup: synced the backing once, before the cache records "
               "anything";
  return absl::OkStatus();
}

// 1 if `status` failed, logged as the re-read of `what` of inode `id`; else
// 0. Bounded by the re-read set, as the probe's lines.
int64_t RereadFailed(InodeId id, std::string_view what,
                     const absl::Status &status) {
  if (status.ok()) return 0;
  LOG(WARNING) << "recovery: could not re-read the " << what << " of inode "
               << id
               << " (left unknown, as the recovery left it, for an access to "
                  "read): "
               << status;
  return 1;
}

// The re-read of the attributes of `id` if they are unknown: how many parts
// failed (logged), as RereadXattrs.
int64_t RereadAttrs(Context &ctx, Request &request, InodeId id)
    ABSL_EXCLUSIVE_LOCKS_REQUIRED(kMayWaitForDisk) {
  absl::StatusOr<CachedAttr> row = GetAttr(ctx, id);
  if (row.ok() && row->valid) return 0;
  // A removed file that was held: the start swept its row.
  if (absl::IsNotFound(row.status())) return 0;
  return RereadFailed(id, "attributes", RefreshAttrs(ctx, request, id));
}

// The re-read of the xattrs of `id` if the set is incomplete.
int64_t RereadXattrs(Context &ctx, Request &request, InodeId id)
    ABSL_EXCLUSIVE_LOCKS_REQUIRED(kMayWaitForDisk) {
  absl::StatusOr<std::optional<std::vector<std::string>>> xattrs =
      ListXattrs(ctx, id);
  if (xattrs.ok() && xattrs->has_value()) return 0;
  return RereadFailed(id, "xattrs", RefreshXattrs(ctx, request, id));
}

// The most names whose rows a start records in one commit: what it holds of
// them until then (a name's xattrs are 64 KiB at most, and its object is open)
// is bounded so. chosen: a commit writes some ten pages however little it
// records, so that more names in one gain nothing, and half the descriptors
// that a process gets by default (1024) are enough for them.
constexpr size_t kNamesOfOneCommit = 512;

// ResolveNames for each of the unknown `names` of `dir`, whose names are read.
// Counts those that failed (logged) in `failed`. One that fails keeps none of
// the others back; an error if the directory did.
absl::Status RereadEach(Context &ctx, Request &request, InodeId dir,
                        std::span<const std::string> names, int64_t &failed)
    ABSL_EXCLUSIVE_LOCKS_REQUIRED(kMayWaitForDisk) {
  while (!names.empty()) {
    ASSIGN_OR_RETURN(
        ResolvedNames resolved,
        ResolveNames(ctx, request, dir,
                     names.first(std::min(names.size(), kNamesOfOneCommit)),
                     /*has_entry=*/false));
    size_t done = resolved.results.size();
    if (!resolved.stopped.ok()) {
      failed +=
          RereadFailed(dir, absl::StrCat("name ", EscapeBytes(names[done])),
                       resolved.stopped);
      ++done;
    }
    names = names.subspan(done);
  }
  return absl::OkStatus();
}

// The re-read of the unknown `names` of `dir`: how many failed (logged), and 1
// if the directory did. In a frame of its own (ProtocolEvents::RereadBegin): to
// the model a readdir that resolves them on its way.
int64_t RereadNamesOf(Context &ctx, Request &request, InodeId dir,
                      std::span<const std::string> names)
    ABSL_EXCLUSIVE_LOCKS_REQUIRED(kMayWaitForDisk) {
  int64_t failed = 0;
  Scope scope(*ctx.events, ctx, &ProtocolEvents::RereadBegin,
              &ProtocolEvents::RereadEnd, dir, Op::kReaddir);
  absl::Status resolved = RereadEach(ctx, request, dir, names, failed);
  if (resolved.ok()) ctx.events->ListChecked(ctx, dir, true);
  int64_t directory_failed =
      RereadFailed(dir, "names", scope.Finish(std::move(resolved)));
  return failed + directory_failed;
}

// The unknown names of `dir` from `cursor`, which it moves behind them: as many
// as a start records in one commit.
absl::StatusOr<std::vector<std::string>> NextUnknownNames(Context &ctx,
                                                          InodeId dir,
                                                          int64_t &cursor) {
  ASSIGN_OR_RETURN(std::vector<UnknownRow> rows,
                   ListUnknownRows(ctx, dir, cursor, kNamesOfOneCommit));
  std::vector<std::string> names;
  names.reserve(rows.size());
  for (UnknownRow &row : rows) names.push_back(std::move(row.name));
  if (!rows.empty()) cursor = rows.back().cursor;
  return names;
}

// Reads the next part of `dir`'s names, and then each unknown name from
// `cursor`, which it moves behind them: the names of a part come behind those
// that the cache had. Whether it was the last part. In a frame of its own, as
// RereadNamesOf's.
absl::StatusOr<bool> RereadPart(Context &ctx, Request &request, InodeId dir,
                                int64_t &cursor, int64_t &failed)
    ABSL_EXCLUSIVE_LOCKS_REQUIRED(kMayWaitForDisk) {
  ASSIGN_OR_RETURN(bool every_name, ListUntilComplete(ctx, request, dir));
  while (true) {
    ASSIGN_OR_RETURN(std::vector<std::string> names,
                     NextUnknownNames(ctx, dir, cursor));
    if (names.empty()) break;
    RETURN_IF_ERROR(RereadEach(ctx, request, dir, names, failed));
  }
  ctx.events->ListChecked(ctx, dir, true);
  return every_name;
}

// The re-read of the listing of `dir` and of all its names: how many failed
// (logged), and 1 if the directory did.
int64_t RereadListing(Context &ctx, Request &request, InodeId dir)
    ABSL_EXCLUSIVE_LOCKS_REQUIRED(kMayWaitForDisk) {
  int64_t failed = 0;
  int64_t cursor = 0;
  absl::StatusOr<bool> every_name = false;
  while (every_name.ok() && !*every_name) {
    Scope scope(*ctx.events, ctx, &ProtocolEvents::RereadBegin,
                &ProtocolEvents::RereadEnd, dir, Op::kReaddirplus);
    every_name = scope.Finish(RereadPart(ctx, request, dir, cursor, failed));
  }
  return failed + RereadFailed(dir, "listing", every_name.status());
}

// As RereadNamesOf, of a directory that is not listed: each as a lookup of it,
// which the trace has them as (a listing would read the directory). None if
// `dir` IsNeverRecorded, or its side cannot be told. If the directory itself
// cannot be opened, none is tried after the first.
int64_t RereadNamesAlone(Context &ctx, Request &request, InodeId dir,
                         std::span<const std::string> names)
    ABSL_EXCLUSIVE_LOCKS_REQUIRED(kMayWaitForDisk) {
  int64_t failed = RereadFailed(dir, "side", LookAtSide(ctx, request, dir));
  if (IsNeverRecorded(ctx, dir)) return failed;
  for (const std::string &name : names) {
    absl::Status read = LookupOrPopulate(ctx, request, dir, name).status();
    if (read.ok()) continue;
    absl::Status opened =
        OpenNode(ctx, request, dir, O_PATH | O_DIRECTORY).status();
    if (!opened.ok()) return failed + RereadFailed(dir, "names", opened);
    failed += RereadFailed(dir, absl::StrCat("name ", EscapeBytes(name)), read);
  }
  return failed;
}

// The re-read of the names of recovered objects, which the recovery made
// unknown: one probe each, which records the object's attributes, xattrs and
// target too. Not those in a directory of `rows.listed`, which is listed again.
int64_t RereadNames(Context &ctx, Request &request, const RowsToRecover &rows)
    ABSL_EXCLUSIVE_LOCKS_REQUIRED(kMayWaitForDisk) {
  int64_t failed = 0;
  for (const auto &[dir, unknown] : rows.names) {
    if (absl::c_binary_search(rows.listed, dir)) continue;
    if (IsNeverRecorded(ctx, dir)) continue;
    // The probe may have found the directory gone.
    if (absl::IsNotFound(GetAttr(ctx, dir).status())) continue;
    // An error is one that the names meet as well, and that is logged for them.
    absl::StatusOr<bool> listed = ChildrenComplete(ctx, dir);
    bool alone = listed.ok() && !*listed;
    failed += alone ? RereadNamesAlone(ctx, request, dir, unknown)
                    : RereadNamesOf(ctx, request, dir, unknown);
  }
  return failed;
}

// The re-read of the unknown names of the changed directory `dir`, which is not
// listed. None if it is no directory.
int64_t RereadUnlisted(Context &ctx, Request &request, InodeId dir)
    ABSL_EXCLUSIVE_LOCKS_REQUIRED(kMayWaitForDisk) {
  int64_t failed = 0;
  int64_t cursor = 0;
  while (true) {
    absl::StatusOr<std::vector<std::string>> names =
        NextUnknownNames(ctx, dir, cursor);
    if (!names.ok()) return failed + RereadFailed(dir, "names", names.status());
    if (names->empty()) return failed;
    failed += RereadNamesAlone(ctx, request, dir, *names);
  }
}

// What a recovering start forgot (`rows`, of whose mutated ones `alive` still
// exist), read at once while the disk is up (russ, 2026-12-22: "Your
// recommendation, the recovering start."), and no more. Names and listings
// first: their probes fill most rows, and only what is still unknown is then
// read by handle. Invariants: after RecoveryDone and before any request, so
// to the model the names of a directory are a readdir that resolves them
// (RereadNamesOf), each part of a listing one that probes the listed names too
// (RereadListing) and a refresh a getattr (GetattrWhole); rows kept for a dead
// connection stay unknown; best effort: a failed part stays unknown, no retry.
void RereadRecovered(Context &ctx, Request &request, const RowsToRecover &rows,
                     std::span<const InodeId> alive)
    ABSL_EXCLUSIVE_LOCKS_REQUIRED(kMayWaitForDisk) {
  int64_t failed = RereadNames(ctx, request, rows);
  for (InodeId id : alive) {
    bool listed = absl::c_binary_search(rows.listed, id);
    if (listed) {
      failed += RereadFailed(id, "side", LookAtSide(ctx, request, id));
    }
    if (IsNeverRecorded(ctx, id)) continue;
    failed += listed ? RereadListing(ctx, request, id)
                     : RereadUnlisted(ctx, request, id);
  }
  for (InodeId id : alive) {
    if (ctx.dead_held.contains(id)) continue;
    failed += RereadAttrs(ctx, request, id) + RereadXattrs(ctx, request, id);
  }
  for (InodeId id : rows.accessed) {
    if (ctx.dead_held.contains(id)) continue;
    failed += RereadAttrs(ctx, request, id);
  }
  LOG(INFO) << "recovery: re-read what it forgot of "
            << alive.size() + rows.accessed.size()
            << " entries while the disk is up, " << failed
            << " parts could not be read";
}

}  // namespace

namespace {

// Notes the row of each of the `mountpoints=` names, which it gets here if it
// has none: a directory's way to the root ends there (FindSide). A name that
// the cache has as absent was made on the backing since: that is forgotten, and
// its first look-up finds it.
absl::Status NoteMountpoints(Context &ctx,
                             const MountpointsOnBacking &mountpoints) {
  CacheFill snapshot = BeginFill(ctx);
  for (const auto &[name, on_backing] : mountpoints) {
    ASSIGN_OR_RETURN(LookupResult found, CachedLookup(ctx, kRootInode, name));
    if (found.kind == LookupResult::Kind::kNegative) {
      LOG(INFO) << "mountpoints: " << EscapeBytes(name)
                << " is a directory of SOURCE's root, which the cache had as "
                   "absent (made there while dcfs served the root): "
                   "forgetting that";
      RETURN_IF_ERROR(ForgetName(ctx, kRootInode, name));
    }
    // (0: no row.)
    if (found.id != 0) RETURN_IF_ERROR(NoteInRoot(ctx, name, found.id));
    if (!on_backing.has_value()) continue;
    ASSIGN_OR_RETURN(
        std::optional<InodeId> id,
        RowOfBackingObject(ctx, on_backing->handle, on_backing->backing_gen,
                           on_backing->stx));
    if (!id.has_value()) {
      // No mark (MarkBorn) where a crash has left the root's: the row says
      // nothing of the directory while its name is set, and the first record
      // that does comes with one (formal/names_below.tla, rules A and C).
      ASSIGN_OR_RETURN(
          UpsertResult row,
          UpsertInode(ctx, snapshot, on_backing->handle, on_backing->stx,
                      on_backing->backing_gen, StatOnDisk::kNotKnownToDiffer));
      RETURN_IF_ERROR(EnsureDirectory(ctx, row.id));
      id = row.id;
    }
    RETURN_IF_ERROR(NoteInRoot(ctx, name, *id));
  }
  return absl::OkStatus();
}

}  // namespace

absl::StatusOr<std::optional<int64_t>> ReadingWaits(Context &ctx, InodeId dir) {
  std::optional<int64_t> begun = ctx.interrupted_readings.EpochOf(dir);
  if (!begun.has_value()) return std::nullopt;
  ASSIGN_OR_RETURN(int64_t epoch, DirEpoch(ctx, dir));
  return epoch == *begun ? begun : std::nullopt;
}

absl::StatusOr<bool> ListUntilComplete(Context &ctx, Request &request,
                                       InodeId dir) {
  ASSIGN_OR_RETURN(bool complete, ChildrenComplete(ctx, dir));
  if (complete) return true;
  // Model: ReaddirStep (or the readdir's Arrive), going to the backing.
  ctx.events->ListChecked(ctx, dir, false);
  // Recorded or not, completeness is checked again: only that check may
  // vouch for the listing.
  ASSIGN_OR_RETURN(Populated populated, PopulateDirectory(ctx, request, dir));
  if (populated.cached && populated.waits) return false;
  ASSIGN_OR_RETURN(complete, ChildrenComplete(ctx, dir));
  if (complete) return true;
  // Model: ReaddirStep after the population.
  ctx.events->ListChecked(ctx, dir, false);
  return ProducedErrnoToStatus(
      EAGAIN, absl::StrCat("Directory ", dir,
                           " changed while being listed: its listing "
                           "could not be recorded"));
}

absl::Status Startup(Context &ctx, Request &request, FileDescriptor source_fd,
                     std::string_view boot_id, uint64_t mount_id,
                     bool dead_connection_lives,
                     const MountpointsOnBacking &mountpoints) {
  // The source's mount fd, for StartRun's late closes (by handle), before
  // InitRoot, which keeps this one and closes its own. The caller checked
  // that the cache is of the source's filesystem (main.cc, before Startup),
  // so the rows' handles are this one's.
  ASSIGN_OR_RETURN(FileDescriptor mount, syscalls::dup(source_fd));
  ctx.mounts.Set(std::move(mount));
  // Before StartRun too, whose sync for an update asks for it.
  BackingCall(ctx, request, "fstatvfs");
  ASSIGN_OR_RETURN(struct statvfs vfs, BackingFstatvfs(source_fd));
  ctx.source_read_only_at_start = (vfs.f_flag & ST_RDONLY) != 0;
  if (ctx.hidden_files.has_value()) {
    // Before StartRun has the cache say that its last run was on this boot.
    RETURN_IF_ERROR(ctx.hidden_files->BeginRun());
  }
  ASSIGN_OR_RETURN(RowsToRecover rows, StartRun(ctx, request, boot_id, mount_id,
                                                dead_connection_lives));
  RETURN_IF_ERROR(InitRoot(ctx, request, std::move(source_fd)));
  if (rows.last_run_died && FsyncTellsOnce(ctx, S_IFDIR)) {
    RETURN_IF_ERROR(MarkDirectoriesFailed(ctx));
  }
  // Before anything is read: what is below a name is told by its row.
  RETURN_IF_ERROR(NoteMountpoints(ctx, mountpoints));
  // Only at a start that recovered a row: a trusting one did not (the
  // spin-up ratchet's w38 to w41), though it may carry some.
  bool recovered = !rows.mutated.empty() || !rows.accessed.empty();
  ctx.rereading = recovered;
  // Before anything is read again: a link count is less the hidden names, and
  // not recorded of a file that the NFS client may have a name for.
  if (ctx.hidden_files.has_value()) {
    LogLateObjects(ctx, request, *ctx.hidden_files);
    RETURN_IF_ERROR(
        FindNamesOfEarlierRuns(ctx, request, *ctx.hidden_files, boot_id));
  }
  OrderByPlace(ctx, rows.mutated);
  OrderByPlace(ctx, rows.accessed);
  std::vector<InodeId> alive = ProbeRecoveredRows(ctx, request, rows.mutated);
  if (recovered) RereadRecovered(ctx, request, rows, alive);
  ctx.rereading = false;
  // The kernel holds no nodeid yet, so no FORGET would take one out.
  ctx.keeps_atime.clear();
  // After the probe and the re-read: the start-up's full check sees the
  // state the first request will (the probe deletes rows a crash left).
  ctx.events->CheckRunStarted(ctx);
  return absl::OkStatus();
}

namespace {

// Whether a writer may still change, through a dead mount, an object a dirty
// row stands for once this run has stopped (formal/dcfs_steps.tla,
// StopKeepsF; known_bugs/stop_clears_writer_row): a hold with a mutation's
// row (a writer left at DESTROY, a file kept for a dead connection, a reader
// whose file a mutation marked), a file still open for writing, a hold whose
// held_inodes row could not be written (Context::unmarked_holds), or one
// kept for a dead connection (Context::dead_held). Such a stop is not
// clean, so that the next start forgets those rows (RecoverDirty).
absl::StatusOr<bool> WriterOutlivesTheStop(Context &ctx) {
  if (ctx.open_for_write != nullptr && !ctx.open_for_write->empty()) {
    return true;
  }
  if (ctx.unmarked_holds != nullptr && !ctx.unmarked_holds->empty()) {
    return true;
  }
  if (!ctx.dead_held.empty()) return true;
  ASSIGN_OR_RETURN(std::vector<InodeId> held, ListHeldMutationRows(ctx));
  return !held.empty();
}

}  // namespace

absl::Status FinishRun(Context &ctx, std::optional<uint32_t> gone_connection) {
  // Model: BeginShutdown. No sync of the backing filesystem, nor any other
  // request to its device (russ, 2026-12-22: "One thing we should optimize
  // around here is avoiding spinups during shutdown. Because the shutdown
  // may be an emergency one due to a power outage, and spinning up is a
  // large power draw."): the dirty set stays as it is, for the next start
  // on this boot and instance to carry, or for a later one to recover
  // (StartRun).
  ctx.events->ShutdownBegin(ctx);
  RETURN_IF_ERROR(RecordFailures(ctx));
  ASSIGN_OR_RETURN(bool writer_left, WriterOutlivesTheStop(ctx));
  if (writer_left) {
    // No commit of the flag syncs the log here, and what the sync of SQLite's
    // checkpoint at the close says is lost. StartRun's commits opened the log.
    RETURN_IF_ERROR(ctx.db.MakeDurable());
    return FailedPreconditionErrorBuilder()
           << "A file is still open for writing through the mount; leaving "
              "the clean-shutdown flag unset, so the next start forgets "
              "what it may change";
  }
  // No checkpoint comes before it: kSync puts every commit on the disk with
  // this one, and refuses after a sync that failed. Another program that reads
  // the cache would hold a checkpoint back. SQLite makes one when db closes.
  {
    WriteLock lock(ctx.cache);
    RETURN_IF_ERROR(lock.db().Transaction(
        [&]() -> absl::Status {
          if (gone_connection.has_value()) {
            RETURN_IF_ERROR(RemoveHeldMount(lock.db(), *gone_connection));
          }
          return SetCleanShutdown(lock.db(), true);
        },
        sqlite3::Durability::kSync));
  }
  // The process ends: no phase 1 follows that the known durable rows could
  // spare an fsync (formal/dcfs_steps.tla, StopFlag's ResetMemory).
  ctx.dirty.durable.clear();
  // Model: StopFlag.
  ctx.events->CleanShutdownRecorded(ctx);
  LOG(INFO) << "shutdown: clean (the clean-shutdown flag is committed; "
            << "the backing filesystem was not synced, and the dirty set "
            << "stays for the next start)";
  return absl::OkStatus();
}

namespace {

// The chmod of `fd`, whose attributes are `stx`, that `caller` asks for: as the
// caller, with what it holds in its own user namespace over the object's ids.
absl::Status ChmodAsCaller(const Mutation &mutation, const Credentials &caller,
                           const FileDescriptor &fd, const struct statx &stx,
                           mode_t mode,
                           NamespacedCapabilitiesOver in_own_namespace)
    ABSL_EXCLUSIVE_LOCKS_REQUIRED(kMayWaitForDisk) {
  CapabilitySet more = in_own_namespace(stx.stx_uid, stx.stx_gid);
  Credentials as = caller;
  as.capabilities =
      CapabilitySet::FromKernel(as.capabilities.ToKernel() | more.ToKernel());
  if (caller.groups_unknown && (mode & S_ISGID) != 0) {
    as.capabilities.Add(CAP_FSETID);
  }
  return AsCaller(as, [&] { return FchmodOPath(mutation, fd, mode); });
}

// The setuid and setgid bits that a write by `caller`, who lacks
// CAP_FSETID in the init user namespace, clears from a regular file of mode
// `mode` whose group is `gid` (setattr_should_drop_suidgid, fs/attr.c:63-77
// (Linux v7.3-rc7), which decides by capability, never by uid): setuid, and
// setgid if the file is group-executable or the caller is outside its group
// and holds no CAP_FSETID over the inode in its own user namespace
// (Credentials::cap_fsetid_over_inode; in_group_or_capable, fs/inode.c:3035).
// Pinned: SetidFactsTest.AChangeClearsSetidBitsByTheCallersCapFsetid, SetidFactsTest.ANamespacedCapFsetidNeedsBothIdsMapped
mode_t SuidgidClearedByWrite(const Credentials &caller, mode_t mode,
                             gid_t gid) {
  bool in_group = caller.cap_fsetid_over_inode || caller.gid == gid ||
                  absl::c_linear_search(caller.groups, gid);
  bool clears_setgid = (mode & S_IXGRP) != 0 || !in_group;
  return S_ISUID | (clears_setgid ? S_ISGID : 0);
}

// Clears `cleared`, setuid and setgid bits, of `fd`'s object on a server, and
// nothing else. A chmod of the mode in `stx`, which may be older than the ACL
// (docs/design.md, "Who gets in"), would set the ACL's mask. A chown to the
// group that it has, or to the owner, takes the bits from the server's mode
// (fs/nfsd/vfs.c:nfsd_sanitize_attrs) and brings that back (fs/nfs/nfs4proc.c:
// nfs4_do_setattr, Linux v6.18); setgid without the group's execute bit is left
// to a chmod of the mode by then. An id that would not reach the server as it
// came is not named: EPERM if neither would.
// Pinned: NfsFactsTest.AChownToTheIdItHasTakesSetuidFromTheServersMode
absl::Status ClearSuidgidOnServer(const Mutation &mutation,
                                  const FileDescriptor &fd,
                                  const struct statx &stx, mode_t cleared) {
  uid_t owner = static_cast<uid_t>(-1);
  gid_t group = static_cast<gid_t>(-1);
  if (!IsUnmappedId(stx.stx_gid)) {
    group = stx.stx_gid;
  } else if (!IsUnmappedId(stx.stx_uid)) {
    owner = stx.stx_uid;
  } else {
    return ProducedErrnoToStatus(
        EPERM, "setuid or setgid of a file of nobody's and nogroup's");
  }
  RETURN_IF_ERROR(BackingFchownat(fd, "", owner, group, AT_EMPTY_PATH));
  ASSIGN_OR_RETURN(struct statx now,
                   BackingStatx(fd, "", AT_EMPTY_PATH, STATX_MODE));
  mode_t mode = now.stx_mode & ALLPERMS;
  if ((mode & cleared) == 0) return absl::OkStatus();
  return FchmodOPath(mutation, fd, mode & ~cleared);
}

// Whether `update`'s truncate clears itself the setuid and setgid bits that the
// caller's would (AttrUpdate::kill_priv): in the one change of the size, as
// natively, which may leave the ctime, and on a file that is immutable by then.
bool TruncateClearsSuidgid(const AttrUpdate &update) {
  return update.request.changes.size && update.kill_priv;
}

// The part of `update` that changes the mode of `fd`'s object, whose statx was
// `stx`: a chmod that the caller asked for, or the removal of setuid and setgid
// (AttrUpdate::kill_priv) where a write by the caller, without CAP_FSETID,
// clears them; no chmod where none is set, the mode every truncate by such a
// caller asks this for.
absl::Status ChangeMode(const Mutation &mutation, const Credentials &caller,
                        const FileDescriptor &fd, const struct statx &stx,
                        const AttrUpdate &update,
                        NamespacedCapabilitiesOver in_own_namespace)
    ABSL_EXCLUSIVE_LOCKS_REQUIRED(kMayWaitForDisk) {
  if (update.request.changes.mode) {
    mode_t asked = static_cast<mode_t>(update.request.mode);
    // (A server of NFS hears of the caller's uid alone: what more it is given
    // here makes no difference there.)
    return ChmodAsCaller(mutation, caller, fd, stx, asked, in_own_namespace);
  }
  if (TruncateClearsSuidgid(update)) return absl::OkStatus();
  mode_t mode = stx.stx_mode & ALLPERMS;
  mode_t cleared = mode & SuidgidClearedByWrite(caller, mode, stx.stx_gid);
  if (!update.kill_priv || cleared == 0) return absl::OkStatus();
  if (update.filesystem_checks_caller) {
    return ClearSuidgidOnServer(mutation, fd, stx, cleared);
  }
  // As root: a mode change that the caller, who need not own the file, could
  // not make.
  return FchmodOPath(mutation, fd, mode & ~cleared);
}

// Runs `truncate`, one call on a file of the group `gid`, as the caller, with
// `required` and with CAP_FSETID but where the call is to clear setuid and
// setgid (`clears`).
absl::Status TruncateAsCaller(const Credentials &caller, bool clears, gid_t gid,
                              CapabilitySet required,
                              absl::FunctionRef<absl::Status()> truncate)
    ABSL_EXCLUSIVE_LOCKS_REQUIRED(kMayWaitForDisk) {
  if (!clears) {
    required.Add(CAP_FSETID);  // As AsCallerKeepingCapFsetid.
    return AsCallerRaising(caller, required, RootCapabilities::kTheDaemons,
                           truncate);
  }
  Credentials as = caller;
  // The kernel saw it lack the capability, whatever /proc shows.
  as.capabilities.Remove(CAP_FSETID);
  // The backing filesystem cannot see CAP_FSETID in the caller's own user
  // namespace. It keeps what the file's group keeps: setgid, not setuid
  // (fs/inode.c:in_group_or_capable, Linux v7.3-rc7).
  // Pinned: SetidFactsTest.AChangeClearsSetidBitsByTheCallersCapFsetid
  if (caller.cap_fsetid_over_inode) as.gid = gid;
  return AsCallerRaising(as, required,
                         RootCapabilities::kTheDaemonsButCapFsetid, truncate);
}

// The truncate(2) of `fd`'s object. The kernel has checked on the FUSE side
// that the caller may write to it: CAP_DAC_OVERRIDE keeps the backing
// filesystem from asking again, but where it decides by itself.
absl::Status TruncateByPath(const Mutation &, const Credentials &caller,
                            const FileDescriptor &fd, const AttrUpdate &update,
                            gid_t gid)
    ABSL_EXCLUSIVE_LOCKS_REQUIRED(kMayWaitForDisk) {
  auto truncate = [&] {
    return BackingTruncate(ProcFdPath(fd),
                           static_cast<off_t>(update.request.size));
  };
  if (update.filesystem_checks_caller) return AsCaller(caller, truncate);
  CapabilitySet required;
  required.Add(CAP_DAC_OVERRIDE);
  return TruncateAsCaller(caller, TruncateClearsSuidgid(update), gid, required,
                          truncate);
}

// A SETATTR's size: only ever valid for a regular file, same as the
// kernel's own VFS-level check (notify_change() rejects ATTR_SIZE on
// anything else before a filesystem ever sees it).
absl::Status ApplySize(const Mutation &mutation, const Credentials &caller,
                       const FileDescriptor &opath_fd, const struct statx &stx,
                       const AttrUpdate &update)
    ABSL_EXCLUSIVE_LOCKS_REQUIRED(kMayWaitForDisk) {
  mode_t type = stx.stx_mode & S_IFMT;
  if (S_ISDIR(type)) {
    return ErrnoToStatus(EISDIR, "truncate on a directory");
  }
  if (!S_ISREG(type)) {
    return ErrnoToStatus(EINVAL,
                         "truncate on a non-regular, non-directory file");
  }
  if (update.truncates_by_path) {
    return TruncateByPath(mutation, caller, opath_fd, update, stx.stx_gid);
  }
  auto truncate = [&](const FileDescriptor &fd) ABSL_EXCLUSIVE_LOCKS_REQUIRED(
                      kMayWaitForDisk) {
    bool clears = TruncateClearsSuidgid(update);
    return TruncateAsCaller(caller, clears, stx.stx_gid, CapabilitySet(), [&] {
      return BackingFtruncate(fd, static_cast<off_t>(update.request.size));
    });
  };
  if (update.writer.has_value()) return truncate(*update.writer);
  // By root, and not by the caller: the bits may refuse by now a program that
  // opened the file to write. Of a client of nfsd, which need have no file
  // open, nfsd has asked them (fs/nfsd/vfs.c:nfsd_permission, Linux v6.18).
  // Read, not pinned: else a client could cut a file that it may not write.
  ASSIGN_OR_RETURN(FileDescriptor fd, ReopenFd(opath_fd, O_WRONLY | O_CLOEXEC));
  return truncate(fd);
}

// AttrUpdate::remove_capability. As root: any writer of the file takes the
// capability away. Most files have none, and some filesystems no such xattr.
absl::Status RemoveCapability(const Mutation &mutation,
                              const FileDescriptor &fd,
                              const AttrUpdate &update) {
  if (!update.remove_capability) return absl::OkStatus();
  absl::Status removed = RemoveXattrOPath(mutation, fd, kCapabilityXattr);
  return OkIfErrno(OkIfErrno(removed, ENODATA), EOPNOTSUPP);
}

// What a write by `caller` takes away from `fd`'s file, which is append-only
// (AttrUpdate::kill_priv and remove_capability): setuid, setgid and the
// capability. No chmod, removexattr or truncate may change such a file, but an
// fallocate that leaves its size takes them away as a write does. It is of a
// byte that has data, which allocates nothing, or else of the one after the
// end, where the write will put some.
// Pinned: SetidFactsTest.AFallocateInAnAppendOnlyFileTakesPrivilegeAsAWrite
absl::Status ClearPrivilegeOfAppendOnly(const Mutation &,
                                        const Credentials &caller,
                                        const FileDescriptor &fd,
                                        const struct statx &stx,
                                        const AttrUpdate &update)
    ABSL_EXCLUSIVE_LOCKS_REQUIRED(kMayWaitForDisk) {
  ASSIGN_OR_RETURN(FileDescriptor writer,
                   ReopenFd(fd, O_WRONLY | O_APPEND | O_CLOEXEC));
  absl::StatusOr<off_t> data = BackingLseek(writer, 0, kSeekData);
  RETURN_IF_ERROR(OkIfErrno(data.status(), ENXIO));
  off_t at = data.ok() ? *data : static_cast<off_t>(stx.stx_size);
  return TruncateAsCaller(
      caller, update.kill_priv, stx.stx_gid, CapabilitySet(),
      [&] { return BackingFallocate(writer, FALLOC_FL_KEEP_SIZE, at, 1); });
}

// The time a SETATTR carries as seconds and nanoseconds, as a timespec.
struct timespec TimespecOf(uint64_t seconds, uint32_t nanoseconds) {
  struct timespec time = {};
  time.tv_sec = static_cast<time_t>(seconds);
  time.tv_nsec = nanoseconds;
  return time;
}

// Sets the times of `update`, but for an mtime of now that an ftruncate(2) has
// set with the size (AttrUpdate::truncates_by_path). What the kernel has judged
// is let through (docs/design.md), unless the filesystem judges: one time
// alone, to now, which needs the owner (fs/attr.c:setattr_prepare, Linux
// v6.18), but which nfsd asks for for any writer (fs/nfsd/vfs.c:nfsd_setattr),
// and both for a writer by a group that dcfs does not know. Neither lets a
// given time by.
// Pinned: NfsFactsTest.AWriterWhoIsNotTheOwnerTruncatesAndSetsTheMtimeToNow
absl::Status ChangeTimes(const Mutation &mutation, const Credentials &caller,
                         const FileDescriptor &fd, const AttrUpdate &update)
    ABSL_EXCLUSIVE_LOCKS_REQUIRED(kMayWaitForDisk) {
  const SetattrRequest &attr = update.request;
  const AttrChanges &set = attr.changes;
  struct timespec times[2] = {
      {.tv_sec = 0, .tv_nsec = UTIME_OMIT},
      {.tv_sec = 0, .tv_nsec = UTIME_OMIT},
  };
  if (set.atime_now) {
    times[0].tv_nsec = UTIME_NOW;
  } else if (set.atime) {
    times[0] = TimespecOf(attr.atime, attr.atimensec);
  }
  if (set.mtime_now) {
    bool is_set = set.size && !update.truncates_by_path;
    times[1].tv_nsec = is_set ? UTIME_OMIT : UTIME_NOW;
  } else if (set.mtime) {
    times[1] = TimespecOf(attr.mtime, attr.mtimensec);
  }
  if (times[0].tv_nsec == UTIME_OMIT && times[1].tv_nsec == UTIME_OMIT) {
    return absl::OkStatus();
  }
  auto is_one_alone = [](const struct timespec &time,
                         const struct timespec &other) {
    return time.tv_nsec == UTIME_NOW && other.tv_nsec == UTIME_OMIT;
  };
  CapabilitySet required;
  if (!update.filesystem_checks_caller) {
    if (is_one_alone(times[0], times[1]) || is_one_alone(times[1], times[0])) {
      required.Add(CAP_FOWNER);
    } else if (caller.groups_unknown) {
      required.Add(CAP_DAC_OVERRIDE);
    }
  }
  return AsCallerRaising(caller, required, RootCapabilities::kTheDaemons,
                         [&] { return FutimensOPath(mutation, fd, times); });
}

}  // namespace

bool SetsNothing(const AttrUpdate &update) {
  const AttrChanges &set = update.request.changes;
  return !(set.mode || set.uid || set.gid || set.size || set.atime ||
           set.mtime || set.atime_now || set.mtime_now || set.kill_suidgid ||
           set.unnamed_bits || update.kill_priv || update.remove_capability);
}

bool RunsAChown(const AttrUpdate &update) {
  return update.request.changes.uid || update.request.changes.gid ||
         SetsNothing(update);
}

bool SetsAtime(const AttrUpdate &update) {
  return update.request.changes.atime || update.request.changes.atime_now;
}

absl::Status SetAttr(Context &ctx, Request &request, const Mutation &mutation,
                     const Credentials &caller, InodeId id,
                     const AttrUpdate &update,
                     NamespacedCapabilitiesOver in_own_namespace,
                     std::optional<StatxTimeSet> *absl_nullable times_before) {
  ASSIGN_OR_RETURN(FileDescriptor fd,
                   OpenNode(ctx, request, id, O_PATH | O_NOFOLLOW));
  BackingCall(ctx, request, "SetAttrFd");
  return SetAttrFd(mutation, caller, fd, update, in_own_namespace,
                   times_before);
}

namespace {

// Every step of SetAttrFd before the one that sets the times.
absl::Status ChangeAllButTimes(const Mutation &mutation,
                               const Credentials &caller,
                               const FileDescriptor &fd,
                               const AttrUpdate &update,
                               NamespacedCapabilitiesOver in_own_namespace)
    ABSL_EXCLUSIVE_LOCKS_REQUIRED(kMayWaitForDisk) {
  const SetattrRequest &attr = update.request;
  const AttrChanges &set = attr.changes;
  // Every call below works on any descriptor, O_PATH or not: the reopens go
  // through /proc/self/fd, fchownat and the *OPath helpers take an empty
  // path.
  ASSIGN_OR_RETURN(struct statx stx, BackingStatx(fd, "", AT_EMPTY_PATH,
                                                  STATX_MODE | STATX_UID |
                                                      STATX_GID | STATX_SIZE));

  if (update.remove_capability &&
      (stx.stx_attributes & STATX_ATTR_APPEND) != 0) {
    return ClearPrivilegeOfAppendOnly(mutation, caller, fd, stx, update);
  }

  if (set.size) RETURN_IF_ERROR(ApplySize(mutation, caller, fd, stx, update));

  // A SETATTR that sets nothing is a chown(path, -1, -1) (see SetAttr's
  // declaration comment).
  if (RunsAChown(update)) {
    uid_t uid = set.uid ? static_cast<uid_t>(attr.uid) : static_cast<uid_t>(-1);
    gid_t gid = set.gid ? static_cast<gid_t>(attr.gid) : static_cast<gid_t>(-1);
    // fchownat works on an O_PATH fd via AT_EMPTY_PATH with an empty path.
    Credentials giver = caller;
    // The kernel has let a caller whose groups dcfs does not know give the
    // object to this group: then it is in it. (Root need not be, nor one who
    // leaves the object its group, and being in it may keep setgid.)
    if (set.gid && gid != stx.stx_gid && caller.groups_unknown &&
        caller.uid != 0 && !update.filesystem_checks_caller) {
      giver.groups = {gid};
    }
    RETURN_IF_ERROR(AsCallerWithCapFsetidOf(giver, [&] {
      return BackingFchownat(fd, "", uid, gid, AT_EMPTY_PATH);
    }));
  }

  RETURN_IF_ERROR(
      ChangeMode(mutation, caller, fd, stx, update, in_own_namespace));
  // After the bits, which a server may refuse: the capability stays with them.
  return RemoveCapability(mutation, fd, update);
}

// Whether `update` sets the access time, and something else than the times.
bool SetsAtimeAndMore(const AttrUpdate &update) {
  if (!SetsAtime(update)) return false;
  AttrUpdate rest = update;
  rest.request.changes.atime = false;
  rest.request.changes.atime_now = false;
  rest.request.changes.mtime = false;
  rest.request.changes.mtime_now = false;
  return !SetsNothing(rest);
}

}  // namespace

absl::Status SetAttrFd(
    const Mutation &mutation, const Credentials &caller,
    const FileDescriptor &fd, const AttrUpdate &update,
    NamespacedCapabilitiesOver in_own_namespace,
    std::optional<StatxTimeSet> *absl_nullable times_before) {
  absl::Status changed =
      ChangeAllButTimes(mutation, caller, fd, update, in_own_namespace);
  if (times_before != nullptr && SetsAtimeAndMore(update)) {
    absl::StatusOr<struct statx> stx =
        BackingStatx(fd, "", AT_EMPTY_PATH, STATX_BASIC_STATS);
    LogIfFailed(stx, "the times between two steps of a set");
    times_before->reset();
    if (stx.ok()) *times_before = StatxTimes(*stx);
  }
  RETURN_IF_ERROR(changed);
  return ChangeTimes(mutation, caller, fd, update);
}

}  // namespace dcfs
