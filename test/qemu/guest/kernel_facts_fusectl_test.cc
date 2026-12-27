// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
// What a detached fusectl mount, as dcfs makes one, shows of a dead FUSE
// mount's connection (row F1630, option 1; bedrock/fusectl.h): the facts the
// start's "is the dead connection still there" rests on. There is one fusectl
// superblock (fs/fuse/control.c:fuse_control_sb); a connection's directory
// goes only when its FUSE superblock is killed (fs/fuse/inode.c:
// fuse_sb_destroy, fuse_conn_destroy, fuse_ctl_remove_conn), not at abort.
// Kernel citations are path:symbol, read at Linux v6.12, v6.18 and
// v7.3-rc7; the test runs on 6.12, 6.18 and the latest kernel.
// include-cleaner attributes struct iovec to this header, not <sys/uio.h>.
#include <bits/types/struct_iovec.h>
#include <fcntl.h>
#include <linux/fuse.h>
#include <linux/mount.h>
#include <linux/quota.h>
#include <linux/stat.h>
#include <sched.h>
#include <sys/inotify.h>
#include <sys/mman.h>
#include <sys/mount.h>  // IWYU pragma: keep (MNT_DETACH)
#include <sys/socket.h>
#include <sys/stat.h>
#include <sys/statfs.h>
#include <sys/sysmacros.h>
#include <sys/types.h>
#include <sys/utsname.h>
#include <unistd.h>

#include <algorithm>
#include <array>
#include <atomic>
#include <bit>
#include <cerrno>
#include <csignal>
#include <cstddef>
#include <cstdint>
#include <ctime>
#include <functional>
#include <future>
#include <memory>
#include <optional>
#include <span>
#include <string>
#include <string_view>
#include <thread>
#include <utility>
#include <vector>

#include "absl/algorithm/container.h"
#include "absl/base/nullability.h"
#include "absl/log/log.h"
#include "absl/status/status.h"
#include "absl/status/status_macros.h"
#include "absl/status/status_matchers.h"
#include "absl/status/statusor.h"
#include "absl/strings/numbers.h"
#include "absl/strings/str_cat.h"
#include "absl/strings/str_split.h"
#include "absl/synchronization/notification.h"
#include "bedrock/backing_syscalls.h"
#include "bedrock/dirents.h"
#include "bedrock/fd.h"
#include "bedrock/fusectl.h"
#include "bedrock/span_of.h"
#include "bedrock/status.h"
#include "bedrock/syscalls.h"
#include "bedrock/syscalls_process.h"
#include "bedrock/testonly/assert_ok_and_assign.h"
#include "bedrock/testonly/files.h"
#include "fusewire/fuse_wire.h"
#include "fusewire/testonly/raw_fuse.h"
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
using ::testing::SizeIs;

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
constexpr std::pair<int, int> kRemovalIsAnEvent = {6, 17};
// The first kernel that takes no notification on an aborted connection
// (fs/fuse/dev.c:fuse_dev_do_write).
constexpr std::pair<int, int> kNoNotifyOnceAborted = {7, 2};

std::string Result(const absl::Status &status) {
  if (status.ok()) return "ok";
  return ErrnoToErrorName(StatusToErrno(status));
}

std::string Path(std::string_view dir, std::string_view name) {
  return absl::StrCat(dir, "/", name);
}

absl::StatusOr<bool> FusectlMountedAtSys() {
  absl::StatusOr<FileDescriptor> dir =
      BackingOpenat(DirFd::kCwd, kFusectl, O_PATH | O_DIRECTORY);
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

// fusectl, mounted detached as dcfs mounts it for itself (bedrock/fusectl.h).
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
    RETURN_IF_ERROR(ForEachDirentName(
        std::span<const char>(buf).first(static_cast<size_t>(n)),
        [&](std::string_view name) { names.emplace_back(name); }));
  }
  absl::c_sort(names);
  return names;
}

// The name of the FUSE connection of the mount at `mnt`: the minor of its
// device (fs/fuse/control.c:fuse_ctl_add_conn names it by fc->dev, the
// superblock's s_dev).
absl::StatusOr<std::string> ConnectionOf(std::string_view mnt) {
  // AT_STATX_DONT_SYNC: the root answers from its inode, with no request
  // (fs/fuse/dir.c:fuse_update_get_attr).
  ASSIGN_OR_RETURN(
      struct statx root,
      BackingStatx(DirFd::kCwd, mnt, AT_STATX_DONT_SYNC, STATX_BASIC_STATS));
  // An anonymous device: major 0 (fs/super.c:get_anon_bdev). The probe's
  // special file has the number st_dev gives, which is what the daemon reads.
  if (root.stx_dev_major != 0) {
    return InternalErrorBuilder() << "st_dev major " << root.stx_dev_major;
  }
  return absl::StrCat(root.stx_dev_minor);
}

// "ok" while the connection `name`'s directory is in the fusectl mount
// `fusectl`, else the errno of looking it up.
std::string Lives(const FileDescriptor &fusectl, std::string_view name) {
  return Result(BackingFstatat(fusectl, name).status());
}

// Whether the running kernel is `at_least` (major and minor version) or later.
absl::StatusOr<bool> KernelIs(std::pair<int, int> at_least) {
  ASSIGN_OR_RETURN(struct utsname names, syscalls::uname());
  std::vector<std::string_view> parts =
      absl::StrSplit(names.release, absl::MaxSplits('.', 2));
  std::pair<int, int> running;
  if (parts.size() < 2 || !absl::SimpleAtoi(parts[0], &running.first) ||
      !absl::SimpleAtoi(parts[1], &running.second)) {
    return InternalErrorBuilder() << "release " << names.release;
  }
  return running >= at_least;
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
  alignas(inotify_event) std::array<char, kEventBuffer> buf = {};
  for (;;) {
    absl::StatusOr<size_t> n = BackingRead(notify, buf.data(), buf.size());
    if (!n.ok() && StatusToErrno(n.status()) == EAGAIN) return events;
    if (!n.ok()) return n.status();
    std::span<const char> pending = std::span<const char>(buf).first(*n);
    while (!pending.empty()) {
      auto e = Load<inotify_event>(pending);
      std::span<const char> name =
          pending.subspan(sizeof(inotify_event), e.len);
      std::string what = absl::StrCat("event ", e.mask);
      if (e.mask == (IN_DELETE | IN_ISDIR)) what = "delete";
      events.push_back(absl::StrCat(
          what, " ",
          e.len > 0 ? std::string(name.begin(), std::ranges::find(name, '\0'))
                    : ""));
      pending = pending.subspan(sizeof(inotify_event) + e.len);
    }
  }
}

// The events the going of connection `name` queues on this kernel.
absl::StatusOr<std::vector<std::string>> GoneEvents(std::string_view name) {
  ASSIGN_OR_RETURN(bool event, KernelIs(kRemovalIsAnEvent));
  if (!event) return std::vector<std::string>();
  return std::vector<std::string>{absl::StrCat("delete ", name)};
}

absl::Status MakeFile(std::string_view path) {
  return WriteStringToFile(path, "test-data\n");
}

