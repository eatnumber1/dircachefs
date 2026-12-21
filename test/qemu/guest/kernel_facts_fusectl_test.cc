// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
// What a fusectl mount of dcfs's own shows of a dead dcfs mount's FUSE
// connection (row F1630, option 1; dcfs/fusectl.h): the facts the start's
// "is the dead connection still there" rests on. There is one fusectl
// superblock (fs/fuse/control.c:fuse_control_sb); a connection's directory
// goes only when its FUSE superblock is killed (fs/fuse/inode.c:
// fuse_sb_destroy, fuse_conn_destroy, fuse_ctl_remove_conn), not at abort.
// Kernel citations are path:symbol, read at Linux v6.12, v6.18 and
// v7.3-rc7; the test runs on 6.12, 6.18 and the latest kernel.
#include <fcntl.h>
#include <linux/mount.h>
#include <linux/stat.h>
#include <sys/inotify.h>
#include <sys/mman.h>
#include <sys/mount.h>  // IWYU pragma: keep (MNT_DETACH)
#include <sys/statfs.h>
#include <sys/sysmacros.h>
#include <sys/utsname.h>
#include <unistd.h>

#include <cerrno>
#include <csignal>
#include <cstddef>
#include <cstdint>
#include <cstring>
#include <ctime>
#include <memory>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

#include "absl/algorithm/container.h"
#include "absl/status/status.h"
#include "absl/status/status_macros.h"
#include "absl/status/status_matchers.h"
#include "absl/status/statusor.h"
#include "absl/strings/numbers.h"
#include "absl/strings/str_cat.h"
#include "absl/strings/str_split.h"
#include "dcfs/backing_syscalls.h"
#include "dcfs/fd.h"
#include "dcfs/fusectl.h"
#include "dcfs/status.h"
#include "dcfs/syscalls.h"
#include "dcfs/syscalls_process.h"
#include "dcfs/testonly/assert_ok_and_assign.h"
#include "dcfs/testonly/files.h"
#include "gmock/gmock.h"
#include "gtest/gtest.h"
#include "test/qemu/guest/deadlock.h"
#include "test/qemu/guest/guest.h"
#include "test/qemu/guest/mem_sampler.h"

