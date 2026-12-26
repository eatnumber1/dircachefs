// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
// What the kernel does with a file still open on a dcfs mount whose daemon is
// gone (F1555): a SIGKILL (the connection aborted, no DESTROY) or a SIGTERM
// (DESTROY), then perhaps `umount -l`. A passthrough write needs no daemon, so
// a writer goes on changing the backing file; these facts are what a later
// dcfs can learn of such a writer: where it is (/proc's fdinfo, the file's
// mount id and handle) and when it is gone (the close events of the backing
// file). Kernel citations are path:symbol, read at Linux v6.18 and v7.3-rc7;
// the test runs on 6.12, 6.18 and the latest kernel.
#include <fcntl.h>
#include <linux/capability.h>
#include <linux/stat.h>
#include <sys/inotify.h>
#include <sys/mount.h>  // IWYU pragma: keep (MNT_DETACH)
#include <sys/statfs.h>
#include <sys/sysmacros.h>

#include <array>
#include <bit>
#include <cerrno>
#include <csignal>
#include <cstddef>
#include <cstdint>
#include <memory>
#include <optional>
#include <span>
#include <string>
#include <string_view>
#include <vector>

#include "absl/status/status.h"
#include "absl/status/status_macros.h"
#include "absl/status/status_matchers.h"
#include "absl/status/statusor.h"
#include "absl/strings/ascii.h"
#include "absl/strings/numbers.h"
#include "absl/strings/str_cat.h"
#include "absl/strings/str_format.h"
#include "absl/strings/str_join.h"
#include "absl/strings/str_split.h"
#include "bedrock/backing_syscalls.h"
#include "bedrock/fd.h"
#include "bedrock/span_of.h"
#include "bedrock/status.h"
#include "bedrock/syscalls.h"
#include "bedrock/syscalls_process.h"
#include "dcfs/testonly/assert_ok_and_assign.h"
#include "dcfs/testonly/capabilities.h"
#include "dcfs/testonly/files.h"
#include "gmock/gmock.h"
#include "gtest/gtest.h"
#include "test/qemu/guest/guest.h"