// Asks the kernel whether a superblock has the device number of a mount, with
// quotactl(2) given a block special file of that number (fs/quota/quota.c:
// SYSCALL_DEFINE4(quotactl), quotactl_block: lookup_bdev takes the special
// file's i_rdev, user_get_super finds the superblock by s_dev and takes its
// s_umount, which kill_sb holds exclusively to the end of
// generic_shutdown_super; a superblock that is dying or gone is NULL, ENODEV; a
// live one reaches do_quotactl, whose `!sb->s_qcop` is ENOSYS for FUSE, before
// anything is read or written: Linux v6.12, v6.18, v7.3-rc7). The node is made
// in a tmpfs of the probe's own, held detached, and opened O_PATH: it names the
// device number and holds no filesystem of the mount's.
class SuperProbe {
 public:
  static absl::StatusOr<SuperProbe> Make(unsigned int minor_number) {
    ASSIGN_OR_RETURN(FileDescriptor context, syscalls::fsopen("tmpfs", 0));
    RETURN_IF_ERROR(syscalls::fsconfig(context, FSCONFIG_CMD_CREATE));
    ASSIGN_OR_RETURN(FileDescriptor tmpfs, syscalls::fsmount(context, 0, 0));
    RETURN_IF_ERROR(
        BackingMknodat(tmpfs, "dev", S_IFBLK | 0600, makedev(0, minor_number)));
    ASSIGN_OR_RETURN(FileDescriptor node, BackingOpenat(tmpfs, "dev", O_PATH));
    return SuperProbe(std::move(tmpfs), std::move(node));
  }

  // "ENOSYS": a superblock with the number is alive. "ENODEV": none is (or
  // the kernel has no block layer: a caller asks of a live mount first).
  std::string Ask() const {
    std::string path = ProcFdPath(node_);
    return Result(
        syscalls::quotactl(QCMD(Q_GETFMT, USRQUOTA), path.c_str(), 0, nullptr));
  }

 private:
  SuperProbe(FileDescriptor tmpfs, FileDescriptor node)
      : tmpfs_(std::move(tmpfs)), node_(std::move(node)) {}

  FileDescriptor tmpfs_;
  FileDescriptor node_;
};

// What a serving thread saw when the device read of a FUSE mount failed.
struct StopSight {
  std::string realtime;        // whether the thread is a real-time one
  std::string read_result;     // the errno of the read that ended the service
  std::string lookup_at_once;  // the connection's directory, then
  std::string barrier;         // the probe, then
  std::string lookup_after;    // the directory after it
};

// A FUSE mount served by the test alone: it reads the requests (FUSE_INIT, the
// only one before anything is looked up) and answers none. Mounted on `mnt`
// with the connection's number known, and a probe of it.
class BareMount {
 public:
  static absl::StatusOr<std::unique_ptr<BareMount>> Make(std::string mnt) {
    ASSIGN_OR_RETURN(FileDescriptor device,
                     BackingOpenat(DirFd::kCwd, "/dev/fuse", O_RDWR));
    std::string data = FuseMountData(device);
    RETURN_IF_ERROR(BackingMount("bare", mnt, "fuse", 0, data.c_str()));
    // AT_STATX_DONT_SYNC: the root answers from its inode, with no request.
    ASSIGN_OR_RETURN(
        struct statx root,
        BackingStatx(DirFd::kCwd, mnt, AT_STATX_DONT_SYNC, STATX_BASIC_STATS));
    if (root.stx_dev_major != 0) {
      return absl::InternalError(
          absl::StrCat("st_dev major ", root.stx_dev_major));
    }
    ASSIGN_OR_RETURN(SuperProbe probe, SuperProbe::Make(root.stx_dev_minor));
    return std::unique_ptr<BareMount>(
        new BareMount(std::move(device), std::move(mnt), std::move(probe),
                      absl::StrCat(root.stx_dev_minor)));
  }

  const std::string &conn() const { return conn_; }
  const SuperProbe &probe() const { return probe_; }
  const FileDescriptor &device() const { return device_; }

  // A thread still serving at the end (a failed test) is ended by a lazy
  // unmount, which kills the superblock if nothing holds it.
  ~BareMount() {
    if (!thread_.joinable()) return;
    BackingUmount2(mnt_, MNT_DETACH).IgnoreError();
    thread_.join();
  }
  BareMount(const BareMount &) = delete;
  BareMount &operator=(const BareMount &) = delete;
  BareMount(BareMount &&) = delete;
  BareMount &operator=(BareMount &&) = delete;

  // Serves on a thread until a device read fails, then looks at the
  // connection in `fusectl`: at once, through the probe, and again. Returns
  // once the thread has read the one request.
  void Serve(const FileDescriptor &fusectl) {
    thread_ = std::thread([this, &fusectl] {
      // A real-time thread runs as soon as the abort wakes it, at the next
      // point the kernel lets the unmounting task be preempted, which the
      // guest's one CPU would otherwise give it only after the unmount.
      sight_.realtime = Result(syscalls::sched_setscheduler(0, SCHED_FIFO, 1));
      std::vector<char> buf(kRequestBuffer);
      bool first = true;
      for (;;) {
        absl::StatusOr<size_t> n = BackingRead(device_, buf.data(), buf.size());
        if (!n.ok()) {
          sight_.read_result = Result(n.status());
          break;
        }
        if (first) read_one_.Notify();
        first = false;
      }
      sight_.lookup_at_once = Lives(fusectl, conn_);
      sight_.barrier = probe_.Ask();
      sight_.lookup_after = Lives(fusectl, conn_);
    });
    read_one_.WaitForNotification();
  }

  // The sight of the thread, once it has ended.
  const StopSight &Join() {
    thread_.join();
    return sight_;
  }

 private:
  // chosen: libfuse's default buffer, room for the largest request.
  static constexpr size_t kRequestBuffer = 1 << 20;

  BareMount(FileDescriptor device, std::string mnt, SuperProbe probe,
            std::string conn)
      : device_(std::move(device)),
        mnt_(std::move(mnt)),
        probe_(std::move(probe)),
        conn_(std::move(conn)) {}

  FileDescriptor device_;
  std::string mnt_;
  SuperProbe probe_;
  std::string conn_;
  std::thread thread_;
  absl::Notification read_one_;
  StopSight sight_;
};

// A child process in a mount namespace of its own, with a private copy of
// the mount at `mnt`, which it unmounts (in its namespace) when told.
class Child {
 public:
  // Forks the child of `fuse`'s mount and returns once it holds its namespace
  // and is waiting. It closes its copy of the device, which would keep the
  // connection from its abort.
  static absl::StatusOr<Child> InOwnNamespace(RawFuse &fuse) {
    ASSIGN_OR_RETURN(auto sockets,
                     syscalls::socketpair(AF_UNIX, SOCK_STREAM, 0));
    ASSIGN_OR_RETURN(pid_t pid, syscalls::fork());
    if (pid == 0) {
      sockets.first.Close().IgnoreError();
      if (!fuse.Die().ok()) syscalls::_exit(1);
      RunChild(sockets.second, fuse.mountpoint());
    }
    // Each side closes the other's end, so that a death is an end of file.
    RETURN_IF_ERROR(sockets.second.Close());
    Child child(pid, std::move(sockets.first));
    ASSIGN_OR_RETURN(char ready, child.Receive());
    if (ready != 'r') return absl::InternalError("the child has no namespace");
    return child;
  }

  Child(Child &&other) noexcept
      : pid_(std::exchange(other.pid_, 0)), socket_(std::move(other.socket_)) {}
  Child &operator=(Child &&) = delete;
  Child(const Child &) = delete;
  Child &operator=(const Child &) = delete;