namespace dcfs {
namespace {

using ::absl_testing::IsOk;
using ::absl_testing::IsOkAndHolds;
using ::testing::Contains;
using ::testing::IsEmpty;
using ::testing::Not;

// Where an administrator mounts fusectl (Documentation/filesystems/fuse.rst).
constexpr std::string_view kFusectl = "/sys/fs/fuse/connections";
// chosen: a page of events; inotify(7) needs room for one event with its
// name only, and a connection's name is a decimal number.
constexpr size_t kEventBuffer = 4096;
// chosen: room for many directory entries per getdents64 call; the loop
// reads to the end, so any size lists the same names.
constexpr size_t kDirentBuffer = 4096;
// The first kernel whose fuse_ctl_remove_conn removes through
// simple_recursive_removal, which sends IN_DELETE (fs/libfs.c:
// __simple_recursive_removal's fsnotify_delete; fs/fuse/control.c at v6.17).
// v6.12 to v6.16 drop the dentries with d_invalidate and dput: no event, so
// on 6.12 dcfs must look again at its own wake-ups.
constexpr int kEventMajor = 6;
constexpr int kEventMinor = 17;

std::string Result(const absl::Status &status) {
  if (status.ok()) return "ok";
  return ErrnoToErrorName(StatusToErrno(status));
}

std::string Path(std::string_view dir, std::string_view name) {
  return absl::StrCat(dir, "/", name);
}

absl::StatusOr<bool> FusectlMountedAtSys() {
  absl::StatusOr<FileDescriptor> dir =
      BackingOpenat(DirFd::Cwd(), kFusectl, O_PATH | O_DIRECTORY);
  if (!dir.ok() && StatusToErrno(dir.status()) == ENOENT) return false;
  RETURN_IF_ERROR(dir.status());
  ASSIGN_OR_RETURN(struct statfs fs, BackingFstatfs(*dir));
  return fs.f_type == kFusectlSuperMagic;
}

absl::Status MountFusectlAtSys() {
  ASSIGN_OR_RETURN(bool mounted, FusectlMountedAtSys());
  if (mounted) return absl::OkStatus();
  return BackingMount("fusectl", kFusectl, "fusectl", 0, nullptr);
}

absl::Status UnmountFusectlAtSys() {
  ASSIGN_OR_RETURN(bool mounted, FusectlMountedAtSys());
  if (!mounted) return absl::OkStatus();
  return BackingUmount2(kFusectl, 0);
}

// fusectl, mounted detached as dcfs mounts it for itself (dcfs/fusectl.h).
absl::StatusOr<FileDescriptor> DetachedFusectl() {
  ASSIGN_OR_RETURN(FileDescriptor context, syscalls::fsopen("fusectl", 0));
  RETURN_IF_ERROR(syscalls::fsconfig(context, FSCONFIG_CMD_CREATE));
  return syscalls::fsmount(context, 0,
                           MOUNT_ATTR_RDONLY | MOUNT_ATTR_NOSUID |
                               MOUNT_ATTR_NODEV | MOUNT_ATTR_NOEXEC);
}

// The names in the root of the mount `mount`, read through its descriptor
// (openat and getdents64), sorted.
absl::StatusOr<std::vector<std::string>> Names(const FileDescriptor &mount) {
  ASSIGN_OR_RETURN(FileDescriptor dir,
                   BackingOpenat(mount, ".", O_RDONLY | O_DIRECTORY));
  std::vector<std::string> names;
  std::vector<char> buf(kDirentBuffer);
  for (;;) {
    ASSIGN_OR_RETURN(ssize_t n, BackingGetdents64(dir, buf.data(), buf.size()));
    if (n == 0) break;
    for (ssize_t at = 0; at < n;) {
      const auto *entry =
          reinterpret_cast<const syscalls::linux_dirent64 *>(buf.data() + at);
      at += entry->d_reclen;
      std::string_view name(entry->d_name);
      if (name != "." && name != "..") names.emplace_back(name);
    }
  }
  absl::c_sort(names);
  return names;
}

// The name of the FUSE connection of the mount at `mnt`: the minor of its
// device (fs/fuse/control.c:fuse_ctl_add_conn names it by fc->dev, the
// superblock's s_dev).
absl::StatusOr<std::string> ConnectionOf(std::string_view mnt) {
  ASSIGN_OR_RETURN(struct stat root, BackingFstatat(DirFd::Cwd(), mnt));
  return absl::StrCat(minor(root.st_dev));
}

// "ok" while the connection `name`'s directory is in the fusectl mount
// `fusectl`, else the errno of looking it up.
std::string Lives(const FileDescriptor &fusectl, std::string_view name) {
  return Result(BackingFstatat(fusectl, name).status());
}

// Whether the running kernel sends IN_DELETE when a connection goes.
absl::StatusOr<bool> RemovalIsAnEvent() {
  ASSIGN_OR_RETURN(struct utsname names, syscalls::uname());
  std::vector<std::string_view> parts =
      absl::StrSplit(names.release, absl::MaxSplits('.', 2));
  int major = 0;
  int minor_version = 0;
  if (parts.size() < 2 || !absl::SimpleAtoi(parts[0], &major) ||
      !absl::SimpleAtoi(parts[1], &minor_version)) {
    return absl::InternalError(absl::StrCat("release ", names.release));
  }
  return std::make_pair(major, minor_version) >=
         std::make_pair(kEventMajor, kEventMinor);
}

// An inotify descriptor watching the root of `fusectl` for entries that go.
absl::StatusOr<FileDescriptor> WatchRemovals(const FileDescriptor &fusectl) {
  ASSIGN_OR_RETURN(FileDescriptor notify, syscalls::inotify_init1(IN_NONBLOCK));
  RETURN_IF_ERROR(
      syscalls::inotify_add_watch(notify, ProcFdPath(fusectl), IN_DELETE)
          .status());
  return notify;
}

// The inotify events queued so far: "delete NAME" for a directory removed.
absl::StatusOr<std::vector<std::string>> Drain(const FileDescriptor &notify) {
  std::vector<std::string> events;
  alignas(inotify_event) char buf[kEventBuffer];
  for (;;) {
    absl::StatusOr<size_t> n = BackingRead(notify, buf, sizeof(buf));
    if (!n.ok() && StatusToErrno(n.status()) == EAGAIN) return events;
    if (!n.ok()) return n.status();
    for (size_t at = 0; at < *n;) {
      const auto *e = reinterpret_cast<const inotify_event *>(buf + at);
      std::string what = absl::StrCat("event ", e->mask);
      if (e->mask == (IN_DELETE | IN_ISDIR)) what = "delete";
      events.push_back(
          absl::StrCat(what, " ", e->len > 0 ? std::string(e->name) : ""));
      at += sizeof(inotify_event) + e->len;
    }
  }
}

// The events the going of connection `name` queues on this kernel.
absl::StatusOr<std::vector<std::string>> GoneEvents(std::string_view name) {
  ASSIGN_OR_RETURN(bool event, RemovalIsAnEvent());
  if (!event) return std::vector<std::string>();
  return std::vector<std::string>{absl::StrCat("delete ", name)};
}

absl::Status MakeFile(std::string_view path) {
  return WriteStringToFile(path, "test-data\n");
}

// A detached fusectl mount lists the connections /sys/fs/fuse/connections
// lists: those made before it and after it, with or without fusectl mounted
// there; it is read-only and appears in no mount table, and an inotify watch
// on its root works through the read-only mount.
TEST(FusectlFactsTest, ADetachedMountListsTheSameConnections) {
  ASSERT_THAT(UnmountFusectlAtSys(), IsOk());
  std::string src = Path(TestTmp(), "same_src");
  ASSERT_THAT(Mkdir(src), IsOk());
  std::vector<std::string> mnts;
  for (std::string_view tag : {"a", "b", "c"}) {
    mnts.push_back(Path(TestTmp(), absl::StrCat("same_mnt_", tag)));
    ASSERT_THAT(Mkdir(mnts.back()), IsOk());
  }
  auto start = [&](int i) {
    return DcfsMount::Start(
        {.source = src,
         .mountpoint = mnts[i],
         .cache_db = absl::StrCat("/cache/same_", i, ".db")});
  };

  // Made before the fusectl mount.
  ASSERT_OK_AND_ASSIGN(std::unique_ptr<DcfsMount> a, start(0));
  ASSERT_OK_AND_ASSIGN(std::string a_conn, ConnectionOf(mnts[0]));
  ASSERT_OK_AND_ASSIGN(std::string mountinfo_before,
                       ReadFileToString("/proc/self/mountinfo"));
  ASSERT_OK_AND_ASSIGN(FileDescriptor fusectl, DetachedFusectl());
  ASSERT_OK_AND_ASSIGN(struct statfs fs, BackingFstatfs(fusectl));
  EXPECT_EQ(fs.f_type, kFusectlSuperMagic);
  EXPECT_NE(fs.f_flags & ST_RDONLY, 0);
  ASSERT_OK_AND_ASSIGN(std::string mountinfo_after,
                       ReadFileToString("/proc/self/mountinfo"));
  EXPECT_EQ(mountinfo_after, mountinfo_before);
  EXPECT_THAT(Names(fusectl), IsOkAndHolds(Contains(a_conn)));
  ASSERT_OK_AND_ASSIGN(FileDescriptor notify, WatchRemovals(fusectl));

  // Made after it.
  ASSERT_OK_AND_ASSIGN(std::unique_ptr<DcfsMount> b, start(1));
  ASSERT_OK_AND_ASSIGN(std::string b_conn, ConnectionOf(mnts[1]));
  EXPECT_THAT(Names(fusectl), IsOkAndHolds(Contains(b_conn)));

  // The same superblock at /sys/fs/fuse/connections: the same names.
  ASSERT_THAT(MountFusectlAtSys(), IsOk());
  ASSERT_OK_AND_ASSIGN(std::vector<std::string> at_sys,
                       ListDirectory(kFusectl));
  EXPECT_THAT(Names(fusectl), IsOkAndHolds(at_sys));
  ASSERT_OK_AND_ASSIGN(struct stat sys_root,
                       BackingFstatat(DirFd::Cwd(), kFusectl));
  ASSERT_OK_AND_ASSIGN(struct stat own_root, BackingFstat(fusectl));
  EXPECT_EQ(own_root.st_dev, sys_root.st_dev);

  // With /sys/fs/fuse/connections unmounted again, the detached mount alone
  // keeps the superblock, and a new connection is added to it.
  ASSERT_THAT(UnmountFusectlAtSys(), IsOk());
  ASSERT_OK_AND_ASSIGN(std::unique_ptr<DcfsMount> c, start(2));
  ASSERT_OK_AND_ASSIGN(std::string c_conn, ConnectionOf(mnts[2]));
  EXPECT_THAT(Names(fusectl), IsOkAndHolds(Contains(c_conn)));

  // A clean unmount removes the connection's directory.
  ASSERT_OK_AND_ASSIGN(std::vector<std::string> b_gone, GoneEvents(b_conn));
  EXPECT_THAT(Drain(notify), IsOkAndHolds(IsEmpty()));
  ASSERT_THAT(b->Unmount(), IsOk());
  EXPECT_EQ(Lives(fusectl, b_conn), "ENOENT");
  EXPECT_THAT(Names(fusectl), IsOkAndHolds(Not(Contains(b_conn))));
  EXPECT_THAT(Drain(notify), IsOkAndHolds(b_gone));
  EXPECT_THAT(a->Unmount(), IsOk());
  EXPECT_THAT(c->Unmount(), IsOk());
}

// A connection's number is reused: an anonymous device gets the lowest free
// minor (fs/super.c:get_anon_bdev, ida_alloc_range), so a mount made after
// another's superblock died gets its number. Its fusectl directory is a new
// inode with another number (fs/fuse/control.c:fuse_ctl_add_dentry:
// new_inode, get_next_ino), which tells the two apart through the detached
// mount.
TEST(FusectlFactsTest, AReusedNumberIsANewDirectory) {
  std::string src = Path(TestTmp(), "reuse_src");
  std::string mnt = Path(TestTmp(), "reuse_mnt");
  ASSERT_THAT(Mkdir(src), IsOk());
  ASSERT_THAT(Mkdir(mnt), IsOk());
  ASSERT_OK_AND_ASSIGN(FileDescriptor fusectl, DetachedFusectl());
  MountSpec spec = {
      .source = src, .mountpoint = mnt, .cache_db = "/cache/reuse.db"};
  ASSERT_OK_AND_ASSIGN(std::unique_ptr<DcfsMount> first,
                       DcfsMount::Start(spec));
  ASSERT_OK_AND_ASSIGN(std::string first_conn, ConnectionOf(mnt));
  ASSERT_OK_AND_ASSIGN(struct stat first_dir,
                       BackingFstatat(fusectl, first_conn));
  ASSERT_THAT(first->Unmount(), IsOk());
  ASSERT_EQ(Lives(fusectl, first_conn), "ENOENT");

  ASSERT_OK_AND_ASSIGN(std::unique_ptr<DcfsMount> second,
                       DcfsMount::Start(spec));
  ASSERT_OK_AND_ASSIGN(std::string second_conn, ConnectionOf(mnt));
  EXPECT_EQ(second_conn, first_conn);
  ASSERT_OK_AND_ASSIGN(struct stat second_dir,
                       BackingFstatat(fusectl, second_conn));
  EXPECT_NE(second_dir.st_ino, first_dir.st_ino);
  EXPECT_THAT(second->Unmount(), IsOk());
}

// This guest declares that the sampler never mounts fusectl
// (kernel_facts_fusectl_test's no_sampler_fusectl): the test below needs the
// last mount to be its own, and the sampler's would keep the superblock alive.
TEST(FusectlFactsTest, TheSamplerHoldsNoFusectl) {
  int sampler = 0;
  for (const TaskFacts &task : ReadSnapshot("/proc", "/sys", {}).tasks) {
    if (task.name != "mem_sampler") continue;
    ++sampler;
    EXPECT_FALSE(HoldsFusectl("/proc", task.tgid)) << "pid " << task.tgid;
  }
  EXPECT_EQ(sampler, 1);
}

// fusectl has one superblock (fs/fuse/control.c:fuse_control_sb), shared
// by its mounts (fuse_ctl_get_tree: get_tree_single), killed with the last
// (fuse_ctl_kill_sb). While a mount is held a live connection's directory
// keeps its inode number; after the last has gone the next mount's
// fuse_ctl_fill_super makes it again with a new one (fuse_ctl_add_dentry:
// new_inode, get_next_ino; Linux v6.12, v6.18, v7.3-rc7): the number names
// a connection only within a held mount's life (dcfs/fusectl.h,
// ConnectionLives). The connection is the test's own, on /dev/fuse with no
// daemon; nothing else holds fusectl (no dcfs, nothing at /sys).
TEST(FusectlFactsTest, ARemountedFusectlRenumbersALiveConnection) {
  ASSERT_THAT(UnmountFusectlAtSys(), IsOk());
  std::string mnt = Path(TestTmp(), "renumber_mnt");
  ASSERT_THAT(Mkdir(mnt), IsOk());
  ASSERT_OK_AND_ASSIGN(FileDescriptor device,
                       BackingOpenat(DirFd::Cwd(), "/dev/fuse", O_RDWR));
  std::string data = FuseMountData(device);
  ASSERT_THAT(BackingMount("renumber", mnt, "fuse", 0, data.c_str()), IsOk());
  // AT_STATX_DONT_SYNC: the root answers from its inode, with no request
  // (fs/fuse/dir.c:fuse_update_get_attr), which nothing would serve.
  ASSERT_OK_AND_ASSIGN(
      struct statx root,
      BackingStatx(DirFd::Cwd(), mnt, AT_STATX_DONT_SYNC, STATX_BASIC_STATS));
  std::string conn = absl::StrCat(root.stx_dev_minor);

  ASSERT_OK_AND_ASSIGN(FileDescriptor first, DetachedFusectl());
  ASSERT_OK_AND_ASSIGN(struct stat held, BackingFstatat(first, conn));
  {
    ASSERT_OK_AND_ASSIGN(FileDescriptor second, DetachedFusectl());
    ASSERT_OK_AND_ASSIGN(struct stat through_second,
                         BackingFstatat(second, conn));
    EXPECT_EQ(through_second.st_ino, held.st_ino) << "the same superblock";
  }
  ASSERT_OK_AND_ASSIGN(struct stat after_second, BackingFstatat(first, conn));
  EXPECT_EQ(after_second.st_ino, held.st_ino) << "kept while a mount is held";
  ASSERT_THAT(first.Close(), IsOk());  // The last mount: the superblock dies.

  ASSERT_OK_AND_ASSIGN(FileDescriptor third, DetachedFusectl());
  ASSERT_OK_AND_ASSIGN(struct stat remade, BackingFstatat(third, conn));
  EXPECT_NE(remade.st_ino, held.st_ino) << "made again after the last mount";
  ASSERT_THAT(device.Close(), IsOk());
  EXPECT_THAT(BackingUmount2(mnt, 0), IsOk());
}

// How a dead mount's last hold on its superblock goes.
enum class Hold {
  // No file open: the attached mount alone; umount(2) ends it.
  kAttached,
  // A file open, then `umount -l`; the file's close ends it.
  kOpenDetached,
  // A file open and closed while the mount is attached; umount(2) ends it.
  kClosedFirst,
  // A shared writable mapping of a file whose descriptor is closed, then
  // `umount -l`; munmap(2) ends it, and until then a write through the
  // mapping reaches the backing file. The mapping maps the open's backing
  // file (fs/backing-file.c:backing_file_mmap, vma_set_file), which holds
  // the FUSE file's path (backing_file_open's path_get).
  kMapping,
};

// How the daemon left the mount: killed (the connection aborted, no
// DESTROY) or stopped by SIGTERM (dcfs aborts the connection itself,
// main.cc:AbortConnection).
enum class Stop { kKill, kTerm };

// The connection of a dcfs mount whose daemon `stop` ended lives exactly as
// long as `hold`, seen through a detached fusectl mount, and its going is
// an event from Linux 6.17 on and none before.
void ExpectTheConnectionLivesWhileHeld(Hold hold, Stop stop) {
  std::string tag =
      absl::StrCat(static_cast<int>(hold), "_", static_cast<int>(stop));
  std::string src = Path(TestTmp(), absl::StrCat("held_src_", tag));
  std::string mnt = Path(TestTmp(), absl::StrCat("held_mnt_", tag));
  ASSERT_THAT(Mkdir(src), IsOk());
  ASSERT_THAT(Mkdir(mnt), IsOk());
  ASSERT_THAT(MakeFile(Path(src, "f")), IsOk());
  ASSERT_OK_AND_ASSIGN(FileDescriptor fusectl, DetachedFusectl());
  ASSERT_OK_AND_ASSIGN(
      std::unique_ptr<DcfsMount> daemon,
      DcfsMount::Start({.source = src,
                        .mountpoint = mnt,
                        .cache_db = absl::StrCat("/cache/held_", tag, ".db")}));
  ASSERT_OK_AND_ASSIGN(std::string conn, ConnectionOf(mnt));
  ASSERT_EQ(Lives(fusectl, conn), "ok");
  ASSERT_OK_AND_ASSIGN(FileDescriptor notify, WatchRemovals(fusectl));

  ASSERT_OK_AND_ASSIGN(FileDescriptor file,
                       syscalls::open(Path(mnt, "f"), O_RDWR));
  void *mapping = nullptr;
  size_t length = 0;
  if (hold == Hold::kMapping) {
    int64_t vm_page = sysconf(_SC_PAGESIZE);
    ASSERT_NE(vm_page, -1);
    length = static_cast<size_t>(vm_page);
    ASSERT_OK_AND_ASSIGN(mapping,
                         syscalls::mmap(nullptr, length, PROT_READ | PROT_WRITE,
                                        MAP_SHARED, file, 0));
  }
  // The mapping holds the backing file, not the descriptor (fs/fuse/
  // passthrough.c:fuse_passthrough_mmap). A close while the daemon lives is
  // answered (FUSE_FLUSH, FUSE_RELEASE).
  if (hold == Hold::kAttached || hold == Hold::kMapping) {
    EXPECT_THAT(file.Close(), IsOk());
  }
  if (stop == Stop::kKill) {
    ASSERT_THAT(daemon->Kill(), IsOk());
  } else {
    ASSERT_OK_AND_ASSIGN(pid_t pid, daemon->Running());
    ASSERT_THAT(syscalls::kill(pid, SIGTERM), IsOk());
  }
  EXPECT_THAT(daemon->Reap(), IsOk());
  EXPECT_EQ(Lives(fusectl, conn), "ok") << "after the daemon's end";

  switch (hold) {
    case Hold::kAttached:
      EXPECT_THAT(Drain(notify), IsOkAndHolds(IsEmpty()));
      ASSERT_THAT(BackingUmount2(mnt, 0), IsOk());
      break;
    case Hold::kOpenDetached:
      ASSERT_THAT(BackingUmount2(mnt, MNT_DETACH), IsOk());
      EXPECT_EQ(Lives(fusectl, conn), "ok") << "after umount -l";
      EXPECT_THAT(Drain(notify), IsOkAndHolds(IsEmpty()));
      // FUSE_FLUSH to the dead connection (fs/fuse/file.c:fuse_flush).
      EXPECT_EQ(Result(file.Close()), "ENOTCONN");
      break;
    case Hold::kClosedFirst:
      EXPECT_EQ(Result(file.Close()), "ENOTCONN");
      EXPECT_EQ(Lives(fusectl, conn), "ok") << "after the close";
      EXPECT_THAT(Drain(notify), IsOkAndHolds(IsEmpty()));
      ASSERT_THAT(BackingUmount2(mnt, 0), IsOk());
      break;
    case Hold::kMapping:
      ASSERT_THAT(BackingUmount2(mnt, MNT_DETACH), IsOk());
      EXPECT_EQ(Lives(fusectl, conn), "ok") << "after umount -l";
      std::memcpy(mapping, "X", 1);
      EXPECT_THAT(syscalls::msync(mapping, length, MS_SYNC), IsOk());
      EXPECT_THAT(ReadFileToString(Path(src, "f")),
                  IsOkAndHolds("Xest-data\n"));
      EXPECT_EQ(Lives(fusectl, conn), "ok") << "after the write";
      EXPECT_THAT(Drain(notify), IsOkAndHolds(IsEmpty()));
      EXPECT_THAT(syscalls::munmap(mapping, length), IsOk());
      break;
  }
  // The last hold gone, the superblock is killed before the call that let
  // it go returns (the detached mount's last mntput runs cleanup_mnt as task
  // work on the way back to user space: fs/namespace.c:mntput_no_expire).
  EXPECT_EQ(Lives(fusectl, conn), "ENOENT") << "after the last hold";
  ASSERT_OK_AND_ASSIGN(std::vector<std::string> gone, GoneEvents(conn));
  EXPECT_THAT(Drain(notify), IsOkAndHolds(gone));
}

TEST(FusectlFactsTest, AttachedAfterAKill) {
  ExpectTheConnectionLivesWhileHeld(Hold::kAttached, Stop::kKill);
}

TEST(FusectlFactsTest, OpenFileAfterUmountLAfterAKill) {
  ExpectTheConnectionLivesWhileHeld(Hold::kOpenDetached, Stop::kKill);
}

TEST(FusectlFactsTest, OpenFileAfterUmountLAfterATerm) {
  ExpectTheConnectionLivesWhileHeld(Hold::kOpenDetached, Stop::kTerm);
}

TEST(FusectlFactsTest, ClosedWhileAttachedAfterAKill) {
  ExpectTheConnectionLivesWhileHeld(Hold::kClosedFirst, Stop::kKill);
}

TEST(FusectlFactsTest, MappingAfterUmountLAfterAKill) {
  ExpectTheConnectionLivesWhileHeld(Hold::kMapping, Stop::kKill);
}

// A passthrough read through a dead mount reads the backing file and moves
// its access time (fs/fuse/passthrough.c:fuse_passthrough_read_iter: no
// connection check), and invalidates the FUSE inode's access time
// (fuse_file_accessed, fs/fuse/dir.c:fuse_invalidate_atime): a stat that
// answered from the kernel's cache before the read needs the daemon after it.
TEST(FusectlFactsTest, APassthroughReadOnADeadMountMovesTheBackingAtime) {
  std::string src = Path(TestTmp(), "atime_src");
  std::string mnt = Path(TestTmp(), "atime_mnt");
  ASSERT_THAT(Mkdir(src), IsOk());
  ASSERT_THAT(Mkdir(mnt), IsOk());
  std::string f = Path(src, "f");
  ASSERT_THAT(MakeFile(f), IsOk());
  // chosen: one second after the epoch, older than the modification time,
  // so that relatime moves it at the read (fs/inode.c:relatime_need_update).
  struct timespec times[2] = {{.tv_sec = 1, .tv_nsec = 0},
                              {.tv_sec = 0, .tv_nsec = UTIME_OMIT}};
  ASSERT_THAT(BackingUtimensat(DirFd::Cwd(), f, times, 0), IsOk());
  ASSERT_OK_AND_ASSIGN(
      std::unique_ptr<DcfsMount> daemon,
      DcfsMount::Start(
          {.source = src, .mountpoint = mnt, .cache_db = "/cache/atime.db"}));
  ASSERT_OK_AND_ASSIGN(FileDescriptor reader,
                       syscalls::open(Path(mnt, "f"), O_RDONLY));
  ASSERT_THAT(BackingFstatat(DirFd::Cwd(), Path(mnt, "f")), IsOk());
  ASSERT_THAT(daemon->Kill(), IsOk());
  EXPECT_THAT(daemon->Reap(), IsOk());

  EXPECT_EQ(Result(BackingFstatat(DirFd::Cwd(), Path(mnt, "f")).status()), "ok")
      << "before the read";
  char byte = 0;
  EXPECT_THAT(BackingPread(reader, &byte, 1, 0), IsOkAndHolds(1));
  ASSERT_OK_AND_ASSIGN(struct stat backing, BackingFstatat(DirFd::Cwd(), f));
  EXPECT_GT(backing.st_atim.tv_sec, 1);
  EXPECT_EQ(Result(BackingFstatat(DirFd::Cwd(), Path(mnt, "f")).status()),
            "ENOTCONN")
      << "after the read";
  EXPECT_EQ(Result(reader.Close()), "ENOTCONN");
  EXPECT_THAT(BackingUmount2(mnt, 0), IsOk());
}

}  // namespace
}  // namespace dcfs