namespace dcfs {
namespace {

using ::absl_testing::IsOk;
using ::absl_testing::IsOkAndHolds;
using ::testing::AnyOf;
using ::testing::ElementsAre;
using ::testing::IsEmpty;
using ::testing::Not;
using ::testing::UnorderedElementsAre;

// The handle's size is at most MAX_HANDLE_SZ (name_to_handle_at(2)).
constexpr size_t kMaxHandleBytes = 128;
// Where fusectl is mounted (Documentation/filesystems/fuse.rst).
constexpr std::string_view kFusectl = "/sys/fs/fuse/connections";
// The permission bits of a mode, setuid, setgid and sticky included.
constexpr mode_t kModeBits = 07777;
// fdinfo prints a file's flags in octal (fs/proc/fd.c:seq_show).
constexpr int kOctal = 8;
// chosen: a page of events. inotify(7) needs room for one event only.
constexpr size_t kEventBuffer = 4096;
// chosen: room for the ten bytes of test-data's file and for one dirent.
constexpr size_t kReadBytes = 16;
constexpr size_t kDirentBytes = 1024;

std::string Result(const absl::Status &status) {
  if (status.ok()) return "ok";
  return ErrnoToErrorName(StatusToErrno(status));
}

std::string Path(std::string_view dir, std::string_view name) {
  return absl::StrCat(dir, "/", name);
}

// fusectl at kFusectl, unless it is there already.
absl::Status MountFusectl() {
  absl::StatusOr<FileDescriptor> dir =
      BackingOpenat(DirFd::kCwd, kFusectl, O_PATH | O_DIRECTORY);
  absl::StatusOr<struct statfs> fs =
      dir.ok() ? BackingFstatfs(*dir)
               : absl::StatusOr<struct statfs>(dir.status());
  // fusectl's f_type: fs/fuse/control.c:FUSE_CTL_SUPER_MAGIC (Linux v6.18).
  constexpr int64_t kFusectlSuperMagic = 0x65735543;
  if (fs.ok() && fs->f_type == kFusectlSuperMagic) return absl::OkStatus();
  return BackingMount("fusectl", kFusectl, "fusectl", 0, nullptr);
}

// A version 2 file capability granting CAP_NET_RAW (struct vfs_cap_data,
// include/uapi/linux/capability.h).
vfs_cap_data FileCapability() {
  vfs_cap_data capability{};
  capability.magic_etc = VFS_CAP_REVISION_2;
  capability.data[0].permitted = 1U << CAP_NET_RAW;
  return capability;
}

absl::Status SetFileCapability(std::string_view path) {
  vfs_cap_data capability = FileCapability();
  return BackingSetxattr(
      path, "security.capability",
      std::bit_cast<std::array<uint8_t, sizeof(capability)>>(capability), 0);
}

// "cap" if `path` carries a capability, else the errno of reading it.
std::string Capability(std::string_view path) {
  vfs_cap_data got{};
  absl::StatusOr<size_t> n =
      BackingGetxattr(path, "security.capability", &got, sizeof(got));
  if (!n.ok()) return Result(n.status());
  return "cap";
}

// `path`'s mode in octal, setuid and setgid included ("4755").
std::string Mode(std::string_view path) {
  absl::StatusOr<struct stat> st = BackingFstatat(DirFd::kCwd, path);
  if (!st.ok()) return Result(st.status());
  return absl::StrFormat("%o", st->st_mode & kModeBits);
}

// A file at `path` with contents, of mode `mode`.
absl::Status MakeFile(std::string_view path, mode_t mode) {
  RETURN_IF_ERROR(WriteStringToFile(path, "test-data\n"));
  return syscalls::chmod(path, mode);
}

// The fields of /proc/self/fdinfo/FD that say where a file is open
// (fs/proc/fd.c:seq_show): its open flags, the mount id of its path
// (real_mount(file->f_path.mnt)->mnt_id) and its inode number.
struct FdInfo {
  int flags = 0;
  int mnt_id = 0;
  uint64_t ino = 0;
};

absl::StatusOr<FdInfo> ReadFdInfo(const FileDescriptor &fd) {
  ASSIGN_OR_RETURN(std::string text, ReadFileToString(ProcFdInfoPath(fd)));
  FdInfo info;
  for (std::string_view line : absl::StrSplit(text, '\n')) {
    std::vector<std::string_view> kv =
        absl::StrSplit(line, absl::MaxSplits(':', 1));
    if (kv.size() != 2) continue;
    std::string_view value = absl::StripAsciiWhitespace(kv[1]);
    bool parsed = true;
    if (kv[0] == "flags") {
      uint32_t flags = 0;
      parsed =
          absl::numbers_internal::safe_strtou32_base(value, &flags, kOctal);
      info.flags = static_cast<int>(flags);
    } else if (kv[0] == "mnt_id") {
      parsed = absl::SimpleAtoi(value, &info.mnt_id);
    } else if (kv[0] == "ino") {
      parsed = absl::SimpleAtoi(value, &info.ino);
    }
    if (!parsed) {
      return absl::InternalError(absl::StrCat("fdinfo line ", line));
    }
  }
  return info;
}

// The handle of what `path` names, following a final symlink (so through
// /proc/self/fd/N, the open file's own dentry), as bytes.
absl::StatusOr<std::string> HandleOf(std::string_view path) {
  std::array<unsigned char, sizeof(file_handle) + kMaxHandleBytes> buffer = {};
  auto *handle = reinterpret_cast<file_handle *>(&buffer.front());
  handle->handle_bytes = kMaxHandleBytes;
  int mount_id = 0;
  RETURN_IF_ERROR(BackingNameToHandleAt(DirFd::kCwd, path, *handle, mount_id,
                                        AT_SYMLINK_FOLLOW));
  return absl::StrCat(
      handle->handle_type, ":",
      std::string_view(reinterpret_cast<char *>(handle->f_handle),
                       handle->handle_bytes));
}

// The mount ids of what `path` names: the one fdinfo prints (STATX_MNT_ID)
// and the one never handed out again (STATX_MNT_ID_UNIQUE, Linux 6.8). With
// AT_STATX_DONT_SYNC a FUSE file answers from its inode, no request
// (fs/fuse/dir.c:fuse_update_get_attr).
struct MountIds {
  uint64_t old_id = 0;
  uint64_t unique = 0;
};

absl::StatusOr<MountIds> MountIdsOf(std::string_view path) {
  MountIds ids;
  ASSIGN_OR_RETURN(
      struct statx old,
      BackingStatx(DirFd::kCwd, path, AT_STATX_DONT_SYNC, STATX_MNT_ID));
  if ((old.stx_mask & STATX_MNT_ID) == 0) {
    return absl::InternalError("no STATX_MNT_ID");
  }
  ids.old_id = old.stx_mnt_id;
  ASSIGN_OR_RETURN(
      struct statx unique,
      BackingStatx(DirFd::kCwd, path, AT_STATX_DONT_SYNC, STATX_MNT_ID_UNIQUE));
  if ((unique.stx_mask & STATX_MNT_ID_UNIQUE) == 0) {
    return absl::InternalError("no STATX_MNT_ID_UNIQUE");
  }
  ids.unique = unique.stx_mnt_id;
  return ids;
}

// What one inotify event says: "close_write w", "close_nowrite r", with the
// watch named from `names` (the watch descriptors are 1, 2, ... in order).
std::string Describe(const inotify_event &e,
                     const std::vector<std::string> &names) {
  std::string what = absl::StrCat("event ", e.mask);
  if ((e.mask & IN_CLOSE_WRITE) != 0) what = "close_write";
  if ((e.mask & IN_CLOSE_NOWRITE) != 0) what = "close_nowrite";
  bool named = e.wd >= 1 && static_cast<size_t>(e.wd) <= names.size();
  return absl::StrCat(
      what, " ",
      named ? names[static_cast<size_t>(e.wd) - 1] : absl::StrCat("wd ", e.wd));
}

// The inotify events queued so far, described.
absl::StatusOr<std::vector<std::string>> Drain(
    const FileDescriptor &notify, const std::vector<std::string> &names) {
  std::vector<std::string> events;
  alignas(inotify_event) std::array<char, kEventBuffer> buf = {};
  for (;;) {
    absl::StatusOr<size_t> n = BackingRead(notify, buf.data(), buf.size());
    if (!n.ok() && StatusToErrno(n.status()) == EAGAIN) return events;
    if (!n.ok()) return n.status();
    std::span<const char> pending = std::span<const char>(buf).first(*n);
    while (!pending.empty()) {
      auto e = Load<inotify_event>(pending);
      events.push_back(Describe(e, names));
      pending = pending.subspan(sizeof(inotify_event) + e.len);
    }
  }
}

// With the daemon gone, a passthrough write still reaches the backing file
// (fs/fuse/file.c:fuse_file_write_iter, fs/fuse/passthrough.c:
// fuse_passthrough_write_iter: no connection check); on a file with a
// capability the dead mount's ENOTCONN counts as no capability
// (security/commoncap.c:cap_inode_need_killpriv), so the backing filesystem
// removes it alone; a setuid bit a caller without CAP_FSETID must clear is a
// SETATTR the dead mount refuses (fs/attr.c:setattr_should_drop_suidgid).
TEST(DeadMountFactsTest, PassthroughWritesGoOnWithoutTheDaemon) {
  std::string src = Path(TestTmp(), "dead_src");
  std::string mnt = Path(TestTmp(), "dead_mnt");
  ASSERT_THAT(Mkdir(src), IsOk());
  ASSERT_THAT(Mkdir(mnt), IsOk());
  ASSERT_THAT(MakeFile(Path(src, "plain"), 0644), IsOk());
  ASSERT_THAT(MakeFile(Path(src, "cap"), 0644), IsOk());
  ASSERT_THAT(MakeFile(Path(src, "setuid"), 04755), IsOk());
  ASSERT_THAT(SetFileCapability(Path(src, "cap")), IsOk());
  ASSERT_OK_AND_ASSIGN(
      std::unique_ptr<DcfsMount> daemon,
      DcfsMount::Start(
          {.source = src, .mountpoint = mnt, .cache_db = "/cache/dead.db"}));
  ASSERT_OK_AND_ASSIGN(FileDescriptor plain,
                       syscalls::open(Path(mnt, "plain"), O_WRONLY));
  ASSERT_OK_AND_ASSIGN(FileDescriptor cap,
                       syscalls::open(Path(mnt, "cap"), O_WRONLY));
  ASSERT_OK_AND_ASSIGN(FileDescriptor setuid,
                       syscalls::open(Path(mnt, "setuid"), O_WRONLY));
  ASSERT_THAT(daemon->Kill(), IsOk());
  EXPECT_THAT(daemon->Reap(), IsOk());

  EXPECT_EQ(Result(BackingPwrite(plain, "x\n", 2, 0).status()), "ok");
  EXPECT_THAT(ReadFileToString(Path(src, "plain")),
              IsOkAndHolds("x\nst-data\n"));
  EXPECT_EQ(Result(BackingPwrite(cap, "x\n", 2, 0).status()), "ok");
  EXPECT_EQ(Capability(Path(src, "cap")), "ENODATA");
  absl::StatusOr<std::string> without = InChild(
      [&]() -> absl::StatusOr<std::string> {
        ASSIGN_OR_RETURN(syscalls::CapabilitySets sets, syscalls::capget());
        sets.effective = Without(sets.effective, CAP_FSETID);
        sets.permitted = Without(sets.permitted, CAP_FSETID);
        RETURN_IF_ERROR(syscalls::capset(sets));
        return Result(BackingPwrite(setuid, "x\n", 2, 0).status());
      },
      std::nullopt);
  EXPECT_THAT(without, IsOkAndHolds("ENOTCONN"));
  EXPECT_EQ(Mode(Path(src, "setuid")), "4755");
  EXPECT_THAT(ReadFileToString(Path(src, "setuid")),
              IsOkAndHolds("test-data\n"));
  for (FileDescriptor *fd : {&plain, &cap, &setuid}) {
    EXPECT_EQ(Result(fd->Close()), "ENOTCONN");
  }
  EXPECT_THAT(BackingUmount2(mnt, 0), IsOk());
}

// What a dead mount still answers (F1625): dcfs's timeouts never end, and the
// abort invalidates nothing (fs/fuse/dev.c:fuse_abort_conn, fuse_chan_abort
// at v7.3-rc7), so a cached name (fs/fuse/dir.c:fuse_dentry_revalidate), a
// missing name (a nodeid 0 reply: fuse_lookup_name) and cached attributes
// (fuse_update_get_attr) answer, and so does a passthrough read
// (fs/fuse/passthrough.c:fuse_passthrough_read_iter). What needs a request
// gets -ENOTCONN (fs/fuse/dev.c:fuse_get_req tests `connected`): a new name,
// an open, a readdir and a statfs.
TEST(DeadMountFactsTest, CachedNamesAndAttributesAnswerTheRestIsENOTCONN) {
  std::string src = Path(TestTmp(), "cached_src");
  std::string mnt = Path(TestTmp(), "cached_mnt");
  ASSERT_THAT(Mkdir(src), IsOk());
  ASSERT_THAT(Mkdir(mnt), IsOk());
  ASSERT_THAT(Mkdir(Path(src, "dir")), IsOk());
  ASSERT_THAT(MakeFile(Path(src, "seen"), 0644), IsOk());
  ASSERT_THAT(MakeFile(Path(src, "unseen"), 0644), IsOk());
  ASSERT_OK_AND_ASSIGN(
      std::unique_ptr<DcfsMount> daemon,
      DcfsMount::Start(
          {.source = src, .mountpoint = mnt, .cache_db = "/cache/cached.db"}));
  ASSERT_OK_AND_ASSIGN(struct stat before,
                       BackingFstatat(DirFd::kCwd, Path(mnt, "seen")));
  EXPECT_EQ(Result(BackingFstatat(DirFd::kCwd, Path(mnt, "missing")).status()),
            "ENOENT");
  ASSERT_OK_AND_ASSIGN(FileDescriptor reader,
                       syscalls::open(Path(mnt, "seen"), O_RDONLY));
  ASSERT_OK_AND_ASSIGN(
      FileDescriptor dir,
      BackingOpenat(DirFd::kCwd, Path(mnt, "dir"), O_RDONLY | O_DIRECTORY));
  ASSERT_OK_AND_ASSIGN(FileDescriptor root,
                       BackingOpenat(DirFd::kCwd, mnt, O_PATH | O_DIRECTORY));
  ASSERT_THAT(daemon->Kill(), IsOk());
  EXPECT_THAT(daemon->Reap(), IsOk());

  // Answered from the kernel's cache.
  ASSERT_OK_AND_ASSIGN(struct stat after,
                       BackingFstatat(DirFd::kCwd, Path(mnt, "seen")));
  EXPECT_EQ(after.st_ino, before.st_ino);
  EXPECT_EQ(after.st_size, before.st_size);
  EXPECT_EQ(after.st_mtim.tv_sec, before.st_mtim.tv_sec);
  EXPECT_EQ(Result(BackingFstatat(DirFd::kCwd, Path(mnt, "missing")).status()),
            "ENOENT");
  std::array<char, kReadBytes> data{};
  EXPECT_THAT(BackingPread(reader, data.data(), data.size(), 0),
              IsOkAndHolds(before.st_size));

  // Needing the daemon.
  EXPECT_EQ(Result(BackingFstatat(DirFd::kCwd, Path(mnt, "unseen")).status()),
            "ENOTCONN");
  EXPECT_EQ(Result(syscalls::open(Path(mnt, "seen"), O_RDONLY).status()),
            "ENOTCONN");
  std::array<char, kDirentBytes> entries{};
  EXPECT_EQ(
      Result(BackingGetdents64(dir, entries.data(), entries.size()).status()),
      "ENOTCONN");
  EXPECT_EQ(Result(BackingFstatfs(root).status()), "ENOTCONN");
  EXPECT_THAT(BackingUmount2(mnt, MNT_DETACH), IsOk());
}

// How the daemon of the dead mount left it: killed (the connection aborted,
// no DESTROY) or stopped (DESTROY).
enum class Stop { kKill, kTerm };

// A file open on the dead mount can be found and its end seen. Its fdinfo
// keeps the dead mount's id, its open flags and the inode number dcfs
// replied, after the daemon is gone and after `umount -l`; its handle,
// through /proc/self/fd, is the one dcfs gave (its nodeid: fs/fuse/inode.c:
// fuse_encode_fh, no request); a new dcfs on the mountpoint has another
// mount id. The last close of the file closes its passthrough backing file
// (fs/fuse/passthrough.c:fuse_passthrough_release), whose close event the
// backing file's inotify watch gets (fs/file_table.c:__fput, fsnotify_close:
// a backing file is FMODE_NONOTIFY_PERM, not FMODE_NONOTIFY).
void ExpectTheWriterFoundAndItsCloseSeen(Stop stop) {
  std::string tag = stop == Stop::kKill ? "kill" : "term";
  std::string src = Path(TestTmp(), absl::StrCat("find_src_", tag));
  std::string mnt = Path(TestTmp(), absl::StrCat("find_mnt_", tag));
  ASSERT_THAT(Mkdir(src), IsOk());
  ASSERT_THAT(Mkdir(mnt), IsOk());
  ASSERT_THAT(MakeFile(Path(src, "w"), 0644), IsOk());
  ASSERT_THAT(MakeFile(Path(src, "r"), 0644), IsOk());
  ASSERT_OK_AND_ASSIGN(
      std::unique_ptr<DcfsMount> daemon,
      DcfsMount::Start({.source = src,
                        .mountpoint = mnt,
                        .cache_db = absl::StrCat("/cache/find_", tag, ".db")}));
  ASSERT_OK_AND_ASSIGN(MountIds dcfs_ids, MountIdsOf(mnt));
  // The FUSE connection's directory in fusectl: named by the minor of the
  // mount's device (fs/fuse/control.c:fuse_ctl_add_conn names it by
  // fc->dev, the superblock's s_dev, Linux v6.18).
  ASSERT_THAT(MountFusectl(), IsOk());
  ASSERT_OK_AND_ASSIGN(struct stat mount_root,
                       BackingFstatat(DirFd::kCwd, mnt));
  std::string connection =
      Path(kFusectl, absl::StrCat(minor(mount_root.st_dev)));
  ASSERT_OK_AND_ASSIGN(FileDescriptor writer,
                       syscalls::open(Path(mnt, "w"), O_WRONLY));
  ASSERT_OK_AND_ASSIGN(FileDescriptor reader,
                       syscalls::open(Path(mnt, "r"), O_RDONLY));
  ASSERT_OK_AND_ASSIGN(struct stat served, BackingFstat(writer));
  ASSERT_OK_AND_ASSIGN(std::string handle, HandleOf(Path(mnt, "w")));
  if (stop == Stop::kKill) {
    ASSERT_THAT(daemon->Kill(), IsOk());
  } else {
    ASSERT_OK_AND_ASSIGN(pid_t pid, daemon->Running());
    ASSERT_THAT(syscalls::kill(pid, SIGTERM), IsOk());
  }
  EXPECT_THAT(daemon->Reap(), IsOk());

  auto expect_found = [&](std::string_view when) {
    SCOPED_TRACE(when);
    ASSERT_OK_AND_ASSIGN(FdInfo w, ReadFdInfo(writer));
    EXPECT_EQ(w.flags & O_ACCMODE, O_WRONLY);
    EXPECT_EQ(static_cast<uint64_t>(w.mnt_id), dcfs_ids.old_id);
    EXPECT_EQ(w.ino, served.st_ino);
    ASSERT_OK_AND_ASSIGN(FdInfo r, ReadFdInfo(reader));
    EXPECT_EQ(r.flags & O_ACCMODE, O_RDONLY);
    EXPECT_EQ(static_cast<uint64_t>(r.mnt_id), dcfs_ids.old_id);
    EXPECT_THAT(HandleOf(ProcFdPath(writer)), IsOkAndHolds(handle));
    ASSERT_OK_AND_ASSIGN(MountIds ids, MountIdsOf(ProcFdPath(writer)));
    EXPECT_EQ(ids.old_id, dcfs_ids.old_id);
    EXPECT_EQ(ids.unique, dcfs_ids.unique);
  };
  expect_found("dead mount");
  // The open files pin the superblock, and its connection's directory with
  // it (removed only by fuse_conn_destroy, when the superblock is killed).
  EXPECT_THAT(BackingFstatat(DirFd::kCwd, connection), IsOk());
  ASSERT_THAT(BackingUmount2(mnt, MNT_DETACH), IsOk());
  expect_found("after umount -l");
  EXPECT_THAT(BackingFstatat(DirFd::kCwd, connection), IsOk());

  // Another cache, so that this dcfs keeps no file for the dead
  // connection: the facts below are the kernel's alone.
  ASSERT_OK_AND_ASSIGN(
      std::unique_ptr<DcfsMount> again,
      DcfsMount::Start(
          {.source = src,
           .mountpoint = mnt,
           .cache_db = absl::StrCat("/cache/find_", tag, "_again.db")}));
  ASSERT_OK_AND_ASSIGN(MountIds new_ids, MountIdsOf(mnt));
  EXPECT_NE(new_ids.old_id, dcfs_ids.old_id);
  EXPECT_NE(new_ids.unique, dcfs_ids.unique);
  // While the old superblock lives, its number is not handed out again.
  ASSERT_OK_AND_ASSIGN(struct stat new_root, BackingFstatat(DirFd::kCwd, mnt));
  EXPECT_NE(minor(new_root.st_dev), minor(mount_root.st_dev));

  ASSERT_OK_AND_ASSIGN(FileDescriptor notify,
                       syscalls::inotify_init1(IN_NONBLOCK));
  std::vector<std::string> names = {"w", "r"};
  for (const std::string &name : names) {
    ASSERT_THAT(syscalls::inotify_add_watch(notify, Path(src, name),
                                            IN_CLOSE_WRITE | IN_CLOSE_NOWRITE),
                IsOk());
  }
  EXPECT_THAT(Drain(notify, names), IsOkAndHolds(IsEmpty()));
  EXPECT_EQ(Result(writer.Close()), "ENOTCONN");
  // The writer's own passthrough backing file. A stopping daemon ended its
  // registrations (DirCacheFS::EndPassthrough), so the open file had the last
  // reference to the registered one (O_RDONLY, whoever opens the file:
  // fs/fuse/iomode.c:fuse_inode_uncached_io_end), which went in the close too.
  ASSERT_OK_AND_ASSIGN(std::vector<std::string> at_writer,
                       Drain(notify, names));
  if (stop == Stop::kKill) {
    EXPECT_THAT(at_writer, ElementsAre("close_write w"));
  } else {
    EXPECT_THAT(at_writer,
                UnorderedElementsAre("close_write w", "close_nowrite w"));
  }
  EXPECT_EQ(Result(reader.Close()), "ENOTCONN");
  // The reader's passthrough backing file first, in the close itself. The
  // reader's was the dead mount's last reference: its superblock goes, and
  // with each inode the backing file the daemon registered for it (O_RDONLY:
  // fs/fuse/inode.c:fuse_free_inode, fs/fuse/backing.c:fuse_backing_put).
  // That close comes after an RCU grace period, from the delayed fput
  // (fs/file_table.c:fput), so whether it is queued yet is not pinned.
  ASSERT_OK_AND_ASSIGN(std::vector<std::string> at_reader,
                       Drain(notify, names));
  ASSERT_THAT(at_reader, Not(IsEmpty()));
  if (stop == Stop::kKill) {
    EXPECT_EQ(at_reader.front(), "close_nowrite r")
        << absl::StrJoin(at_reader, ", ");
  } else {
    // The reader's own and the registered one, as the writer's above; two like
    // events in a row are one in the queue
    // (fs/notify/inotify/inotify_fsnotify.c:inotify_merge, Linux v7.3-rc7).
    EXPECT_THAT(at_reader, ElementsAre("close_nowrite r"));
  }
  // That last reference gone, the superblock is killed in the close itself
  // (the detached mount's last mntput runs cleanup_mnt as task work before
  // the close returns), and the connection's directory with it.
  EXPECT_EQ(Result(BackingFstatat(DirFd::kCwd, connection).status()), "ENOENT");
  for (size_t i = 1; stop == Stop::kKill && i < at_reader.size(); ++i) {
    EXPECT_THAT(at_reader[i], AnyOf("close_nowrite r", "close_nowrite w"))
        << absl::StrJoin(at_reader, ", ");
  }
  EXPECT_THAT(again->Unmount(), IsOk());
}

TEST(FindTheWriterTest, AfterAKill) {
  ExpectTheWriterFoundAndItsCloseSeen(Stop::kKill);
}

TEST(FindTheWriterTest, AfterADestroy) {
  ExpectTheWriterFoundAndItsCloseSeen(Stop::kTerm);
}

}  // namespace
}  // namespace dcfs