  // The socket closed, the child ends by the end of its read.
  ~Child() {
    if (pid_ == 0) return;
    socket_.Close().IgnoreError();
    syscalls::waitpid(pid_, nullptr, 0).status().IgnoreError();
  }

  // Tells the child to unmount its copy and returns once it has: the unmount
  // of the last mount of the superblock, a call that returns after kill_sb.
  absl::Status Unmount() {
    char go = 'g';
    RETURN_IF_ERROR(BackingWrite(socket_, &go, 1).status());
    ASSIGN_OR_RETURN(char done, Receive());
    if (done != 'd') return absl::InternalError("the child's unmount failed");
    return absl::OkStatus();
  }

  pid_t pid() const { return pid_; }

 private:
  Child(pid_t pid, FileDescriptor socket)
      : pid_(pid), socket_(std::move(socket)) {}

  absl::StatusOr<char> Receive() {
    char byte = 0;
    ASSIGN_OR_RETURN(size_t n, BackingRead(socket_, &byte, 1));
    if (n != 1) return absl::InternalError("the child ended");
    return byte;
  }

  // In the child, which has the test's one thread: calls only the syscall
  // layer, and ends with _exit.
  [[noreturn]] static void RunChild(const FileDescriptor &socket,
                                    const std::string &mnt) {
    absl::Status status = syscalls::unshare(CLONE_NEWNS);
    if (status.ok()) {
      status =
          BackingMount(nullptr, "/", nullptr, MS_REC | MS_PRIVATE, nullptr);
    }
    char ready = status.ok() ? 'r' : 'f';
    char go = 0;
    if (BackingWrite(socket, &ready, 1).ok() && status.ok() &&
        BackingRead(socket, &go, 1).ok() && go == 'g') {
      char done = BackingUmount2(mnt, 0).ok() ? 'd' : 'f';
      BackingWrite(socket, &done, 1).status().IgnoreError();
    }
    syscalls::_exit(0);
  }

  pid_t pid_;
  FileDescriptor socket_;
};

// A detached fusectl mount lists the connections /sys/fs/fuse/connections
// lists: those made before it and after it, with or without fusectl mounted
// there; it is read-only and appears in no mount table, and an inotify watch
// on its root works through the read-only mount.
TEST(FusectlFactsTest, ADetachedMountListsTheSameConnections) {
  ASSERT_THAT(UnmountFusectlAtSys(), IsOk());
  std::string src = Path(TestTmp(), "same_src");
  ASSERT_THAT(Mkdir(src), IsOk());
  // Made before the fusectl mount.
  ASSERT_OK_AND_ASSIGN(std::unique_ptr<RawFuse> a,
                       MountMirror("same_mnt_a", src));
  ASSERT_OK_AND_ASSIGN(std::string a_conn, ConnectionOf(a->mountpoint()));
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
  ASSERT_OK_AND_ASSIGN(std::unique_ptr<RawFuse> b,
                       MountMirror("same_mnt_b", src));
  ASSERT_OK_AND_ASSIGN(std::string b_conn, ConnectionOf(b->mountpoint()));
  EXPECT_THAT(Names(fusectl), IsOkAndHolds(Contains(b_conn)));

  // The same superblock at /sys/fs/fuse/connections: the same names.
  ASSERT_THAT(MountFusectlAtSys(), IsOk());
  ASSERT_OK_AND_ASSIGN(std::vector<std::string> at_sys,
                       ListDirectory(kFusectl));
  EXPECT_THAT(Names(fusectl), IsOkAndHolds(at_sys));
  ASSERT_OK_AND_ASSIGN(struct stat sys_root,
                       BackingFstatat(DirFd::kCwd, kFusectl));
  ASSERT_OK_AND_ASSIGN(struct stat own_root, BackingFstat(fusectl));
  EXPECT_EQ(own_root.st_dev, sys_root.st_dev);

  // With /sys/fs/fuse/connections unmounted again, the detached mount alone
  // keeps the superblock, and a new connection is added to it.
  ASSERT_THAT(UnmountFusectlAtSys(), IsOk());
  ASSERT_OK_AND_ASSIGN(std::unique_ptr<RawFuse> c,
                       MountMirror("same_mnt_c", src));
  ASSERT_OK_AND_ASSIGN(std::string c_conn, ConnectionOf(c->mountpoint()));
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
  ASSERT_THAT(Mkdir(src), IsOk());
  ASSERT_OK_AND_ASSIGN(FileDescriptor fusectl, DetachedFusectl());
  ASSERT_OK_AND_ASSIGN(std::unique_ptr<RawFuse> first,
                       MountMirror("reuse_first", src));
  ASSERT_OK_AND_ASSIGN(std::string first_conn,
                       ConnectionOf(first->mountpoint()));
  ASSERT_OK_AND_ASSIGN(struct stat first_dir,
                       BackingFstatat(fusectl, first_conn));
  ASSERT_THAT(first->Unmount(), IsOk());
  ASSERT_EQ(Lives(fusectl, first_conn), "ENOENT");

  ASSERT_OK_AND_ASSIGN(std::unique_ptr<RawFuse> second,
                       MountMirror("reuse_second", src));
  ASSERT_OK_AND_ASSIGN(std::string second_conn,
                       ConnectionOf(second->mountpoint()));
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
// a connection only within a held mount's life (bedrock/fusectl.h,
// ConnectionLives). The connection is the test's own, on /dev/fuse with no
// daemon; nothing else holds fusectl (no dcfs, nothing at /sys).
TEST(FusectlFactsTest, ARemountedFusectlRenumbersALiveConnection) {
  ASSERT_THAT(UnmountFusectlAtSys(), IsOk());
  std::string mnt = Path(TestTmp(), "renumber_mnt");
  ASSERT_THAT(Mkdir(mnt), IsOk());
  ASSERT_OK_AND_ASSIGN(FileDescriptor device,
                       BackingOpenat(DirFd::kCwd, "/dev/fuse", O_RDWR));
  std::string data = FuseMountData(device);
  ASSERT_THAT(BackingMount("renumber", mnt, "fuse", 0, data.c_str()), IsOk());
  // AT_STATX_DONT_SYNC: the root answers from its inode, with no request
  // (fs/fuse/dir.c:fuse_update_get_attr), which nothing would serve.
  ASSERT_OK_AND_ASSIGN(
      struct statx root,
      BackingStatx(DirFd::kCwd, mnt, AT_STATX_DONT_SYNC, STATX_BASIC_STATS));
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

// The minor of the device that /proc/self/maps names for the mapping at
// `address`: a line is "START-END PERMS OFFSET MAJOR:MINOR INODE PATH", in
// hexadecimal up to the inode (Documentation/filesystems/proc.rst).
absl::StatusOr<uint32_t> DeviceMappedAt(const void *absl_nonnull address) {
  ASSIGN_OR_RETURN(std::string maps, ReadFileToString("/proc/self/maps"));
  std::string start =
      absl::StrCat(absl::Hex(std::bit_cast<uintptr_t>(address)), "-");
  for (std::string_view line : absl::StrSplit(maps, '\n')) {
    if (!line.starts_with(start)) continue;
    std::vector<std::string_view> fields =
        absl::StrSplit(line, ' ', absl::SkipEmpty());
    constexpr size_t kDevice = 3;
    constexpr std::string_view kAnonymous = "00:";
    uint32_t minor_number = 0;
    if (fields.size() > kDevice && fields[kDevice].starts_with(kAnonymous) &&
        absl::SimpleHexAtoi(fields[kDevice].substr(kAnonymous.size()),
                            &minor_number)) {
      return minor_number;
    }
    return InternalErrorBuilder() << "maps line " << line;
  }
  return NotFoundErrorBuilder() << "no mapping at " << start;
}

// The device of what the magic link `link` of the proc mount `proc` leads to,
// "MAJOR:MINOR", from the kernel's cache: AT_STATX_DONT_SYNC and a mask of 0
// send no request (fs/fuse/dir.c:fuse_update_get_attr).
absl::StatusOr<std::string> DeviceLinked(const FileDescriptor &proc,
                                         std::string_view link) {
  ASSIGN_OR_RETURN(struct statx stx,
                   BackingStatx(proc, link, AT_STATX_DONT_SYNC, /*mask=*/0));
  return absl::StrCat(stx.stx_dev_major, ":", stx.stx_dev_minor);
}

// The devices of the mounts that the mount namespace of process `pid` has:
// the third field of each mountinfo line, "MAJOR:MINOR" in decimal
// (Documentation/filesystems/proc.rst).
absl::StatusOr<std::vector<std::string>> DevicesMountedFor(pid_t pid) {
  ASSIGN_OR_RETURN(std::string text,
                   ReadFileToString(absl::StrCat("/proc/", pid, "/mountinfo")));
  std::vector<std::string> devices;
  for (std::string_view line : absl::StrSplit(text, '\n', absl::SkipEmpty())) {
    std::vector<std::string> fields = absl::StrSplit(line, ' ');
    constexpr size_t kDevice = 2;
    if (fields.size() <= kDevice) {
      return InternalErrorBuilder() << "mountinfo line " << line;
    }
    devices.push_back(fields[kDevice]);
  }
  return devices;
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
  // A bind mount of the mount: the original is unmounted, the clone's last
  // mount ends it.
  kBind,
  // The test process's current directory in the mount, then `umount -l`;
  // a chdir out of it ends it.
  kCwd,
  // A second mount namespace's copy of the mount (made private); the
  // original is unmounted, and the copy's unmount in that namespace ends it.
  kNamespace,
  // An open_tree(2) clone held by a descriptor (a detached mount); the
  // original is unmounted, and the descriptor's close ends it.
  kOpenTree,
};

// How the server left the mount: dead (its passthrough registrations stay with
// the connection) or stopped, its registrations ended first, as dcfs does at a
// SIGTERM (DirCacheFS::EndPassthrough). The connection is aborted either way.
enum class Stop { kKill, kTerm };

// The connection of a mount whose server `stop` ended lives exactly as
// long as `hold`, seen through a detached fusectl mount, and its going is
// an event from Linux 6.17 on and none before.
void ExpectTheConnectionLivesWhileHeld(Hold hold, Stop stop) {
  std::string tag =
      absl::StrCat(static_cast<int>(hold), "_", static_cast<int>(stop));
  std::string src = Path(TestTmp(), absl::StrCat("held_src_", tag));
  ASSERT_THAT(Mkdir(src), IsOk());
  ASSERT_THAT(MakeFile(Path(src, "f")), IsOk());
  ASSERT_OK_AND_ASSIGN(FileDescriptor fusectl, DetachedFusectl());
  ASSERT_OK_AND_ASSIGN(std::unique_ptr<RawFuse> server,
                       MountMirror(absl::StrCat("held_mnt_", tag), src));
  std::string mnt = server->mountpoint();
  ASSERT_OK_AND_ASSIGN(std::string conn, ConnectionOf(mnt));
  ASSERT_EQ(Lives(fusectl, conn), "ok");
  ASSERT_OK_AND_ASSIGN(FileDescriptor notify, WatchRemovals(fusectl));

  ASSERT_OK_AND_ASSIGN(FileDescriptor file, server->Serve([&mnt] {
    return syscalls::open(Path(mnt, "f"), O_RDWR);
  }));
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
  // passthrough.c:fuse_passthrough_mmap). A close while the server lives is
  // answered (FUSE_FLUSH, FUSE_RELEASE).
  if (hold != Hold::kOpenDetached && hold != Hold::kClosedFirst) {
    EXPECT_THAT(server->Serve([&]() -> absl::Status {
      RETURN_IF_ERROR(file.Close());
      return Barrier(*server);
    }),
                IsOk());
  }
  std::string bound = Path(TestTmp(), absl::StrCat("held_bound_", tag));
  std::unique_ptr<FileDescriptor> tree;
  std::unique_ptr<FileDescriptor> home;
  std::unique_ptr<Child> other_namespace;
  switch (hold) {
    case Hold::kBind:
      ASSERT_THAT(Mkdir(bound), IsOk());
      ASSERT_THAT(BackingMount(mnt.c_str(), bound, nullptr, MS_BIND, nullptr),
                  IsOk());
      break;
    case Hold::kCwd: {
      absl::StatusOr<FileDescriptor> cwd =
          BackingOpenat(DirFd::kCwd, ".", O_PATH | O_DIRECTORY);
      ASSERT_THAT(cwd, IsOk());
      home = std::make_unique<FileDescriptor>(*std::move(cwd));
      ASSERT_THAT(server->Serve([&mnt] { return syscalls::chdir(mnt); }),
                  IsOk());
      break;
    }
    case Hold::kNamespace: {
      absl::StatusOr<Child> child = Child::InOwnNamespace(*server);
      ASSERT_THAT(child, IsOk());
      other_namespace = std::make_unique<Child>(*std::move(child));
      break;
    }
    case Hold::kOpenTree: {
      absl::StatusOr<FileDescriptor> clone =
          syscalls::open_tree(DirFd::kCwd, mnt, OPEN_TREE_CLONE);
      ASSERT_THAT(clone, IsOk());
      tree = std::make_unique<FileDescriptor>(*std::move(clone));
      break;
    }
    default:
      break;
  }
  unsigned int connection_number = 0;
  ASSERT_TRUE(absl::SimpleAtoi(conn, &connection_number));
  ASSERT_OK_AND_ASSIGN(SuperProbe probe, SuperProbe::Make(connection_number));
  ASSERT_EQ(probe.Ask(), "ENOSYS");
  std::string device = absl::StrCat("0:", connection_number);
  ASSERT_OK_AND_ASSIGN(
      FileDescriptor proc,
      BackingOpenat(DirFd::kCwd, "/proc", O_PATH | O_DIRECTORY));
  if (stop == Stop::kTerm) ASSERT_THAT(server->EndRegistrations(), IsOk());
  ASSERT_THAT(server->Die(), IsOk());
  EXPECT_EQ(Lives(fusectl, conn), "ok") << "after the server's end";
  EXPECT_EQ(probe.Ask(), "ENOSYS") << "after the server's end";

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
      *static_cast<char *>(mapping) = 'X';
      EXPECT_THAT(syscalls::msync(mapping, length, MS_SYNC), IsOk());
      EXPECT_THAT(ReadFileToString(Path(src, "f")),
                  IsOkAndHolds("Xest-data\n"));
      EXPECT_EQ(Lives(fusectl, conn), "ok") << "after the write";
      EXPECT_THAT(DeviceMappedAt(mapping), IsOkAndHolds(connection_number))
          << "the mapping still names the dead mount's device";
      EXPECT_THAT(Drain(notify), IsOkAndHolds(IsEmpty()));
      EXPECT_THAT(syscalls::munmap(mapping, length), IsOk());
      break;
    case Hold::kBind:
      ASSERT_THAT(BackingUmount2(mnt, 0), IsOk());
      EXPECT_EQ(Lives(fusectl, conn), "ok") << "after the original's unmount";
      EXPECT_EQ(probe.Ask(), "ENOSYS");
      ASSERT_THAT(BackingUmount2(bound, 0), IsOk());
      break;
    case Hold::kCwd:
      ASSERT_THAT(BackingUmount2(mnt, MNT_DETACH), IsOk());
      EXPECT_EQ(Lives(fusectl, conn), "ok") << "after umount -l";
      EXPECT_EQ(probe.Ask(), "ENOSYS");
      EXPECT_THAT(DeviceLinked(proc, "self/cwd"), IsOkAndHolds(device));
      EXPECT_THAT(InChild([&proc]() -> absl::StatusOr<std::string> {
                    RETURN_IF_ERROR(syscalls::chroot("."));
                    return DeviceLinked(proc, "self/root");
                  }),
                  IsOkAndHolds(device));
      ASSERT_THAT(syscalls::fchdir(*home), IsOk());
      break;
    case Hold::kNamespace:
      ASSERT_THAT(BackingUmount2(mnt, 0), IsOk());
      EXPECT_EQ(Lives(fusectl, conn), "ok") << "after the original's unmount";
      EXPECT_EQ(probe.Ask(), "ENOSYS");
      EXPECT_THAT(DevicesMountedFor(syscalls::getpid()),
                  IsOkAndHolds(Not(Contains(device))));
      EXPECT_THAT(DevicesMountedFor(other_namespace->pid()),
                  IsOkAndHolds(Contains(device)));
      ASSERT_THAT(other_namespace->Unmount(), IsOk());
      break;
    case Hold::kOpenTree:
      ASSERT_THAT(BackingUmount2(mnt, 0), IsOk());
      EXPECT_EQ(Lives(fusectl, conn), "ok") << "after the original's unmount";
      EXPECT_EQ(probe.Ask(), "ENOSYS");
      ASSERT_THAT(tree->Close(), IsOk());
      break;
  }
  // The last hold gone, the superblock is killed before the call that let
  // it go returns (the detached mount's last mntput runs cleanup_mnt as task
  // work on the way back to user space: fs/namespace.c:mntput_no_expire).
  EXPECT_EQ(Lives(fusectl, conn), "ENOENT") << "after the last hold";
  EXPECT_EQ(probe.Ask(), "ENODEV") << "after the last hold";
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

TEST(FusectlFactsTest, MappingAfterUmountLAfterATerm) {
  ExpectTheConnectionLivesWhileHeld(Hold::kMapping, Stop::kTerm);
}

TEST(FusectlFactsTest, BindMountAfterATerm) {
  ExpectTheConnectionLivesWhileHeld(Hold::kBind, Stop::kTerm);
}

TEST(FusectlFactsTest, CwdAfterUmountLAfterATerm) {
  ExpectTheConnectionLivesWhileHeld(Hold::kCwd, Stop::kTerm);
}

TEST(FusectlFactsTest, AnotherNamespaceAfterATerm) {
  ExpectTheConnectionLivesWhileHeld(Hold::kNamespace, Stop::kTerm);
}

TEST(FusectlFactsTest, OpenTreeCloneAfterATerm) {
  ExpectTheConnectionLivesWhileHeld(Hold::kOpenTree, Stop::kTerm);
}

// A passthrough read through a dead mount reads the backing file and moves
// its access time (fs/fuse/passthrough.c:fuse_passthrough_read_iter: no
// connection check), and invalidates the FUSE inode's access time
// (fuse_file_accessed, fs/fuse/dir.c:fuse_invalidate_atime): a stat that
// answered from the kernel's cache before the read needs the server after it.
TEST(FusectlFactsTest, APassthroughReadOnADeadMountMovesTheBackingAtime) {
  std::string src = Path(TestTmp(), "atime_src");
  ASSERT_THAT(Mkdir(src), IsOk());
  std::string f = Path(src, "f");
  ASSERT_THAT(MakeFile(f), IsOk());
  // chosen: one second after the epoch, older than the modification time,
  // so that relatime moves it at the read (fs/inode.c:relatime_need_update).
  struct timespec times[2] = {{.tv_sec = 1, .tv_nsec = 0},
                              {.tv_sec = 0, .tv_nsec = UTIME_OMIT}};
  ASSERT_THAT(BackingUtimensat(DirFd::kCwd, f, times, 0), IsOk());
  ASSERT_OK_AND_ASSIGN(std::unique_ptr<RawFuse> server,
                       MountMirror("atime_mnt", src));
  std::string mnt = server->mountpoint();
  ASSERT_OK_AND_ASSIGN(FileDescriptor reader, server->Serve([&mnt] {
    return syscalls::open(Path(mnt, "f"), O_RDONLY);
  }));
  ASSERT_THAT(server->Die(), IsOk());

  EXPECT_EQ(Result(BackingFstatat(DirFd::kCwd, Path(mnt, "f")).status()), "ok")
      << "before the read";
  char byte = 0;
  EXPECT_THAT(BackingPread(reader, &byte, 1, 0), IsOkAndHolds(1));
  ASSERT_OK_AND_ASSIGN(struct stat backing, BackingFstatat(DirFd::kCwd, f));
  EXPECT_GT(backing.st_atim.tv_sec, 1);
  EXPECT_EQ(Result(BackingFstatat(DirFd::kCwd, Path(mnt, "f")).status()),
            "ENOTCONN")
      << "after the read";
  EXPECT_EQ(Result(reader.Close()), "ENOTCONN");
  EXPECT_THAT(BackingUmount2(mnt, 0), IsOk());
}

// The barrier row of the stop-time proof. A plain umount(2) of the last mount
// aborts the connection inside kill_sb (fs/fuse/inode.c:fuse_kill_sb_anon,
// fuse_sb_destroy, fuse_conn_destroy: fuse_abort_conn, fuse_wait_aborted,
// then under fuse_mutex fuse_ctl_remove_conn), with the superblock's s_umount
// held for writing (fs/super.c:deactivate_super), so the thread serving the
// mount sees its device read fail while the connection's directory may still
// be there. The probe's user_get_super takes s_umount shared, so it returns
// only after kill_sb has finished with the superblock; the lookup after it
// is then exact. Each round is a fresh mount and umount; the first lookup is
// recorded, not asserted: it is the race.
TEST(FusectlFactsTest, TheProbeWaitsForAPlainUnmountsTeardown) {
  // chosen: enough rounds for the first lookup to see both outcomes if the
  // kernel lets it; one round is a mount, an unmount and a thread.
  constexpr int kRounds = 200;
  std::string mnt = Path(TestTmp(), "barrier_mnt");
  ASSERT_THAT(Mkdir(mnt), IsOk());
  ASSERT_OK_AND_ASSIGN(FileDescriptor fusectl, DetachedFusectl());
  int gone_at_once = 0;
  int still_there_at_once = 0;
  for (int round = 0; round < kRounds; ++round) {
    ASSERT_OK_AND_ASSIGN(std::unique_ptr<BareMount> bare, BareMount::Make(mnt));
    ASSERT_EQ(bare->probe().Ask(), "ENOSYS") << "round " << round;
    ASSERT_EQ(Lives(fusectl, bare->conn()), "ok") << "round " << round;
    bare->Serve(fusectl);
    ASSERT_THAT(BackingUmount2(mnt, 0), IsOk());
    const StopSight &sight = bare->Join();
    EXPECT_EQ(sight.realtime, "ok");
    EXPECT_EQ(sight.read_result, "ENODEV") << "round " << round;
    EXPECT_EQ(sight.barrier, "ENODEV") << "round " << round;
    EXPECT_EQ(sight.lookup_after, "ENOENT") << "round " << round;
    if (sight.lookup_at_once == "ENOENT") ++gone_at_once;
    if (sight.lookup_at_once == "ok") ++still_there_at_once;
    EXPECT_THAT(sight.lookup_at_once, ::testing::AnyOf("ok", "ENOENT"))
        << "round " << round;
  }
  LOG(INFO) << "STOPPROOF rounds=" << kRounds
            << " first_lookup_gone=" << gone_at_once
            << " first_lookup_still_there=" << still_there_at_once;
  RecordProperty("first_lookup_gone", gone_at_once);
  RecordProperty("first_lookup_still_there", still_there_at_once);
}

// An abort that is not a kill_sb ends the device read too, and the barrier
// returns with the superblock alive: the probe says so and the directory
// stays, until the last mount goes.
enum class AbortBy {
  // The connection's `abort` file (fs/fuse/control.c:fuse_conn_abort_write).
  kAbortFile,
  // `umount -f` of a busy mount (fs/fuse/inode.c:fuse_umount_begin), which
  // fails EBUSY and leaves the mount.
  kForcedUnmount,
};

void ExpectAnAbortLeavesTheMount(AbortBy how) {
  std::string mnt =
      Path(TestTmp(), absl::StrCat("abort_mnt_", static_cast<int>(how)));
  ASSERT_THAT(Mkdir(mnt), IsOk());
  ASSERT_OK_AND_ASSIGN(FileDescriptor fusectl, DetachedFusectl());
  ASSERT_OK_AND_ASSIGN(std::unique_ptr<BareMount> bare, BareMount::Make(mnt));
  std::optional<FileDescriptor> holder;
  bare->Serve(fusectl);
  if (how == AbortBy::kAbortFile) {
    ASSERT_THAT(MountFusectlAtSys(), IsOk());
    ASSERT_OK_AND_ASSIGN(
        FileDescriptor abort_file,
        BackingOpenat(DirFd::kCwd, Path(Path(kFusectl, bare->conn()), "abort"),
                      O_WRONLY));
    ASSERT_THAT(BackingWrite(abort_file, "1", 1), IsOkAndHolds(1));
  } else {
    ASSERT_OK_AND_ASSIGN(holder,
                         BackingOpenat(DirFd::kCwd, mnt, O_PATH | O_DIRECTORY));
    EXPECT_EQ(Result(BackingUmount2(mnt, MNT_FORCE)), "EBUSY");
  }
  const StopSight &sight = bare->Join();
  // The same errno as kill_sb's. The abort file makes it ECONNABORTED only
  // for a server that was granted FUSE_ABORT_ERROR at INIT (fs/fuse/control.c:
  // fuse_conn_abort_write's abort_err), which dcfs does not ask for.
  EXPECT_EQ(sight.read_result, "ENODEV");
  EXPECT_EQ(sight.lookup_at_once, "ok");
  EXPECT_EQ(sight.barrier, "ENOSYS") << "the barrier returned: it is alive";
  EXPECT_EQ(sight.lookup_after, "ok");
  EXPECT_EQ(Lives(fusectl, bare->conn()), "ok");
  if (holder.has_value()) ASSERT_THAT(holder->Close(), IsOk());
  ASSERT_THAT(BackingUmount2(mnt, 0), IsOk());
  EXPECT_EQ(Lives(fusectl, bare->conn()), "ENOENT");
  EXPECT_EQ(bare->probe().Ask(), "ENODEV");
  ASSERT_THAT(UnmountFusectlAtSys(), IsOk());
}

TEST(FusectlFactsTest, TheAbortFileLeavesTheDirectoryAndTheBarrierReturns) {
  ExpectAnAbortLeavesTheMount(AbortBy::kAbortFile);
}

TEST(FusectlFactsTest, AForcedUnmountLeavesTheDirectoryAndTheBarrierReturns) {
  ExpectAnAbortLeavesTheMount(AbortBy::kForcedUnmount);
}

// What a server's writes to the device of a connection got once it had aborted
// it itself, each an errno's name or "ok".
struct AbortedWrites {
  std::string abort;
  std::string reply;
  std::string notification;
};

// Aborts connection `conn` of `fuse` through fusectl, then replies to the
// request `unique` that the server has in hand and sends a notification.
AbortedWrites AbortThenWrite(const RawFuse &fuse, std::string_view conn,
                             uint64_t unique) {
  auto write = [&fuse](std::string_view bytes) {
    return Result(
        BackingWrite(fuse.device(), bytes.data(), bytes.size()).status());
  };
  std::string abort =
      Result(WriteStringToFile(Path(Path(kFusectl, conn), "abort"), "1"));
  WireBytes<kFuseOutHeaderSize> reply =
      EncodeErrorReply(unique, ReplyError::Of<EIO>());
  WireBytes<kFuseInvalInodeSize> notification =
      EncodeInvalInode(kFile, /*offset=*/-1, /*length=*/0);
  return {.abort = std::move(abort),
          .reply = write(std::string_view(reply.data(), reply.size())),
          .notification = write(
              std::string_view(notification.data(), notification.size()))};
}

// An abort through fusectl while the server has a request in hand, on an
// initialized connection whose server was not granted FUSE_ABORT_ERROR, as
// dcfs's. The reply is ENOENT, as one that names no request
// (fs/fuse/dev.c:fuse_dev_do_write), and a notification EINVAL from Linux 7.2
// on and taken before; the caller gets ECONNABORTED (fuse_abort_conn,
// fuse_chan_abort at v7.3-rc7), a later one ENOTCONN, and the next read of the
// device is ENODEV (fuse_dev_do_read), as after an unmount.
TEST(FusectlFactsTest, AnAbortedConnectionTakesNoReplyAndReadsEnodev) {
  ASSERT_THAT(MountFusectlAtSys(), IsOk());
  ASSERT_OK_AND_ASSIGN(std::unique_ptr<RawFuse> fuse,
                       RawFuse::Mount("aborted_mnt", {}));
  ASSERT_THAT(
      fuse->Serve([&] { return BackingFstatat(DirFd::kCwd, fuse->In("f")); }),
      IsOk());
  ASSERT_OK_AND_ASSIGN(std::string conn, ConnectionOf(fuse->mountpoint()));
  std::vector<AbortedWrites> written;
  fuse->OnNext(FUSE_STATFS, [&](const RequestHeader &header) {
    written.push_back(AbortThenWrite(*fuse, conn, header.unique));
    return true;
  });
  EXPECT_EQ(Result(fuse->Serve([&] { return Barrier(*fuse); })),
            "ECONNABORTED");
  ASSERT_THAT(written, SizeIs(1));
  EXPECT_EQ(written[0].abort, "ok");
  EXPECT_EQ(written[0].reply, "ENOENT");
  ASSERT_OK_AND_ASSIGN(bool refused, KernelIs(kNoNotifyOnceAborted));
  EXPECT_EQ(written[0].notification, refused ? "EINVAL" : "ok");
  EXPECT_EQ(Result(Barrier(*fuse)), "ENOTCONN");
  std::array<char, kReadBuffer> buffer = {};
  EXPECT_EQ(
      Result(
          BackingRead(fuse->device(), buffer.data(), buffer.size()).status()),
      "ENODEV");
  ASSERT_THAT(fuse->Unmount(), IsOk());
  ASSERT_THAT(UnmountFusectlAtSys(), IsOk());
}

// The counters of the guest's disk, the one TEST_TMPDIR is on
// (/sys/block/vdb/stat; Documentation/block/stat.rst): read I/Os, read
// sectors, write I/Os, write sectors, flush I/Os.
enum Counter : size_t {
  kReadIos,
  kReadSectors,
  kWriteIos,
  kWriteSectors,
  kFlushIos,
};
// The column of each counter in the stat file (stat.rst's fields 1, 3, 5, 7
// and 16, counted from 0).
constexpr std::array<size_t, 5> kStatColumns = {0, 2, 4, 6, 15};

absl::StatusOr<std::vector<uint64_t>> DiskCounters(std::string_view disk) {
  ASSIGN_OR_RETURN(std::string text, ReadFileToString(absl::StrCat(
                                         "/sys/block/", disk, "/stat")));
  std::vector<std::string_view> fields =
      absl::StrSplit(text, absl::ByAnyChar(" \n"), absl::SkipEmpty());
  if (fields.size() <= kStatColumns[kFlushIos]) {
    return absl::InternalError("short stat");
  }
  std::vector<uint64_t> counters;
  for (size_t index : kStatColumns) {
    uint64_t value = 0;
    if (!absl::SimpleAtoi(fields[index], &value)) {
      return absl::InternalError(absl::StrCat("stat field ", index));
    }
    counters.push_back(value);
  }
  return counters;
}

// The counters of every block device of the guest, one after the other in
// the order of their names: no device moves while the probe runs.
absl::StatusOr<std::vector<uint64_t>> AllDiskCounters() {
  ASSIGN_OR_RETURN(std::vector<std::string> disks, ListDirectory("/sys/block"));
  absl::c_sort(disks);
  std::vector<uint64_t> all;
  for (const std::string &disk : disks) {
    ASSIGN_OR_RETURN(std::vector<uint64_t> counters, DiskCounters(disk));
    all.insert(all.end(), counters.begin(), counters.end());
  }
  return all;
}

// The probe asks of a superblock without touching a disk: with the guest
// disk's data all written and nothing else running, its request counters do
// not move across many probes of a live and of a dead superblock. The quota
// sync of every superblock (quotactl with no special file, the other
// iterate_supers walker without sync's whole-disk write) is not as quiet: it
// runs ext4's sync_fs (fs/quota/dquot.c:dquot_quota_sync), so the counters it
// moves are logged.
TEST(FusectlFactsTest, TheProbeDoesNoIoOnTheDisk) {
  constexpr int kProbes = 1000;
  ASSERT_OK_AND_ASSIGN(QuietWriteback quiet, QuietWriteback::Pin());
  std::string mnt = Path(TestTmp(), "io_mnt");
  ASSERT_THAT(Mkdir(mnt), IsOk());
  ASSERT_OK_AND_ASSIGN(std::unique_ptr<BareMount> bare, BareMount::Make(mnt));
  ASSERT_OK_AND_ASSIGN(
      FileDescriptor disk,
      BackingOpenat(DirFd::kCwd, TestTmp(), O_RDONLY | O_DIRECTORY));
  // The guest's disk (disks of the target) is among the devices compared.
  ASSERT_THAT(BackingFstatat(DirFd::kCwd, "/sys/block/vdb"), IsOk());
  ASSERT_THAT(BackingSyncfs(disk), IsOk());
  ASSERT_OK_AND_ASSIGN(std::vector<uint64_t> before, AllDiskCounters());
  for (int i = 0; i < kProbes; ++i) {
    ASSERT_EQ(bare->probe().Ask(), "ENOSYS");
  }
  ASSERT_OK_AND_ASSIGN(std::vector<uint64_t> alive, AllDiskCounters());
  EXPECT_EQ(alive, before) << "probes of a live superblock";
  ASSERT_THAT(BackingUmount2(mnt, 0), IsOk());
  ASSERT_OK_AND_ASSIGN(std::vector<uint64_t> unmounted, AllDiskCounters());
  for (int i = 0; i < kProbes; ++i) {
    ASSERT_EQ(bare->probe().Ask(), "ENODEV");
  }
  ASSERT_OK_AND_ASSIGN(std::vector<uint64_t> dead, AllDiskCounters());
  EXPECT_EQ(dead, unmounted) << "probes of a gone superblock";
  EXPECT_EQ(unmounted, before) << "the unmount";

  ASSERT_THAT(WriteStringToFile(Path(TestTmp(), "dirty"), "data\n"), IsOk());
  ASSERT_OK_AND_ASSIGN(std::vector<uint64_t> dirty, DiskCounters("vdb"));
  ASSERT_THAT(
      syscalls::quotactl(QCMD(Q_SYNC, USRQUOTA), std::nullopt, 0, nullptr),
      IsOk());
  ASSERT_OK_AND_ASSIGN(std::vector<uint64_t> synced, DiskCounters("vdb"));
  LOG(INFO) << "STOPPROOF quota sync of a dirty disk: write ios "
            << dirty[kWriteIos] << " -> " << synced[kWriteIos]
            << ", write sectors " << dirty[kWriteSectors] << " -> "
            << synced[kWriteSectors] << ", flush ios " << dirty[kFlushIos]
            << " -> " << synced[kFlushIos];
  EXPECT_GT(synced[kWriteIos], dirty[kWriteIos])
      << "the quota sync writes the dirty disk";
}

// `umount -f` of an idle mount aborts the connection before it unmounts
// (fs/namespace.c:do_umount calls umount_begin, fs/fuse/inode.c:
// fuse_umount_begin), so the serving thread's read fails ENODEV while the
// superblock is still alive: its probe may say ENOSYS (a miss: the proof is
// not made, which is the safe direction) or, if kill_sb has begun, wait and
// say ENODEV with the directory gone. It never says ENODEV with the directory
// present. systemd-shutdown's last pass unmounts so (umount2 with MNT_FORCE).
TEST(FusectlFactsTest, AForcedUnmountOfAnIdleMountIsAMissOrProven) {
  constexpr int kRounds = 50;  // chosen: both outcomes may show; a count
  std::string mnt = Path(TestTmp(), "idle_force_mnt");
  ASSERT_THAT(Mkdir(mnt), IsOk());
  ASSERT_OK_AND_ASSIGN(FileDescriptor fusectl, DetachedFusectl());
  int missed = 0;
  int proven = 0;
  for (int round = 0; round < kRounds; ++round) {
    ASSERT_OK_AND_ASSIGN(std::unique_ptr<BareMount> bare, BareMount::Make(mnt));
    bare->Serve(fusectl);
    ASSERT_THAT(BackingUmount2(mnt, MNT_FORCE), IsOk());
    const StopSight &sight = bare->Join();
    EXPECT_EQ(sight.read_result, "ENODEV") << "round " << round;
    if (sight.barrier == "ENOSYS") {
      ++missed;
    } else {
      EXPECT_EQ(sight.barrier, "ENODEV") << "round " << round;
      EXPECT_EQ(sight.lookup_after, "ENOENT") << "round " << round;
      ++proven;
    }
    EXPECT_EQ(Lives(fusectl, bare->conn()), "ENOENT") << "round " << round;
    EXPECT_EQ(bare->probe().Ask(), "ENODEV") << "round " << round;
  }
  LOG(INFO) << "STOPPROOF forced unmount of an idle mount: rounds=" << kRounds
            << " missed=" << missed << " proven=" << proven;
  RecordProperty("forced_missed", missed);
  RecordProperty("forced_proven", proven);
}

// A file of the mount `other` open and one page of it mapped.
struct MappedPage {
  FileDescriptor file;
  void *page;
};

absl::StatusOr<MappedPage> MapFirstPage(RawFuse &other) {
  absl::StatusOr<MappedPage> mapped = absl::UnknownError("not mapped");
  absl::Status served = other.Serve([&other, &mapped]() -> absl::Status {
    ASSIGN_OR_RETURN(FileDescriptor opened,
                     syscalls::open(other.In("f"), O_RDONLY));
    ASSIGN_OR_RETURN(void *page, syscalls::mmap(nullptr, kFusePage, PROT_READ,
                                                MAP_PRIVATE, opened, 0));
    mapped.emplace(MappedPage{.file = std::move(opened), .page = page});
    return absl::OkStatus();
  });
  if (!served.ok()) mapped = std::move(served);
  return mapped;
}

absl::Status UnmapFirstPage(RawFuse &other, MappedPage mapped) {
  return other.Serve([&mapped]() -> absl::Status {
    RETURN_IF_ERROR(syscalls::munmap(mapped.page, kFusePage));
    return mapped.file.Close();
  });
}

// The server of the second mount: answers every request but the first READ,
// which it holds (read_held) until `release`, then answers it and ends.
void ServeHoldingTheFirstRead(RawFuse &server, absl::Notification &read_held,
                              absl::Notification &release) {
  for (;;) {
    std::optional<std::string> message = server.Next();
    if (!message.has_value()) return;
    auto header = Load<fuse_in_header>(std::span<const char>(*message));
    bool is_read = header.opcode == FUSE_READ;
    if (is_read) {
      read_held.Notify();
      release.WaitForNotification();
    }
    server.Take(*std::move(message));
    if (is_read) return;
  }
}

// A's serving thread: reads FUSE_INIT (its id goes to `init`), then reads
// until the connection is aborted, and then looks at the connection, asks
// the probe and looks again, telling `probe_starting` before the probe.
void ServeUntilTheAbort(BareMount &bare, const FileDescriptor &fusectl,
                        std::promise<uint64_t> &init,
                        absl::Notification &probe_starting,
                        std::atomic<bool> &probe_returned, StopSight &sight) {
  constexpr size_t kRequestBuffer = size_t{1} << 20;  // chosen: libfuse's
  std::vector<char> buffer(kRequestBuffer);
  bool first = true;
  for (;;) {
    absl::StatusOr<size_t> n =
        BackingRead(bare.device(), buffer.data(), buffer.size());
    if (!n.ok()) {
      sight.read_result = Result(n.status());
      break;
    }
    if (first) {
      auto header = Load<fuse_in_header>(std::span<const char>(buffer));
      init.set_value(header.unique);
    }
    first = false;
  }
  sight.lookup_at_once = Lives(fusectl, bare.conn());
  probe_starting.Notify();
  sight.barrier = bare.probe().Ask();
  probe_returned.store(true);
  sight.lookup_after = Lives(fusectl, bare.conn());
}

// The reply to FUSE_INIT `unique`: the header from the stack and a body of
// kInitBody bytes from `page`, a page of a file whose READ is held, so that
// the write blocks in the page fault with the request locked.
std::string AnswerInitFrom(const FileDescriptor &device, uint64_t unique,
                           void *page) {
  constexpr size_t kInitBody = 8;  // chosen: fuse_init_out may be short
  fuse_out_header header = {
      .len = sizeof(fuse_out_header) + kInitBody, .error = 0, .unique = unique};
  std::array<struct iovec, 2> parts = {
      {{.iov_base = &header, .iov_len = sizeof(header)},
       {.iov_base = page, .iov_len = kInitBody}}};
  return Result(
      BackingWritev(device, parts.data(), static_cast<int>(parts.size()))
          .status());
}

// Holds kill_sb between the abort and the removal of the directory, by events.
// A's FUSE_INIT is answered from a page of a file on a second FUSE mount B,
// whose READ the test holds: the write blocks in the page fault with the
// request FR_LOCKED, and A's plain umount aborts (the serving read fails
// ENODEV) then waits in fuse_wait_aborted (fs/fuse/dev.c:fuse_abort_conn
// skips FR_LOCKED requests; INIT counts in fc->num_waiting). Then the
// directory is still there (asserted), the probe cannot return, and after the
// release it says ENODEV with the directory gone.
TEST(FusectlFactsTest, TheProbeWaitsForAKillSbHeldInTheWaitForAbortedRequests) {
  std::string mnt = Path(TestTmp(), "held_kill_mnt");
  ASSERT_THAT(Mkdir(mnt), IsOk());
  ASSERT_OK_AND_ASSIGN(FileDescriptor fusectl, DetachedFusectl());
  ASSERT_OK_AND_ASSIGN(std::unique_ptr<RawFuse> other,
                       RawFuse::Mount("held_kill_other", {}));
  ASSERT_OK_AND_ASSIGN(MappedPage mapped, MapFirstPage(*other));
  ASSERT_OK_AND_ASSIGN(std::unique_ptr<BareMount> bare, BareMount::Make(mnt));
  absl::Notification read_held;
  absl::Notification probe_starting;
  absl::Notification release;
  std::atomic<bool> probe_returned = false;
  std::promise<uint64_t> init_unique;
  std::future<uint64_t> init_read = init_unique.get_future();
  StopSight sight;

  std::thread other_server(ServeHoldingTheFirstRead, std::ref(*other),
                           std::ref(read_held), std::ref(release));
  std::thread reader(ServeUntilTheAbort, std::ref(*bare), std::cref(fusectl),
                     std::ref(init_unique), std::ref(probe_starting),
                     std::ref(probe_returned), std::ref(sight));
  uint64_t unique = init_read.get();
  std::future<std::string> written =
      std::async(std::launch::async, AnswerInitFrom, std::cref(bare->device()),
                 unique, mapped.page);
  read_held.WaitForNotification();
  std::future<std::string> unmounted = std::async(
      std::launch::async, [&mnt] { return Result(BackingUmount2(mnt, 0)); });
  probe_starting.WaitForNotification();
  EXPECT_FALSE(probe_returned.load()) << "the probe returned before the fault";
  EXPECT_EQ(sight.read_result, "ENODEV");
  EXPECT_EQ(sight.lookup_at_once, "ok")
      << "kill_sb is held before it removes the directory";
  release.Notify();
  EXPECT_EQ(unmounted.get(), "ok");
  LOG(INFO) << "STOPPROOF held kill_sb: write " << written.get();
  reader.join();
  other_server.join();

  EXPECT_EQ(sight.barrier, "ENODEV");
  EXPECT_EQ(sight.lookup_after, "ENOENT");
  EXPECT_THAT(UnmapFirstPage(*other, std::move(mapped)), IsOk());
}

}  // namespace
}  // namespace dcfs
