// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
// What a sysctl's write tells inotify, the kernel's rules
// for setuid, setgid, file capabilities and the user namespace that dcfs
// relies on, what becomes of a killed process's files and flocks, what a
// stopped ext4 or shut-down xfs answers fsync and syncfs, what an ext4 whose
// journal aborted answers them and refuses, which requests a
// FUSE file without passthrough sends for a sync write and with which flags,
// which capability checks the kernel makes before it sends a FUSE request,
// which writeback sysctls take a negative value, what an append-only inode
// answers an unappended write, which flag a truncate carries for the set-id
// bits, when a shared mapping's stores reach the server, what a copy from
// its source's end answers, how /proc marks a kernel thread, when a mapping
// stamps the access time, and what an lseek(2) to a negative offset answers,
// pinned.
//
// Each test states a fact about the kernel that dcfs relies on, or that its
// users meet, and fails when the fact stops being true, so that a kernel
// update which changes one is noticed here and not in the field. Kernel
// citations are path:symbol (older ones file:line) in Linux v7.3-rc7. The
// guest runs our 6.18; the tests are the check that it agrees.
// No proof: tried none, as the claim of each case is what the built kernel
// answers, which neither crux-llvm (dcfs's functions) nor TLA+ (dcfs's
// protocols) runs; only running the calls shows it.
//
// Run in the guest as a qemu_cc_test (ext4, xfs and btrfs:
// test/qemu/BUILD.bazel "kernel_facts_test"), with no dcfs in it, so that a
// comment of dcfs can name a case here (//tools:kernel_pins_test). What a
// program meets through a dcfs mount is kernel_facts_passthrough_test.cc's.
//
// Nothing here depends on timing. inotify queues an event in the syscall that
// causes it (fs/notify/inotify/inotify_fsnotify.c:126 fsnotify_add_event,
// called from the fsnotify call in the caller's context), so a queue read
// after the syscalls returned holds every event, in order.

#include <asm-generic/errno.h>
// <sys/uio.h> only includes this header, which defines struct iovec, with no
// `IWYU pragma: export` (glibc's sys/uio.h), so misc-include-cleaner
// (//tools:style_checks_test) rejects a use of the struct without it.
#include <bits/types/struct_iovec.h>
#include <dirent.h>  // IWYU pragma: keep (DT_DIR, DT_REG)
#include <fcntl.h>
#include <linux/capability.h>
#include <linux/falloc.h>  // FALLOC_FL_*
#include <linux/fs.h>      // FS_IOC_*FLAGS, FS_IMMUTABLE_FL
#include <linux/fuse.h>
#include <linux/magic.h>
#include <linux/nsfs.h>
#include <linux/posix_acl.h>
#include <linux/posix_acl_xattr.h>
#include <linux/stat.h>
#include <sched.h>
// include-cleaner looks for SIGKILL in <signal.h>, not <csignal>.
// NOLINTNEXTLINE(modernize-deprecated-headers): the macro's header
#include <signal.h>
// include-cleaner looks for SEEK_* in <stdio.h>, not <cstdio>.
// NOLINTNEXTLINE(modernize-deprecated-headers): the macro's header
#include <stdio.h>
#include <sys/file.h>
#include <sys/inotify.h>
#include <sys/mman.h>
#include <sys/mount.h>  // IWYU pragma: keep (MS_* macros)
#include <sys/poll.h>
#include <sys/ptrace.h>
#include <sys/socket.h>
#include <sys/stat.h>
#include <sys/statfs.h>
#include <sys/statvfs.h>
#include <sys/syscall.h>
#include <sys/sysmacros.h>
#include <sys/types.h>
#include <sys/uio.h>
#include <sys/utsname.h>
#include <sys/wait.h>
// <signal.h> brings <unistd.h> (bits/sigstksz.h), which is then where
// include-cleaner finds ssize_t and gid_t, not <sys/types.h>.
#include <unistd.h>

#include <algorithm>
#include <array>
#include <bit>
#include <cerrno>
#include <cstddef>
#include <cstdint>
#include <deque>
#include <future>
#include <limits>
#include <memory>
#include <optional>
#include <span>
#include <string>
#include <string_view>
#include <thread>
#include <utility>
#include <vector>

#include "absl/algorithm/container.h"
#include "absl/base/no_destructor.h"
#include "absl/base/thread_annotations.h"
#include "absl/cleanup/cleanup.h"
#include "absl/container/fixed_array.h"
#include "absl/functional/any_invocable.h"
#include "absl/functional/function_ref.h"
#include "absl/status/status.h"
#include "absl/status/status_macros.h"
#include "absl/status/status_matchers.h"
#include "absl/status/statusor.h"
#include "absl/strings/ascii.h"
#include "absl/strings/match.h"
#include "absl/strings/numbers.h"
#include "absl/strings/str_cat.h"
#include "absl/strings/str_format.h"
#include "absl/strings/str_join.h"
#include "absl/strings/str_split.h"
#include "absl/strings/strip.h"
#include "absl/synchronization/mutex.h"
#include "absl/time/time.h"
#include "absl/types/optional_ref.h"
#include "bedrock/backing_syscalls.h"
#include "bedrock/fd.h"
#include "bedrock/ioctl_requests.h"  // IWYU pragma: keep
#include "bedrock/proc_file.h"
#include "bedrock/proc_status.h"
#include "bedrock/span_of.h"
#include "bedrock/status.h"
#include "bedrock/syscalls.h"
#include "bedrock/syscalls_process.h"
#include "bedrock/testonly/assert_ok_and_assign.h"
#include "bedrock/testonly/case_name.h"
#include "bedrock/testonly/dm_device.h"
#include "bedrock/testonly/files.h"
#include "bedrock/testonly/process.h"
#include "bedrock/testonly/process_in_call.h"
#include "bedrock/testonly/syscalls_extra.h"
#include "dcfs/backing_filesystem.h"
#include "dcfs/syscalls_flock.h"
#include "dcfs/testonly/capabilities.h"
#include "fusewire/testonly/fuse_read_buffer.h"
#include "gmock/gmock.h"
#include "gtest/gtest.h"
#include "test/qemu/guest/backing_probes.h"
#include "test/qemu/guest/guest.h"
#include "test/qemu/guest/kernel_facts_files.h"
#include "test/qemu/guest/kernel_release.h"
#include "test/qemu/guest/user_namespace.h"

namespace dcfs {
namespace {

using ::absl_testing::IsOk;
using ::absl_testing::IsOkAndHolds;
using ::testing::AnyOf;
using ::testing::ElementsAre;
using ::testing::IsEmpty;
using ::testing::IsSupersetOf;
using ::testing::Not;
using ::testing::SizeIs;

// A directory of the test's disk, so on the file system under test.
const std::string &Native() {
  static const absl::NoDestructor<std::string> kNative(
      absl::StrCat(TestTmp(), "/native"));
  return *kNative;
}

class NativeDirectory : public ::testing::Environment {
 public:
  void SetUp() override { ASSERT_THAT(Mkdir(Native()), IsOk()); }
};

const ::testing::Environment *const kNativeDirectory =
    ::testing::AddGlobalTestEnvironment(new NativeDirectory());

// A sysctl write and inotify
//
// A write(2) to a sysctl file does raise IN_MODIFY on a watch of that file,
// though the procfs code queues nothing: ksys_write calls vfs_write, which
// calls fsnotify_modify(file) after any file's ->write_iter returns a positive
// count (Linux v6.18, fs/read_write.c:vfs_write), and proc_sys_write
// (fs/proc/proc_sysctl.c:proc_sys_write, proc_sys_call_handler) is such a
// ->write_iter; the watch is on the same proc inode. So `sysctl -w` is seen.
// What is not seen is a change that does not come through write(2) on a file
// of this inode. Poll notification is separate and is only for tables with a
// ->poll (fs/proc/proc_sysctl.c:proc_sys_poll, which otherwise answers
// DEFAULT_POLLMASK): only the uts hostname and domainname have one
// (kernel/utsname_sysctl.c, DEFINE_CTL_TABLE_POLL); vm.dirty_* have none.
// This corrects the premise that a sysctl write raises no inotify event.

// The integer in the sysctl file at `path`.
absl::StatusOr<int64_t> ReadSysctl(const std::string &path) {
  ASSIGN_OR_RETURN(std::string text, ReadFileToString(path));
  int64_t value = 0;
  if (!absl::SimpleAtoi(absl::StripAsciiWhitespace(text), &value)) {
    return absl::InternalError(absl::StrCat(path, " holds: ", text));
  }
  return value;
}

// Writes a value different from the sysctl's current one to `write_path`
// with one write(2) on an opened descriptor, as `sysctl -w` does, while a
// watch on `watch_path` with `mask` is in place, and returns the watch's
// queued events (as text). The two paths name the same sysctl, perhaps by
// way of different proc mounts. The new value must read back through
// `watch_path`. The sysctl's old value is written back before returning.
absl::StatusOr<std::vector<std::string>> EventsOfASysctlWrite(
    const std::string &watch_path, const std::string &write_path,
    uint32_t mask) {
  ASSIGN_OR_RETURN(int64_t old_value, ReadSysctl(watch_path));
  ASSIGN_OR_RETURN(FileDescriptor fd, syscalls::open(write_path, O_RDWR));
  auto restore_value = [&fd, old_value]() -> absl::Status {
    std::string text = absl::StrCat(old_value);
    return BackingPwrite(fd, text.data(), text.size(), 0).status();
  };
  absl::Cleanup restore = [&restore_value] {
    LogIfFailed(restore_value(), "restoring sysctl value");
  };
  ASSIGN_OR_RETURN(Notifier notifier, Notifier::Create());
  RETURN_IF_ERROR(notifier.Watch(watch_path, mask));
  std::string text = absl::StrCat(old_value + 1);
  ASSIGN_OR_RETURN(size_t written, BackingWrite(fd, text.data(), text.size()));
  if (written != text.size()) return absl::InternalError("short sysctl write");
  ASSIGN_OR_RETURN(int64_t now, ReadSysctl(watch_path));
  if (now != old_value + 1) {
    return absl::InternalError("the write did not take");
  }
  ASSIGN_OR_RETURN(std::vector<std::string> events, notifier.DrainText());
  std::move(restore).Cancel();
  RETURN_IF_ERROR(restore_value());
  return events;
}

absl::StatusOr<std::vector<std::string>> EventsOfASysctlWrite(
    const std::string &path, uint32_t mask) {
  return EventsOfASysctlWrite(path, path, mask);
}

// What a watch on `watch_path` saw of a write through `write_path`, and then,
// as the control that the watch works, of a write through `watch_path`
// itself. The sysctl's old value is written back before returning.
struct WriteAndControlEvents {
  std::vector<std::string> through_write_path;
  std::vector<std::string> through_watch_path;
};

absl::StatusOr<WriteAndControlEvents> EventsOfAWriteAndOfAControl(
    const std::string &watch_path, const std::string &write_path,
    uint32_t mask) {
  ASSIGN_OR_RETURN(int64_t old_value, ReadSysctl(watch_path));
  ASSIGN_OR_RETURN(FileDescriptor other, syscalls::open(write_path, O_RDWR));
  ASSIGN_OR_RETURN(FileDescriptor same, syscalls::open(watch_path, O_RDWR));
  auto restore_value = [&same, old_value]() -> absl::Status {
    std::string text = absl::StrCat(old_value);
    return BackingPwrite(same, text.data(), text.size(), 0).status();
  };
  absl::Cleanup restore = [&restore_value] {
    LogIfFailed(restore_value(), "restoring sysctl value");
  };
  ASSIGN_OR_RETURN(Notifier notifier, Notifier::Create());
  RETURN_IF_ERROR(notifier.Watch(watch_path, mask));
  WriteAndControlEvents events;
  int64_t expected = old_value;
  for (const FileDescriptor *fd : {&other, &same}) {
    std::string text = absl::StrCat(++expected);
    ASSIGN_OR_RETURN(size_t written,
                     BackingWrite(*fd, text.data(), text.size()));
    if (written != text.size()) {
      return absl::InternalError("short sysctl write");
    }
    ASSIGN_OR_RETURN(int64_t now, ReadSysctl(watch_path));
    if (now != expected) return absl::InternalError("the write did not take");
    ASSIGN_OR_RETURN(std::vector<std::string> drained, notifier.DrainText());
    (fd == &other ? events.through_write_path : events.through_watch_path) =
        std::move(drained);
  }
  std::move(restore).Cancel();
  RETURN_IF_ERROR(restore_value());
  return events;
}

class SysctlWriteInotifyTest
    : public testing::TestWithParam<bedrock::NamedInput<std::string>> {};

// NOLINTNEXTLINE(misc-override-with-different-visibility): gtest macro code
TEST_P(SysctlWriteInotifyTest, ASysctlWriteRaisesModify) {
  EXPECT_THAT(EventsOfASysctlWrite(GetParam().input, IN_MODIFY),
              IsOkAndHolds(ElementsAre("modify")));
}

// NOLINTNEXTLINE(modernize-type-traits): gtest macro expansion.
INSTANTIATE_TEST_SUITE_P(
    Cases, SysctlWriteInotifyTest,
    testing::Values(
        bedrock::NamedInput<std::string>{"DirtyExpireCentisecs",
                                         "/proc/sys/vm/dirty_expire_centisecs"},
        bedrock::NamedInput<std::string>{
            "DirtyWritebackCentisecs",
            "/proc/sys/vm/dirty_writeback_centisecs"},
        bedrock::NamedInput<std::string>{
            "DirtytimeExpireSeconds", "/proc/sys/vm/dirtytime_expire_seconds"}),
    bedrock::CaseName());

// The watch is on an inode; a dentry of /proc/sys the kernel drops and looks
// up again gets a new one (fs/proc/proc_sysctl.c:proc_sys_lookup,
// proc_sys_make_inode). A file held open keeps its dentry in use, and the
// kernel drops no dentry in use (fs/dcache.c:dentry_lru_isolate), so a
// writer that opens the path after drop_caches reaches the watched inode
// (dcfs's WritebackWatch holds each file open for this).
TEST(SysctlInotifyTest, AHeldFileKeepsItsWatchThroughDropCaches) {
  std::string path = "/proc/sys/vm/dirty_expire_centisecs";
  ASSERT_OK_AND_ASSIGN(FileDescriptor held, syscalls::open(path, O_RDONLY));
  ASSERT_OK_AND_ASSIGN(Notifier notifier, Notifier::Create());
  ASSERT_THAT(notifier.Watch(path, IN_MODIFY), IsOk());
  // Documentation/admin-guide/sysctl/vm.rst, drop_caches: 2 frees
  // reclaimable slab objects, dentries and inodes among them.
  ASSERT_OK_AND_ASSIGN(FileDescriptor drop,
                       syscalls::open("/proc/sys/vm/drop_caches", O_WRONLY));
  ASSERT_THAT(BackingWrite(drop, "2", 1), IsOkAndHolds(1));
  ASSERT_OK_AND_ASSIGN(int64_t old_value, ReadSysctl(path));
  ASSERT_OK_AND_ASSIGN(FileDescriptor writer, syscalls::open(path, O_RDWR));
  absl::Cleanup restore = [&] {
    std::string text = absl::StrCat(old_value);
    EXPECT_THAT(BackingPwrite(writer, text.data(), text.size(), 0),
                IsOkAndHolds(text.size()));
  };
  std::string text = absl::StrCat(old_value + 1);
  ASSERT_THAT(BackingWrite(writer, text.data(), text.size()),
              IsOkAndHolds(text.size()));
  EXPECT_THAT(notifier.DrainText(), IsOkAndHolds(ElementsAre("modify")));
}

// The three writeback settings are unsigned ints that the kernel prints as
// ints (kernel/sysctl.c:proc_dointvec), so a negative one reads back
// negative: dirty_writeback_centisecs takes "-1" (its handler is
// mm/page-writeback.c:dirty_writeback_centisecs_handler, proc_dointvec with
// no minimum), and dirty_expire_centisecs and dirtytime_expire_seconds
// refuse it with EINVAL and keep their value (proc_dointvec_minmax of
// kernel/sysctl.c, a minimum of 0). dcfs parses each file as an int32 and
// reads it as a uint32 (dcfs/backing.cc:ParseWritebackValue). A value is the
// guest's, so no other case of this file needs one of these three as it was;
// each is written back on every way out.
struct WritebackSetting {
  std::string_view name;
  std::string_view path;
  bool takes_a_negative;
};

class WritebackSysctlFactsTest
    : public testing::TestWithParam<WritebackSetting> {};

// NOLINTNEXTLINE(misc-override-with-different-visibility): gtest macro code
TEST_P(WritebackSysctlFactsTest, OnlyThePeriodTakesANegativeValue) {
  const WritebackSetting &setting = GetParam();
  // The value as the kernel prints it, written back on every way out.
  ASSERT_OK_AND_ASSIGN(std::string before, ReadFileToString(setting.path));
  absl::Cleanup restore = [&] {
    EXPECT_THAT(WriteStringToFile(setting.path, before), IsOk());
  };
  EXPECT_EQ(Result(WriteStringToFile(setting.path, "-1")),
            setting.takes_a_negative ? "ok" : "EINVAL");
  ASSERT_OK_AND_ASSIGN(std::string after, ReadFileToString(setting.path));
  EXPECT_EQ(after, setting.takes_a_negative ? "-1\n" : before);
}

// NOLINTNEXTLINE(modernize-type-traits): gtest macro expansion.
INSTANTIATE_TEST_SUITE_P(
    Cases, WritebackSysctlFactsTest,
    testing::Values(
        WritebackSetting{"DirtyWritebackCentisecs",
                         "/proc/sys/vm/dirty_writeback_centisecs", true},
        WritebackSetting{"DirtyExpireCentisecs",
                         "/proc/sys/vm/dirty_expire_centisecs", false},
        WritebackSetting{"DirtytimeExpireSeconds",
                         "/proc/sys/vm/dirtytime_expire_seconds", false}),
    bedrock::CaseName());

// A sysctl written through another mount
//
// Every proc mount is a superblock of its own (fs/proc/root.c:
// proc_get_tree, get_tree_nodev, Linux v6.18), and proc_sys_make_inode
// (fs/proc/proc_sysctl.c) makes the inodes of /proc/sys afresh in each,
// one per superblock's dentry tree, though all of them point at the same
// ctl_table. fsnotify_modify marks the inode of the file written, so a
// watch on the inode of one mount's file is not reached by a write through
// another mount's. A bind mount of /proc/sys shares the superblock and
// the dentries, so it is the same inode and the watch sees the write.
// Either way the value is the kernel's one (proc_sys_call_handler acts on
// the ctl_table), which the first mount reads back.

// A mount on a directory made for it, unmounted and removed with it.
class ScratchMount {
 public:
  // A fresh proc, mounted on a new directory named for `tag` and this
  // process.
  static absl::StatusOr<ScratchMount> CreateProc(std::string_view tag) {
    return Create("proc", "proc", /*bind=*/false, tag);
  }

  // A bind of the directory `source`, likewise.
  static absl::StatusOr<ScratchMount> CreateBind(const std::string &source,
                                                 std::string_view tag) {
    return Create(source, std::nullopt, /*bind=*/true, tag);
  }

  ScratchMount(ScratchMount &&other) noexcept
      : dir_(std::exchange(other.dir_, std::string())) {}
  ScratchMount(const ScratchMount &) = delete;
  ScratchMount &operator=(const ScratchMount &) = delete;
  ScratchMount &operator=(ScratchMount &&) = delete;

  ~ScratchMount() {
    if (dir_.empty()) return;
    EXPECT_THAT(BackingUmount2(dir_, 0), IsOk());
    EXPECT_THAT(BackingUnlinkat(DirFd::kCwd, dir_, AT_REMOVEDIR), IsOk());
  }

  const std::string &dir() const { return dir_; }

 private:
  explicit ScratchMount(std::string dir) : dir_(std::move(dir)) {}

  static absl::StatusOr<ScratchMount> Create(
      const std::string &source, std::optional<std::string_view> fstype,
      bool bind, std::string_view tag) {
    std::string dir = absl::StrCat("/tmp/", tag, "_", syscalls::getpid());
    RETURN_IF_ERROR(BackingMkdirat(DirFd::kCwd, dir, 0755));
    std::string type;  // Passed only when `fstype` is set.
    if (fstype.has_value()) type = *fstype;
    absl::Status mounted =
        BackingMount(source.c_str(), dir, fstype ? type.c_str() : nullptr,
                     bind ? MS_BIND : 0, nullptr);
    if (!mounted.ok()) {
      LogIfFailed(BackingUnlinkat(DirFd::kCwd, dir, AT_REMOVEDIR),
                  "removing scratch mount directory after mount failed");
      return mounted;
    }
    return ScratchMount(std::move(dir));
  }

  std::string dir_;
};

constexpr std::string_view kDirtyExpire = "/vm/dirty_expire_centisecs";

TEST(SysctlInotifyTest, AWriteThroughASecondProcMountRaisesNoEventOnTheFirst) {
  ASSERT_OK_AND_ASSIGN(ScratchMount second,
                       ScratchMount::CreateProc("second_proc"));
  // The control: a write through the first mount does raise the event.
  ASSERT_OK_AND_ASSIGN(
      WriteAndControlEvents events,
      EventsOfAWriteAndOfAControl(
          absl::StrCat("/proc/sys", kDirtyExpire),
          absl::StrCat(second.dir(), "/sys", kDirtyExpire), IN_MODIFY));
  EXPECT_THAT(events.through_write_path, IsEmpty());
  EXPECT_THAT(events.through_watch_path, ElementsAre("modify"));
}

TEST(SysctlInotifyTest, AWriteThroughABindOfProcSysRaisesModifyOnTheFirst) {
  ASSERT_OK_AND_ASSIGN(ScratchMount bind,
                       ScratchMount::CreateBind("/proc/sys", "bind_proc_sys"));
  EXPECT_THAT(
      EventsOfASysctlWrite(absl::StrCat("/proc/sys", kDirtyExpire),
                           absl::StrCat(bind.dir(), kDirtyExpire), IN_MODIFY),
      IsOkAndHolds(ElementsAre("modify")));
}

// In the new mount namespace's child: the second mount's write, with the
// watch on the first mount's file. Returns the events, joined by commas.
absl::StatusOr<std::string> EventsOfAWriteFromANewMountNamespace() {
  RETURN_IF_ERROR(syscalls::unshare(CLONE_NEWNS));
  RETURN_IF_ERROR(
      BackingMount(nullptr, "/", nullptr, MS_REC | MS_PRIVATE, nullptr));
  ASSIGN_OR_RETURN(ScratchMount second, ScratchMount::CreateProc("ns_proc"));
  ASSIGN_OR_RETURN(
      WriteAndControlEvents events,
      EventsOfAWriteAndOfAControl(
          absl::StrCat("/proc/sys", kDirtyExpire),
          absl::StrCat(second.dir(), "/sys", kDirtyExpire), IN_MODIFY));
  return absl::StrCat(
      "second=", absl::StrJoin(events.through_write_path, ","),
      " control=", absl::StrJoin(events.through_watch_path, ","));
}

// The same from a new mount namespace with a proc of its own (a container's
// /proc): a new mount of proc is a new superblock whatever the namespace, so
// the outcome is that of the second mount above.
TEST(SysctlInotifyTest, AWriteFromANewMountNamespaceRaisesNoEventOnTheFirst) {
  EXPECT_THAT(InChild(EventsOfAWriteFromANewMountNamespace),
              IsOkAndHolds("second= control=modify"));
}

// A sysctl with no ->poll never reports POLLPRI or POLLERR to poll(2), after
// a read or a change: proc_sys_poll returns DEFAULT_POLLMASK (no POLLPRI).
TEST(SysctlInotifyTest, PollOfASysctlWithoutPollTableReportsNoChange) {
  std::string path = "/proc/sys/vm/dirty_expire_centisecs";
  ASSERT_OK_AND_ASSIGN(int64_t old_value, ReadSysctl(path));
  ASSERT_OK_AND_ASSIGN(FileDescriptor watcher, syscalls::open(path, O_RDONLY));
  ASSERT_OK_AND_ASSIGN(std::string first, ReadAllFromBacking(watcher));
  EXPECT_FALSE(first.empty());
  EXPECT_THAT(syscalls::poll(watcher, POLLPRI, 0), IsOkAndHolds(0));

  ASSERT_OK_AND_ASSIGN(FileDescriptor writer, syscalls::open(path, O_RDWR));
  absl::Cleanup restore = [&] {
    std::string text = absl::StrCat(old_value);
    EXPECT_THAT(BackingPwrite(writer, text.data(), text.size(), 0),
                IsOkAndHolds(text.size()));
  };
  std::string text = absl::StrCat(old_value + 1);
  ASSERT_THAT(BackingWrite(writer, text.data(), text.size()),
              IsOkAndHolds(text.size()));
  EXPECT_THAT(ReadSysctl(path), IsOkAndHolds(old_value + 1));
  EXPECT_THAT(syscalls::poll(watcher, POLLPRI, 0), IsOkAndHolds(0));

  // The control: the same steps on kernel.hostname, which has a ->poll
  // (kernel/utsname_sysctl.c), do report POLLPRI, so the 0 above is the
  // table's and not the poll call's.
  std::string hostname_path = "/proc/sys/kernel/hostname";
  ASSERT_OK_AND_ASSIGN(std::string old_name, ReadFileToString(hostname_path));
  old_name = std::string(absl::StripAsciiWhitespace(old_name));
  ASSERT_OK_AND_ASSIGN(FileDescriptor name_watcher,
                       syscalls::open(hostname_path, O_RDONLY));
  ASSERT_OK_AND_ASSIGN(std::string first_name,
                       ReadAllFromBacking(name_watcher));
  EXPECT_FALSE(first_name.empty());
  EXPECT_THAT(syscalls::poll(name_watcher, POLLPRI, 0), IsOkAndHolds(0));
  ASSERT_OK_AND_ASSIGN(FileDescriptor name_writer,
                       syscalls::open(hostname_path, O_RDWR));
  absl::Cleanup restore_name = [&] {
    EXPECT_THAT(BackingPwrite(name_writer, old_name.data(), old_name.size(), 0),
                IsOkAndHolds(old_name.size()));
  };
  std::string new_name = absl::StrCat(old_name, "x");
  ASSERT_THAT(BackingWrite(name_writer, new_name.data(), new_name.size()),
              IsOkAndHolds(new_name.size()));
  ASSERT_OK_AND_ASSIGN(short revents, syscalls::poll(name_watcher, POLLPRI, 0));
  EXPECT_NE(revents & POLLPRI, 0);
}

TEST(MappingAtimeFactsTest, AMmapStampsTheAtimeAndAFaultAfterTheCloseDoesNot) {
  std::string file = Path(Native(), "mapped_atime");
  ExpectOnlyTheMmapStampsTheAtime(file, file);
}

// ---------------------------------------------------------------------------
// Setuid, setgid and file capabilities, natively
//
// dcfs clears setuid and setgid itself where the backing filesystem's own
// call would (docs/design.md, "Caller credentials"), so it relies on the
// kernel's rules for them. Each case runs on Native(), dcfs out of the loop.
//   fs/attr.c:63-77        setattr_should_drop_suidgid: setuid always, setgid
//                          by setattr_should_drop_sgid (:33-45: with group
//                          execute, or for a caller neither in the group nor
//                          capable_wrt_inode_uidgid), and only for a caller
//                          without capable(CAP_FSETID)
//   fs/inode.c:2339-2356   dentry_needs_remove_privs: that, and
//                          ATTR_KILL_PRIV (security.capability) for anyone
//   fs/inode.c:2547        file_modified, which a write, a fallocate and a
//                          copy_file_range's remap call (mm/filemap.c:4468,
//                          fs/ext4/extents.c:4986, fs/remap_range.c:362; the
//                          splice fallback, fs/read_write.c:1598-1606, writes)
//   fs/open.c:57           do_truncate asks dentry_needs_remove_privs too
//   fs/open.c:816-818      chown_common: ATTR_KILL_SUID always, setgid by
//                          setattr_should_drop_sgid, and ATTR_KILL_PRIV
//   fs/attr.c:499-512      notify_change makes the kills an ATTR_MODE, which
//                          setattr_prepare allows the owner only (:205)
//   fs/posix_acl.c:516-559 __posix_acl_chmod_masq: a chmod rewrites the
//                          access ACL from the owner, group and other bits
// ---------------------------------------------------------------------------

// The users credentials_test.cc names (guest.h): alice in group kSharedGroup,
// bob outside it.
Identity Alice() {
  return {
      .uid = kAliceUid, .gid = kAliceGid, .groups = {kAliceGid, kSharedGroup}};
}
Identity Bob() { return {.uid = kBobUid, .gid = kBobGid, .groups = {kBobGid}}; }

// `path`'s mode in octal, setuid and setgid included ("6666").
std::string Mode(std::string_view path) {
  absl::StatusOr<struct stat> st = syscalls::stat(path);
  if (!st.ok()) return Result(st.status());
  return absl::StrFormat("%o", st->st_mode & kModeBits);
}

// `fn`'s Result, run in a child as `as`, or as root with every capability.
std::string ResultAs(absl::FunctionRef<absl::Status()> fn,
                     absl::optional_ref<const Identity> as) {
  absl::StatusOr<std::string> result = InChild(
      [&]() -> absl::StatusOr<std::string> { return Result(fn()); }, as);
  return result.ok() ? *result : Result(result.status());
}

// Takes `cap` out of this thread's effective and permitted sets.
absl::Status DropMyCapability(int cap) {
  ASSIGN_OR_RETURN(syscalls::CapabilitySets sets, syscalls::capget());
  sets.effective = Without(sets.effective, cap);
  sets.permitted = Without(sets.permitted, cap);
  return syscalls::capset(sets);
}

// `fn`'s Result, run in a child that is root without `cap` in its effective
// and permitted sets.
std::string ResultWithout(int cap, absl::FunctionRef<absl::Status()> fn) {
  return ResultAs(
      [&]() -> absl::Status {
        RETURN_IF_ERROR(DropMyCapability(cap));
        return fn();
      },
      std::nullopt);
}

enum class Change { kWrite, kTruncate, kFallocate, kCopyFileRange };

// `change` made to `path` by the calling process: a write of two bytes, a
// truncate to 4, a fallocate of 8 KiB, or a copy_file_range of 4 bytes from
// Native()/src.
absl::Status Make(Change change, std::string_view path) {
  // chosen: the length of a truncate and of a copy_file_range.
  constexpr off_t kChangeBytes = 4;
  // chosen: two pages, a fallocate that extends the file.
  constexpr off_t kFallocateBytes = 2 * kPage;
  if (change == Change::kTruncate) {
    return BackingTruncate(path, kChangeBytes);
  }
  ASSIGN_OR_RETURN(FileDescriptor fd, syscalls::open(path, O_WRONLY));
  if (change == Change::kWrite) {
    return BackingPwrite(fd, "x\n", 2, 0).status();
  }
  if (change == Change::kFallocate) {
    return BackingFallocate(fd, 0, 0, kFallocateBytes);
  }
  ASSIGN_OR_RETURN(FileDescriptor src,
                   syscalls::open(Path(Native(), "src"), O_RDONLY));
  return BackingCopyFileRange(src, 0, fd, 0, kChangeBytes, 0).status();
}

// A write, a truncate, a fallocate and a copy_file_range clear by one rule:
// setuid and, with group execute or outside the group, setgid, for a caller
// without CAP_FSETID (bob, outside group 2000; alice, in it); nothing for one
// with it (root). dcfs's SuidgidClearedByWrite is this rule, and its backing
// calls keep CAP_FSETID because the backing's own would apply it again.
TEST(SetidFactsTest, AChangeClearsSetidBitsByTheCallersCapFsetid) {
  ASSERT_THAT(MakeFile(Path(Native(), "src"), 0, 0, 0644), IsOk());
  struct Caller {
    std::string name;
    std::optional<Identity> as;
    std::string from_6666;  // what a change leaves of 6666
    std::string from_6676;  // and of 6676, with group execute
  };
  Caller callers[] = {
      {.name = "bob", .as = Bob(), .from_6666 = "666", .from_6676 = "676"},
      {.name = "alice", .as = Alice(), .from_6666 = "2666", .from_6676 = "676"},
      {.name = "root",
       .as = std::nullopt,
       .from_6666 = "6666",
       .from_6676 = "6676"}};
  std::pair<std::string_view, Change> changes[] = {
      {"write", Change::kWrite},
      {"truncate", Change::kTruncate},
      {"fallocate", Change::kFallocate},
      {"copy", Change::kCopyFileRange}};
  for (const Caller &caller : callers) {
    for (auto [name, change] : changes) {
      for (mode_t mode : {mode_t{06666}, mode_t{06676}}) {
        std::string path =
            Path(Native(),
                 absl::StrFormat("setid-%s-%s-%o", caller.name, name, mode));
        ASSERT_THAT(MakeFile(path, 0, 2000, mode), IsOk());
        EXPECT_EQ(ResultAs([&] { return Make(change, path); }, caller.as), "ok")
            << path;
        EXPECT_EQ(Mode(path),
                  mode == 06666 ? caller.from_6666 : caller.from_6676)
            << path;
      }
    }
  }
}

// security.capability goes on a write by anyone, root included, whose
// CAP_FSETID keeps setuid (dentry_needs_remove_privs's ATTR_KILL_PRIV).
TEST(SetidFactsTest, AWriteRemovesAFileCapabilityWhoeverWrites) {
  std::pair<std::string, std::optional<Identity>> writers[] = {
      {"bob", Bob()}, {"root", std::nullopt}};
  for (const auto &[name, as] : writers) {
    std::string path = Path(Native(), absl::StrCat("capwrite-", name));
    ASSERT_THAT(MakeFile(path, 0, 2000, 04666), IsOk());
    ASSERT_THAT(SetFileCapability(path), IsOk());
    EXPECT_EQ(ResultAs([&] { return Make(Change::kWrite, path); }, as), "ok");
    EXPECT_EQ(Capability(path), "ENODATA") << name;
    EXPECT_EQ(Mode(path), as.has_value() ? "666" : "4666") << name;
  }
}

// An append-only file, which takes no chmod, removexattr or ftruncate, loses
// setuid and its capability by a write at its end, and in the same way by an
// fallocate of a byte that it has, which leaves its size and its blocks: ext4
// refuses both the setuid bit, and xfs and btrfs neither. So dcfs has a write's
// removal made by such an fallocate (dcfs/backing.cc).
// No proof: tried none, as the claim is what the built ext4, xfs and btrfs do,
// whose code neither crux-llvm nor TLA+ runs.
TEST(SetidFactsTest, AFallocateInAnAppendOnlyFileTakesPrivilegeAsAWrite) {
  // `change`, by bob, of a new such file: its result, and what it left.
  auto after =
      [](mode_t mode, bool capable,
         absl::FunctionRef<absl::Status(const FileDescriptor &)> change)
      -> absl::StatusOr<std::string> {
    std::string path = Path(Native(), "append_only");
    RETURN_IF_ERROR(WriteFile(path, std::string(kPage, 'a')));
    RETURN_IF_ERROR(syscalls::chmod(path, mode));
    if (capable) RETURN_IF_ERROR(SetFileCapability(path));
    ASSIGN_OR_RETURN(FileDescriptor fd,
                     syscalls::open(path, O_WRONLY | O_APPEND));
    RETURN_IF_ERROR(BackingFsync(fd));
    ASSIGN_OR_RETURN(struct stat before, syscalls::stat(path));
    int flags = 0;
    RETURN_IF_ERROR(BackingIoctl<FS_IOC_GETFLAGS>(fd, &flags).status());
    int with = flags | FS_APPEND_FL;
    RETURN_IF_ERROR(BackingIoctl<FS_IOC_SETFLAGS>(fd, &with).status());
    absl::Cleanup clear = [&] {
      EXPECT_THAT(BackingIoctl<FS_IOC_SETFLAGS>(fd, &flags), IsOk());
      EXPECT_THAT(syscalls::unlink(path), IsOk());
    };
    EXPECT_EQ(ResultAs([&] { return BackingFtruncate(fd, kPage); }, Bob()),
              "EPERM");
    std::string result = ResultAs([&] { return change(fd); }, Bob());
    ASSIGN_OR_RETURN(struct stat st, syscalls::stat(path));
    bool grew = st.st_size != before.st_size;
    EXPECT_TRUE(grew || st.st_blocks == before.st_blocks);
    return absl::StrCat(result, " ", Mode(path), " ", Capability(path),
                        grew ? " grew" : "");
  };
  auto write = [](const FileDescriptor &fd) {
    return BackingWrite(fd, "b", 1).status();
  };
  auto fallocate = [](const FileDescriptor &fd) {
    return BackingFallocate(fd, FALLOC_FL_KEEP_SIZE, 0, 1);
  };
  ASSERT_OK_AND_ASSIGN(struct statfs fs, syscalls::statfs(Native()));
  bool ext4 = fs.f_type == EXT4_SUPER_MAGIC;
  constexpr mode_t kPlain = 0666;
  constexpr mode_t kSetuid = 04666;
  std::string capable = "ok 666 ENODATA";
  EXPECT_THAT(after(kPlain, true, write), IsOkAndHolds(capable + " grew"));
  EXPECT_THAT(after(kPlain, true, fallocate), IsOkAndHolds(capable));
  std::string setuid = ext4 ? "EPERM 4666 ENODATA" : "ok 666 ENODATA";
  EXPECT_THAT(after(kSetuid, false, write),
              IsOkAndHolds(setuid + (ext4 ? "" : " grew")));
  EXPECT_THAT(after(kSetuid, false, fallocate), IsOkAndHolds(setuid));
}

// None of these changes gives a file security.capability: they only ever take
// it away (dentry_needs_remove_privs's ATTR_KILL_PRIV,
// security/commoncap.c:cap_inode_killpriv). dcfs keeps an absent record of
// it across them,
// with no forget and no read-back (dcfs/dir_cache_fs_internal.h, "Side-effect
// xattrs"; formal/dcfs_atime.tla, "The capability xattr").
TEST(SetidFactsTest, NoChangeGivesAFileACapability) {
  ASSERT_THAT(MakeFile(Path(Native(), "src"), 0, 0, 0644), IsOk());
  // A source that carries a capability, for a copy across files.
  std::string capsrc = Path(Native(), "nocap-capsrc");
  ASSERT_THAT(MakeFile(capsrc, 0, 0, 0644), IsOk());
  ASSERT_THAT(SetFileCapability(capsrc), IsOk());
  // chosen: three pages, so that a collapse of the first page leaves data.
  constexpr off_t kFileBytes = 3 * kPage;
  // chosen: a few bytes of the capability's source.
  constexpr size_t kCopyBytes = 4;
  auto with_fd =
      [](std::string_view path,
         absl::FunctionRef<absl::Status(const FileDescriptor &)> change)
      -> absl::Status {
    ASSIGN_OR_RETURN(FileDescriptor fd, syscalls::open(path, O_RDWR));
    return change(fd);
  };
  auto in_mode = [&](int mode) {
    return [&, mode](std::string_view path) {
      return with_fd(path, [&](const FileDescriptor &fd) {
        return BackingFallocate(fd, mode, 0, kPage);
      });
    };
  };
  std::pair<std::string_view,
            absl::AnyInvocable<absl::Status(std::string_view)>>
      changes[] = {
          {"write", [](std::string_view p) { return Make(Change::kWrite, p); }},
          {"truncate",
           [](std::string_view p) { return Make(Change::kTruncate, p); }},
          {"fallocate",
           [](std::string_view p) { return Make(Change::kFallocate, p); }},
          {"punch", in_mode(FALLOC_FL_PUNCH_HOLE | FALLOC_FL_KEEP_SIZE)},
          {"zero", in_mode(FALLOC_FL_ZERO_RANGE)},
          {"collapse", in_mode(FALLOC_FL_COLLAPSE_RANGE)},
          {"copy",
           [](std::string_view p) { return Make(Change::kCopyFileRange, p); }},
          {"copy-from-capability",
           [&](std::string_view p) {
             return with_fd(p, [&](const FileDescriptor &fd) -> absl::Status {
               ASSIGN_OR_RETURN(FileDescriptor src,
                                syscalls::open(capsrc, O_RDONLY));
               return BackingCopyFileRange(src, 0, fd, 0, kCopyBytes, 0)
                   .status();
             });
           }},
          {"chown", [](std::string_view p) {
             return BackingFchownat(DirFd::kCwd, p, kAliceUid, kAliceGid, 0);
           }}};
  // btrfs has no collapse: btrfs_fallocate refuses every mode but
  // KEEP_SIZE, PUNCH_HOLE and ZERO_RANGE with EOPNOTSUPP
  // (fs/btrfs/file.c:btrfs_fallocate, Linux v7.3-rc7). Every other change
  // runs on every filesystem.
  ASSERT_OK_AND_ASSIGN(struct statfs fs, syscalls::statfs(Native()));
  bool btrfs = static_cast<uint32_t>(fs.f_type) == BTRFS_SUPER_MAGIC;
  for (auto &[name, change] : changes) {
    std::string path = Path(Native(), absl::StrCat("nocap-", name));
    ASSERT_THAT(MakeFile(path, 0, 0, 0644), IsOk());
    ASSERT_THAT(BackingTruncate(path, kFileBytes), IsOk());
    ASSERT_EQ(Capability(path), "ENODATA") << name;
    EXPECT_EQ(Result(change(path)),
              btrfs && name == "collapse" ? "EOPNOTSUPP" : "ok")
        << name;
    EXPECT_EQ(Capability(path), "ENODATA") << name;
  }
}

// chown(path, -1, -1) clears setuid whoever makes it, root with CAP_FSETID
// included, and setgid by setattr_should_drop_sgid: with group execute, or for
// a caller outside the group without CAP_FSETID.
TEST(SetidFactsTest, ARootChownOfNothingClearsSetuidAndSetgidByTheGroupRule) {
  auto chown_nothing = [](const std::string &path) {
    return [path] {
      return BackingFchownat(DirFd::kCwd, path, static_cast<uid_t>(-1),
                             static_cast<gid_t>(-1), 0);
    };
  };
  std::string suid_sgid = Path(Native(), "chown-root-6666");
  std::string sgid_gx = Path(Native(), "chown-root-2676");
  std::string sgid_nofsetid = Path(Native(), "chown-nofsetid-2666");
  ASSERT_THAT(MakeFile(suid_sgid, 0, 2000, 06666), IsOk());
  ASSERT_THAT(MakeFile(sgid_gx, 0, 2000, 02676), IsOk());
  ASSERT_THAT(MakeFile(sgid_nofsetid, 0, 2000, 02666), IsOk());
  EXPECT_EQ(ResultAs(chown_nothing(suid_sgid), std::nullopt), "ok");
  EXPECT_EQ(ResultAs(chown_nothing(sgid_gx), std::nullopt), "ok");
  EXPECT_EQ(ResultWithout(CAP_FSETID, chown_nothing(sgid_nofsetid)), "ok");
  EXPECT_EQ(Mode(suid_sgid), "2666");
  EXPECT_EQ(Mode(sgid_gx), "676");
  EXPECT_EQ(Mode(sgid_nofsetid), "666");
}

// A non-owner's chown(path, -1, -1) of a setuid file, or of a setgid one
// outside its group, fails with EPERM and changes nothing: the setid removal
// is a mode change, which only the owner may make.
TEST(SetidFactsTest, ANonOwnersChownOfNothingOfASetidFileFails) {
  for (mode_t mode : {mode_t{04666}, mode_t{02666}}) {
    std::string path = Path(Native(), absl::StrFormat("chown-bob-%o", mode));
    ASSERT_THAT(MakeFile(path, 0, 2000, mode), IsOk());
    EXPECT_EQ(ResultAs(
                  [&] {
                    return BackingFchownat(DirFd::kCwd, path,
                                           static_cast<uid_t>(-1),
                                           static_cast<gid_t>(-1), 0);
                  },
                  Bob()),
              "EPERM")
        << path;
    EXPECT_EQ(Mode(path), absl::StrFormat("%o", mode)) << path;
  }
}

// A caller at bob's filesystem ids that raised CAP_FSETID back into its
// effective set after the switch, as dcfs's backing thread does for a chown
// by a holder (dcfs/as_caller.h:AsCallerKeepingCapFsetid), may
// chown(path, -1, -1) root's setgid file outside its group, and setgid stays:
// fs/attr.c:setattr_should_drop_sgid asks
// kernel/capability.c:capable_wrt_inode_uidgid for CAP_FSETID, of the
// effective set (Linux v7.3-rc7), so there is no mode change for the owner
// check to refuse. Without the raise the same chown fails
// (ANonOwnersChownOfNothingOfASetidFileFails).
TEST(SetidFactsTest, AChownOfNothingAtBobsFsuidWithCapFsetidKeepsSetgid) {
  std::string path = Path(Native(), "chown-bob-fsetid-2666");
  ASSERT_THAT(MakeFile(path, 0, 2000, 02666), IsOk());
  EXPECT_EQ(
      ResultAs(
          [&]() -> absl::Status {
            std::vector<gid_t> groups = {kBobGid};
            RETURN_IF_ERROR(syscalls::setfsgid(kBobGid));
            RETURN_IF_ERROR(syscalls::setgroups(groups));
            RETURN_IF_ERROR(syscalls::setfsuid(kBobUid));
            ASSIGN_OR_RETURN(syscalls::CapabilitySets sets, syscalls::capget());
            sets.effective.Add(CAP_FSETID);
            RETURN_IF_ERROR(syscalls::capset(sets));
            return BackingFchownat(DirFd::kCwd, path, static_cast<uid_t>(-1),
                                   static_cast<gid_t>(-1), 0);
          },
          std::nullopt),
      "ok");
  EXPECT_EQ(Mode(path), "2666");
}

// A chmod that changes setuid and setgid alone leaves the access ACL as it
// was, byte for byte: dcfs's KILL_PRIV chmod does not mark it unknown.
TEST(SetidFactsTest, AChmodOfTheSetidBitsAloneLeavesTheAccessAclAsItWas) {
  std::string path = Path(Native(), "acl");
  ASSERT_THAT(MakeFile(path, 0, 2000, 0664), IsOk());
  // user::rw- user:1000:r-- group::r-- mask::rw- other::r--
  // (include/uapi/linux/posix_acl_xattr.h, posix_acl.h).
  // chosen: the five entries of the ACL written below.
  constexpr size_t kAclEntries = 5;
  struct {
    posix_acl_xattr_header header;
    posix_acl_xattr_entry entries[kAclEntries];
  } acl = {
      .header = {.a_version = POSIX_ACL_XATTR_VERSION},
      .entries = {{.e_tag = ACL_USER_OBJ,
                   .e_perm = ACL_READ | ACL_WRITE,
                   .e_id = static_cast<uint32_t>(ACL_UNDEFINED_ID)},
                  {.e_tag = ACL_USER, .e_perm = ACL_READ, .e_id = kAliceUid},
                  {.e_tag = ACL_GROUP_OBJ,
                   .e_perm = ACL_READ,
                   .e_id = static_cast<uint32_t>(ACL_UNDEFINED_ID)},
                  {.e_tag = ACL_MASK,
                   .e_perm = ACL_READ | ACL_WRITE,
                   .e_id = static_cast<uint32_t>(ACL_UNDEFINED_ID)},
                  {.e_tag = ACL_OTHER,
                   .e_perm = ACL_READ,
                   .e_id = static_cast<uint32_t>(ACL_UNDEFINED_ID)}}};
  ASSERT_THAT(
      BackingSetxattr(path, "system.posix_acl_access",
                      std::bit_cast<std::array<uint8_t, sizeof(acl)>>(acl), 0),
      IsOk());
  auto read_acl = [&]() -> absl::StatusOr<std::string> {
    // chosen: room for the ACL; getxattr(2) fails with ERANGE on a smaller
    // buffer.
    constexpr size_t kAclBufBytes = 256;
    std::string value(kAclBufBytes, '\0');
    ASSIGN_OR_RETURN(size_t n, BackingGetxattr(path, "system.posix_acl_access",
                                               value.data(), value.size()));
    value.resize(n);
    return value;
  };
  ASSERT_OK_AND_ASSIGN(std::string before, read_acl());
  ASSERT_OK_AND_ASSIGN(struct stat st, syscalls::stat(path));
  ASSERT_THAT(
      syscalls::chmod(path, (st.st_mode & kModeBits) | S_ISUID | S_ISGID),
      IsOk());
  EXPECT_THAT(read_acl(), IsOkAndHolds(before));
  EXPECT_EQ(Mode(path), "6664");
}

// The ACL user::rw- group::rw- other::rw-, a minimal one
// (include/uapi/linux/posix_acl_xattr.h, posix_acl.h (Linux v7.3-rc7)): it
// names no user or group, and is equivalent to the permission bits 0666. The
// access ACL, or the one `xattr` names.
absl::Status SetMinimalAcl(std::string_view path,
                           std::string_view xattr = "system.posix_acl_access") {
  // chosen: the three entries of a minimal ACL.
  constexpr size_t kAclEntries = 3;
  constexpr uint16_t kReadWrite = ACL_READ | ACL_WRITE;
  constexpr auto kNoId = static_cast<uint32_t>(ACL_UNDEFINED_ID);
  struct {
    posix_acl_xattr_header header;
    posix_acl_xattr_entry entries[kAclEntries];
  } acl = {
      .header = {.a_version = POSIX_ACL_XATTR_VERSION},
      .entries = {{.e_tag = ACL_USER_OBJ, .e_perm = kReadWrite, .e_id = kNoId},
                  {.e_tag = ACL_GROUP_OBJ, .e_perm = kReadWrite, .e_id = kNoId},
                  {.e_tag = ACL_OTHER, .e_perm = kReadWrite, .e_id = kNoId}}};
  return BackingSetxattr(
      path, xattr, std::bit_cast<std::array<uint8_t, sizeof(acl)>>(acl), 0);
}

// The file system of a new file applies the umask, and only where the parent
// has no default ACL: with one, the file's mode is the call's within the ACL
// (fs/posix_acl.c:posix_acl_create; include/linux/namei.h:mode_strip_umask
// leaves an IS_POSIXACL inode to it).
TEST(UmaskFactsTest, TheUmaskYieldsToTheParentsDefaultAcl) {
  constexpr mode_t kUmask = 0077;
  constexpr mode_t kAsked = 0666;
  std::string plain = Path(Native(), "umask");
  std::string inherits = Path(Native(), "umask-default-acl");
  ASSERT_THAT(Mkdir(plain), IsOk());
  ASSERT_THAT(Mkdir(inherits), IsOk());
  ASSERT_THAT(SetMinimalAcl(inherits, "system.posix_acl_default"), IsOk());
  auto create = [&](const std::string &dir) -> absl::Status {
    syscalls::umask(kUmask);
    return BackingOpenat(DirFd::kCwd, Path(dir, "f"), O_CREAT | O_WRONLY,
                         kAsked)
        .status();
  };
  // Each in a child, whose umask ends with it.
  EXPECT_EQ(ResultAs([&] { return create(plain); }, std::nullopt), "ok");
  EXPECT_EQ(ResultAs([&] { return create(inherits); }, std::nullopt), "ok");
  EXPECT_EQ(Mode(Path(plain, "f")), "600");
  EXPECT_EQ(Mode(Path(inherits, "f")), "666");
}

// Setting an access ACL clears setgid as a chmod does, by
// posix_acl_update_mode's in_group_or_capable (fs/posix_acl.c, fs/inode.c
// (Linux v7.3-rc7)): for a caller outside the file's group without
// CAP_FSETID, root included, and for no one else. dcfs's backing setxattr
// must decide it so, with the caller's CAP_FSETID (caller_capabilities_test's
// AnAccessAclClearsSetgidAsNativelyForRoot). The minimal ACL is stored as no
// xattr: the file systems set the permission bits instead.
TEST(SetidFactsTest, AnAccessAclClearsSetgidOutsideTheGroupWithoutCapFsetid) {
  std::string without = Path(Native(), "acl-nofsetid-2666");
  std::string holder = Path(Native(), "acl-root-2666");
  std::string in_group = Path(Native(), "acl-nofsetid-group0-2666");
  ASSERT_THAT(MakeFile(without, 0, 2000, 02666), IsOk());
  ASSERT_THAT(MakeFile(holder, 0, 2000, 02666), IsOk());
  ASSERT_THAT(MakeFile(in_group, 0, 0, 02666), IsOk());
  EXPECT_EQ(ResultWithout(CAP_FSETID, [&] { return SetMinimalAcl(without); }),
            "ok");
  EXPECT_EQ(ResultAs([&] { return SetMinimalAcl(holder); }, std::nullopt),
            "ok");
  EXPECT_EQ(ResultWithout(CAP_FSETID, [&] { return SetMinimalAcl(in_group); }),
            "ok");
  EXPECT_EQ(Mode(without), "666");
  EXPECT_EQ(Mode(holder), "2666");
  EXPECT_EQ(Mode(in_group), "2666");
  for (const std::string &path : {without, holder, in_group}) {
    // A size of 0 asks only for the value's size (getxattr(2)).
    EXPECT_EQ(
        Result(BackingGetxattr(path, "system.posix_acl_access", nullptr, 0)
                   .status()),
        "ENODATA")
        << path;
  }
}

// CAP_FSETID of a user namespace counts over a file whose owner and group it
// maps both (kernel/capability.c:capable_wrt_inode_uidgid): there a write, a
// chown of nothing and an access ACL by its root, outside the group, keep
// setgid. With the owner or the group unmapped a write clears it.
TEST(SetidFactsTest, ANamespacedCapFsetidNeedsBothIdsMapped) {
  constexpr mode_t kSetgid = 02666;
  constexpr uid_t kUnmapped = 3000;
  struct File {
    std::string path;
    uid_t uid = 0;
    gid_t gid = kSharedGroup;
    std::string left = "2666";  // the mode the namespace's root leaves it
  };
  File written = {.path = Path(Native(), "userns-write")};
  File chowned = {.path = Path(Native(), "userns-chown")};
  File acl = {.path = Path(Native(), "userns-acl")};
  File owner = {
      .path = Path(Native(), "userns-owner"), .uid = kUnmapped, .left = "666"};
  File group = {
      .path = Path(Native(), "userns-group"), .gid = kUnmapped, .left = "666"};
  std::vector<File> files = {written, chowned, acl, owner, group};
  for (const File &file : files) {
    ASSERT_THAT(MakeFile(file.path, file.uid, file.gid, kSetgid), IsOk());
  }
  EXPECT_THAT(
      InUserNamespace(absl::StrCat("0 0 1\n2000 ", kSharedGroup, " 1\n"),
                      [&]() -> absl::StatusOr<std::string> {
                        for (const File &file : {written, owner, group}) {
                          RETURN_IF_ERROR(Make(Change::kWrite, file.path));
                        }
                        RETURN_IF_ERROR(BackingFchownat(
                            DirFd::kCwd, chowned.path, static_cast<uid_t>(-1),
                            static_cast<gid_t>(-1), 0));
                        RETURN_IF_ERROR(SetMinimalAcl(acl.path));
                        return "ok";
                      }),
      IsOkAndHolds("ok"));
  for (const File &file : files) EXPECT_EQ(Mode(file.path), file.left);
}

// CAP_FOWNER of a user namespace needs only the owner mapped
// (fs/inode.c:inode_owner_or_capable): its root changes the mode of such a
// file of an unmapped group, and not that of a file of an unmapped owner.
TEST(SetidFactsTest, ANamespacedCapFownerNeedsTheOwnerMapped) {
  constexpr mode_t kBefore = 0644;
  constexpr mode_t kAfter = 0600;
  constexpr uid_t kMapped = 2000;
  constexpr uid_t kUnmapped = 3000;
  std::string mapped = Path(Native(), "userns-chmod-mapped");
  std::string unmapped = Path(Native(), "userns-chmod-unmapped");
  ASSERT_THAT(MakeFile(mapped, kMapped, kUnmapped, kBefore), IsOk());
  ASSERT_THAT(MakeFile(unmapped, kUnmapped, 0, kBefore), IsOk());
  EXPECT_THAT(
      InUserNamespace(
          absl::StrCat("0 0 1\n", kMapped, " ", kMapped, " 1\n"), kRootAlone,
          [&]() -> absl::StatusOr<std::string> {
            return absl::StrCat(Result(syscalls::chmod(mapped, kAfter)), " ",
                                Result(syscalls::chmod(unmapped, kAfter)));
          },
          [] { return absl::OkStatus(); }),
      IsOkAndHolds("ok EPERM"));
  EXPECT_EQ(Mode(mapped), "600");
  EXPECT_EQ(Mode(unmapped), "644");
}

// ---------------------------------------------------------------------------
// The user namespace and /proc
//
// mount.dcfs refuses a child user namespace by /proc/self/ns/user's inode
// (bedrock/proc_status.h's InInitUserNamespace, USER_NS_INIT_INO,
// include/uapi/linux/nsfs.h:50); NS_GET_PARENT cannot tell, since it fails
// with EPERM in every user namespace (fs/nsfs.c:235-238 calls ns_get_owner,
// kernel/user_namespace.c:1377-1393, which refuses any owner outside the
// caller's namespace, the init namespace's absent one included). dcfs reads a
// caller's groups from /proc/<tid>/task/<tid>/status, mode 0444 with no ptrace
// check (fs/proc/base.c:3650), and vouches for its CAP_FSETID only through
// /proc/<tid>/task/<tid>/ns/user, which proc_ns_get_link opens only with
// ptrace read access (fs/proc/namespaces.c:63-64; cap_ptrace_access_check,
// security/commoncap.c:164).
// ---------------------------------------------------------------------------

// `fn`'s Result, run in a child that has moved into a user namespace of its
// own (no ids mapped: none of these needs one).
std::string ResultInChildUserNamespace(absl::FunctionRef<absl::Status()> fn) {
  return ResultAs(
      [&]() -> absl::Status {
        RETURN_IF_ERROR(syscalls::unshare(CLONE_NEWUSER));
        return fn();
      },
      std::nullopt);
}

absl::Status NsGetParentOfMine() {
  ASSIGN_OR_RETURN(FileDescriptor user,
                   syscalls::open("/proc/self/ns/user", O_RDONLY));
  return BackingIoctl<NS_GET_PARENT>(user).status();
}

TEST(UserNamespaceFactsTest, NsGetParentFailsWithEpermInEveryUserNamespace) {
  EXPECT_EQ(Result(NsGetParentOfMine()), "EPERM");
  EXPECT_EQ(ResultInChildUserNamespace([] { return NsGetParentOfMine(); }),
            "EPERM");
}

TEST(UserNamespaceFactsTest, OnlyTheInitUserNamespaceHasUserNsInitIno) {
  EXPECT_THAT(InInitUserNamespace(), IsOkAndHolds(true));
  EXPECT_EQ(ResultInChildUserNamespace([]() -> absl::Status {
              ASSIGN_OR_RETURN(bool init, InInitUserNamespace());
              if (!init) return absl::OkStatus();
              return InternalErrorBuilder()
                     << "A child user namespace has USER_NS_INIT_INO";
            }),
            "ok");
}

// bob reads root's status file, but follows neither root's ns/user link nor
// that of this process, root with every capability, from a root without
// CAP_SYS_PTRACE.
TEST(ProcFactsTest, AStatusFileIsAnyonesButANamespaceLinkNeedsPtrace) {
  std::string status = absl::StrCat("/proc/", syscalls::getpid(), "/task/",
                                    syscalls::getpid(), "/status");
  std::string ns = absl::StrCat("/proc/", syscalls::getpid(), "/task/",
                                syscalls::getpid(), "/ns/user");
  EXPECT_EQ(ResultAs([&] { return ReadFileToString(status).status(); }, Bob()),
            "ok");
  EXPECT_EQ(ResultAs([&] { return syscalls::stat(ns).status(); }, Bob()),
            "EACCES");
  EXPECT_EQ(ResultWithout(CAP_SYS_PTRACE,
                          [&] { return syscalls::stat(ns).status(); }),
            "EACCES");
}

// ---------------------------------------------------------------------------
// Who may open a file for writing, and what an open file keeps
//
// What dcfs's opens for writing of the backing's file rest on
// (DirCacheFS::OpenToWrite, KeepsWriteFd). Linux v7.3-rc7.
// ---------------------------------------------------------------------------

constexpr mode_t kProgramMode = 0755;

// An open file that may write keeps the kernel from starting a program of the
// file (fs/exec.c:do_open_execat's exe_file_deny_write_access against
// include/linux/fs.h:get_write_access), whoever has it open and whether it has
// written; one that only reads does not. The file is no program in any format,
// which the kernel finds out after that: ENOEXEC.
TEST(WritableOpenFactsTest, NoProgramStartsFromAFileOpenForWriting) {
  std::string path = Path(Native(), "started");
  ASSERT_THAT(WriteFile(path, "x"), IsOk());
  ASSERT_THAT(BackingFchmodat(DirFd::kCwd, path, kProgramMode, 0), IsOk());
  auto start = [&] {
    std::vector<std::string> argv = {path};
    return Result(syscalls::posix_spawn(path, {}, argv, {}).status());
  };
  EXPECT_EQ(start(), "ENOEXEC");
  for (int flags : {O_WRONLY, O_RDWR}) {
    ASSERT_OK_AND_ASSIGN(FileDescriptor writer, syscalls::open(path, flags));
    EXPECT_EQ(start(), "ETXTBSY") << flags;
    ASSERT_THAT(writer.Close(), IsOk());
    EXPECT_EQ(start(), "ENOEXEC") << flags;
  }
  ASSERT_OK_AND_ASSIGN(FileDescriptor reader, syscalls::open(path, O_RDONLY));
  EXPECT_EQ(start(), "ENOEXEC");
}

// Access mode 3 asks for the permission to read and to write, and gives an
// open file neither (include/linux/fs.h:OPEN_FMODE).
TEST(WritableOpenFactsTest, AnOpenOfModeThreeNeitherReadsNorWrites) {
  std::string path = Path(Native(), "mode_three");
  ASSERT_THAT(WriteFile(path, "x"), IsOk());
  ASSERT_OK_AND_ASSIGN(FileDescriptor file, syscalls::open(path, O_ACCMODE));
  char byte = 0;
  EXPECT_EQ(Result(BackingPread(file, &byte, 1, 0).status()), "EBADF");
  EXPECT_EQ(Result(BackingPwrite(file, "y", 1, 0).status()), "EBADF");
}

// A flag set since a file was opened for writing refuses new opens
// (fs/namei.c:may_open): append-only those without O_APPEND, immutable each.
// The open there was goes on: of an append-only file it still preallocates
// (fs/open.c:vfs_fallocate looks at no O_APPEND) and takes a copy
// (fs/read_write.c:generic_copy_file_checks); of an immutable one it does
// neither.
TEST(WritableOpenFactsTest, AnOpenKeepsItsRightsWhenTheFlagsChange) {
  std::string path = Path(Native(), "flags_since");
  std::string source = Path(Native(), "flags_since_source");
  ASSERT_THAT(WriteFile(path, std::string(kPage, 'a')), IsOk());
  ASSERT_THAT(WriteFile(source, std::string(kPage, 'b')), IsOk());
  ASSERT_OK_AND_ASSIGN(FileDescriptor from, syscalls::open(source, O_RDONLY));
  ASSERT_OK_AND_ASSIGN(FileDescriptor writer, syscalls::open(path, O_RDWR));
  int flags = 0;
  ASSERT_THAT(BackingIoctl<FS_IOC_GETFLAGS>(writer, &flags), IsOk());
  absl::Cleanup clear = [&] {
    EXPECT_THAT(BackingIoctl<FS_IOC_SETFLAGS>(writer, &flags), IsOk());
  };
  auto results = [&](int flag) -> absl::StatusOr<std::vector<std::string>> {
    int with = flags | flag;
    RETURN_IF_ERROR(BackingIoctl<FS_IOC_SETFLAGS>(writer, &with).status());
    return std::vector<std::string>{
        Result(syscalls::open(path, O_WRONLY).status()),
        Result(syscalls::open(path, O_WRONLY | O_APPEND).status()),
        Result(BackingFallocate(writer, 0, 0, 2 * kPage)),
        Result(BackingCopyFileRange(from, 0, writer, 0, kPage, 0).status())};
  };
  EXPECT_THAT(results(FS_APPEND_FL),
              IsOkAndHolds(ElementsAre("EPERM", "ok", "ok", "ok")));
  EXPECT_THAT(results(FS_IMMUTABLE_FL),
              IsOkAndHolds(ElementsAre("EPERM", "EPERM", "EPERM", "EPERM")));
}

// Whether a copy may go to an open file is asked of the flags that it has at
// the copy (fs/read_write.c:generic_copy_file_checks), not at the open.
TEST(WritableOpenFactsTest, ACopyIsRefusedOnlyWhileTheDestinationAppends) {
  std::string path = Path(Native(), "appends");
  std::string source = Path(Native(), "appends_source");
  ASSERT_THAT(WriteFile(path, "a"), IsOk());
  ASSERT_THAT(WriteFile(source, "b"), IsOk());
  ASSERT_OK_AND_ASSIGN(FileDescriptor from, syscalls::open(source, O_RDONLY));
  ASSERT_OK_AND_ASSIGN(FileDescriptor to,
                       syscalls::open(path, O_WRONLY | O_APPEND));
  auto copy = [&] {
    return Result(BackingCopyFileRange(from, 0, to, 0, 1, 0).status());
  };
  EXPECT_EQ(copy(), "EBADF");
  ASSERT_OK_AND_ASSIGN(int flags, syscalls::fcntl<F_GETFL>(to));
  ASSERT_THAT(syscalls::fcntl<F_SETFL>(to, flags & ~O_APPEND), IsOk());
  EXPECT_EQ(copy(), "ok");
}

// An append-only inode (FS_APPEND_FL) answers EPERM to pwritev2(2) with
// RWF_NOAPPEND through an O_APPEND descriptor, at 0 and at the end of the file
// alike, and keeps its contents; without the flag the same writes land at
// their offsets (include/linux/fs.h:kiocb_set_rw_flags). This is the refusal
// dcfs's WriteAt acts on (F3065). The offsets the kernel sends a FUSE server
// for such writes are not claimed here: they are FuseRequestFactsTest's.
TEST(NoAppendFactsTest, AnAppendOnlyInodeRefusesAnUnappendedWriteAtAnyOffset) {
  std::string path = Path(Native(), "noappend");
  // chosen: 13 bytes, so that a write at 0 and one at the end differ.
  constexpr std::string_view kBefore = "append to me\n";
  // The contents once both writes land: "b" was put at offset 13, the end.
  std::string after = "aaaaaaaaaame\nb";
  ASSERT_THAT(WriteFile(path, kBefore), IsOk());
  ASSERT_OK_AND_ASSIGN(FileDescriptor fd,
                       syscalls::open(path, O_WRONLY | O_APPEND));
  int flags = 0;
  ASSERT_THAT(BackingIoctl<FS_IOC_GETFLAGS>(fd, &flags), IsOk());
  // The flags as they were, so that the test's directory can be removed;
  // declared before the change it undoes.
  absl::Cleanup clear = [&] {
    EXPECT_THAT(BackingIoctl<FS_IOC_SETFLAGS>(fd, &flags), IsOk());
  };
  // The outcome of one unappended write of `data` at `at`.
  auto unappended = [&](std::string data, off_t at) {
    struct iovec iov = {.iov_base = data.data(), .iov_len = data.size()};
    return Outcome(BackingPwritev2(fd, std::span(&iov, 1), at, RWF_NOAPPEND));
  };
  auto contents = [&] { return ReadFileToString(path); };
  // Without the flag both writes land where they are put.
  EXPECT_EQ(unappended(std::string(10, 'a'), 0), "10");
  EXPECT_THAT(contents(), IsOkAndHolds("aaaaaaaaaame\n"));
  EXPECT_EQ(unappended("b", static_cast<off_t>(kBefore.size())), "1");
  EXPECT_THAT(contents(), IsOkAndHolds(after));
  // With it both are refused whatever the offset, and the file stays.
  int with_append = flags | FS_APPEND_FL;
  ASSERT_THAT(BackingIoctl<FS_IOC_SETFLAGS>(fd, &with_append), IsOk());
  EXPECT_EQ(unappended(std::string(10, 'x'), 0), "-1 EPERM");
  EXPECT_THAT(contents(), IsOkAndHolds(after));
  EXPECT_EQ(unappended("y", static_cast<off_t>(after.size())), "-1 EPERM");
  EXPECT_THAT(contents(), IsOkAndHolds(after));
  // A plain write through the O_APPEND descriptor still appends.
  EXPECT_EQ(Outcome(BackingWrite(fd, "c", 1)), "1");
  EXPECT_THAT(contents(), IsOkAndHolds("aaaaaaaaaame\nbc"));
}

// copy_file_range(2) from the end of its source, or from past it, copies
// nothing and answers 0, not an error: the kernel shortens the copy to the
// source's end, and a copy shortened to nothing is done (fs/read_write.c:
// vfs_copy_file_range, generic_copy_file_checks). So when the backing
// answers that a copy copied nothing, dcfs answers 0 and syncs nothing.
TEST(CopyFactsTest, ACopyFromTheSourcesEndCopiesNothing) {
  std::string from = Path(Native(), "copy_end_from");
  std::string to = Path(Native(), "copy_end_to");
  ASSERT_THAT(WriteFile(from, "ab"), IsOk());
  ASSERT_THAT(WriteFile(to, ""), IsOk());
  ASSERT_OK_AND_ASSIGN(FileDescriptor src, syscalls::open(from, O_RDONLY));
  ASSERT_OK_AND_ASSIGN(FileDescriptor dst, syscalls::open(to, O_WRONLY));
  EXPECT_THAT(BackingCopyFileRange(src, 2, dst, 0, 4, 0), IsOkAndHolds(0u));
  EXPECT_THAT(BackingCopyFileRange(src, 3, dst, 0, 4, 0), IsOkAndHolds(0u));
  EXPECT_THAT(ReadFileToString(to), IsOkAndHolds(""));
  // The control: one byte before the end, the byte that is left is copied.
  EXPECT_THAT(BackingCopyFileRange(src, 1, dst, 0, 4, 0), IsOkAndHolds(1u));
  EXPECT_THAT(ReadFileToString(to), IsOkAndHolds("b"));
}

// A copy that copies the bytes looks for a signal before each part, and ends at
// any (fs/splice.c:splice_from_pipe_next, signal_pending, Linux v6.18). ext4
// has no other way to copy. One that shares the blocks ends for a fatal signal
// alone (fs/xfs/xfs_reflink.c:xfs_reflink_remap_blocks, fs/btrfs/reflink.c:
// btrfs_clone, fatal_signal_pending). So dcfs copies in pieces on ext4, and
// stops between two of them for a caller with a signal. Here the signal waits
// when the copy begins.
// No proof, and none tried: it is the kernel's answer.
TEST(CopyFactsTest, OnlyACopyOfTheBytesEndsAtASignal) {
  constexpr size_t kSize = 64 << 10;
  std::string from = Path(Native(), "copy_signal_from");
  std::string to = Path(Native(), "copy_signal_to");
  ASSERT_THAT(WriteFile(from, std::string(kSize, 'x')), IsOk());
  ASSERT_THAT(WriteFile(to, ""), IsOk());
  ASSERT_OK_AND_ASSIGN(FileDescriptor src, syscalls::open(from, O_RDONLY));
  ASSERT_OK_AND_ASSIGN(FileDescriptor dst, syscalls::open(to, O_WRONLY));
  // Another child shows the numbers of the descriptors, which each has.
  ASSERT_OK_AND_ASSIGN(ProcessInCall child,
                       ProcessInCall::Start({.number = SYS_getpid}));
  ASSERT_OK_AND_ASSIGN(std::vector<int> in, DescriptorsOn(child.pid(), from));
  ASSERT_OK_AND_ASSIGN(std::vector<int> out, DescriptorsOn(child.pid(), to));
  ASSERT_THAT(in, SizeIs(1));
  ASSERT_THAT(out, SizeIs(1));
  ASSERT_OK_AND_ASSIGN(
      ProcessInCall copier,
      ProcessInCall::Start(
          {.number = SYS_copy_file_range,
           .args = {static_cast<uint64_t>(in[0]), 0,
                    static_cast<uint64_t>(out[0]), 0, kSize, 0}}));
  ASSERT_THAT(syscalls::kill(copier.pid(), SIGUSR1), IsOk());
  // To the end of the call.
  ASSERT_THAT(Ptrace(PTRACE_SYSCALL, copier.pid()), IsOk());
  int status = 0;
  ASSERT_THAT(syscalls::waitpid(copier.pid(), &status, 0), IsOk());
  ASSERT_TRUE(WIFSTOPPED(status) && WSTOPSIG(status) == SIGTRAP)
      << DescribeWaitStatus(status);
  ASSERT_OK_AND_ASSIGN(struct statfs fs, syscalls::statfs(Native()));
  bool ext4 = static_cast<uint32_t>(fs.f_type) == EXT4_SUPER_MAGIC;
  EXPECT_THAT(ReadFileToString(to),
              IsOkAndHolds(SizeIs(ext4 ? size_t{0} : kSize)));
}

// ---------------------------------------------------------------------------
// flock(2), pidfds and the files of a killed process
//
// The umount helper waits on the cache database's own lock, not on another
// lock of the daemon's (dcfs/umount_helper.h), because a killed process's
// files are released one at a time, newest first: close_files drops them in
// descriptor order (fs/file.c:474-500), each last fput queues the release as
// task work (fs/file_table.c:563-574, __fput_deferred), task_work_add pushes it
// on the head of the task's list (kernel/task_work.c:73-77) and task_work_run
// runs the list from the head, with cond_resched() after each release
// (kernel/task_work.c:231-236). That order is the cause of the helper's wait on
// this lock, pinned below as such; nothing relies on it. What
// crashed_daemon_test relies on:
// - a flock belongs to the open file description (fs/locks.c:484-490,
//   flock_make_lock: the lock's file and owner are the struct file), and is
//   removed only when that file is released (fs/file_table.c:504, __fput's
//   locks_remove_file), so a copy of the descriptor in another process, made
//   with pidfd_getfd(2), keeps it held after the process that took it exits;
// - a pidfd polls readable once the process has exited, which is after its
//   files are released: do_exit runs exit_files and then exit_task_work, which
//   runs the queued releases, before exit_notify (kernel/exit.c:981, 986, 998),
//   which notifies the pidfd (kernel/signal.c:2258, do_notify_pidfd from
//   do_notify_parent; fs/pidfs.c:306-326, pidfd_poll).
// ---------------------------------------------------------------------------

// A stopped child that has opened files and taken an exclusive flock on each.
struct Holder {
  pid_t pid;
  FileDescriptor pidfd = {};
  std::vector<int> fds = {};  // the child's descriptors of the files, in order
};

// Starts a child that opens `paths` read-only in order, locks each and stops
// itself; returns once it has stopped (waitpid's WUNTRACED: the event, no
// timer). SIGKILL ends it.
absl::StatusOr<Holder> StartHolder(const std::vector<std::string> &paths) {
  ASSIGN_OR_RETURN(pid_t pid, syscalls::fork());
  if (pid == 0) {
    for (const std::string &path : paths) {
      absl::StatusOr<FileDescriptor> fd = syscalls::open(path, O_RDONLY);
      if (!fd.ok() || !syscalls::flock(*fd, LOCK_EX).ok()) syscalls::_exit(1);
      // Left open: the child stops holding it.
      std::move(*fd).Leak();
    }
    if (!syscalls::kill(syscalls::getpid(), SIGSTOP).ok()) syscalls::_exit(1);
    syscalls::_exit(0);
  }
  Holder holder{.pid = pid};
  ASSIGN_OR_RETURN(holder.pidfd, syscalls::pidfd_open(pid));
  int wait_status = 0;
  RETURN_IF_ERROR(syscalls::waitpid(pid, &wait_status, WUNTRACED).status());
  if (!WIFSTOPPED(wait_status)) {
    return InternalErrorBuilder() << "The holder ended instead of stopping: "
                                  << DescribeWaitStatus(wait_status);
  }
  for (const std::string &path : paths) {
    ASSIGN_OR_RETURN(std::vector<int> fds, DescriptorsOn(pid, path));
    if (fds.size() != 1) {
      return InternalErrorBuilder()
             << "The holder has " << fds.size() << " descriptors on " << path;
    }
    holder.fds.push_back(fds[0]);
  }
  return holder;
}

// An exclusive flock of `path` that does not wait, given up at once.
absl::Status TryLock(std::string_view path) {
  ASSIGN_OR_RETURN(FileDescriptor fd, syscalls::open(path, O_RDONLY));
  return syscalls::flock(fd, LOCK_EX | LOCK_NB);
}

TEST(FlockFactsTest, ACopyOfTheDescriptorKeepsTheLockAfterItsTakerExits) {
  std::string path = Path(Native(), "flock_copy");
  ASSERT_THAT(WriteFile(path), IsOk());
  ASSERT_OK_AND_ASSIGN(Holder holder, StartHolder({path}));
  ASSERT_OK_AND_ASSIGN(FileDescriptor copy,
                       syscalls::pidfd_getfd(holder.pidfd, holder.fds[0]));
  ASSERT_THAT(syscalls::kill(holder.pid, SIGKILL), IsOk());
  ASSERT_THAT(syscalls::waitpid(holder.pid, nullptr, 0), IsOk());
  EXPECT_EQ(Result(TryLock(path)), "EAGAIN");
  ASSERT_THAT(syscalls::close(std::move(copy)), IsOk());
  EXPECT_EQ(Result(TryLock(path)), "ok");
}

TEST(PidfdFactsTest, APidfdIsReadableOnlyOnceTheFilesAreReleased) {
  std::string path = Path(Native(), "pidfd_files");
  ASSERT_THAT(WriteFile(path), IsOk());
  ASSERT_OK_AND_ASSIGN(Holder holder, StartHolder({path}));
  ASSERT_THAT(syscalls::kill(holder.pid, SIGKILL), IsOk());
  ASSERT_THAT(syscalls::poll(holder.pidfd, POLLIN, -1), IsOkAndHolds(POLLIN));
  // Before the reap: readable already means released.
  EXPECT_EQ(Result(TryLock(path)), "ok");
  ASSERT_THAT(syscalls::waitpid(holder.pid, nullptr, 0), IsOk());
}

// The cause of the helper's wait on the cache lock, not something dcfs relies
// on: a failure here means the kernel changed its order, and needs no change to
// dcfs. inotify queues a file's close event as the file is released
// (fs/file_table.c:498, fsnotify_close in __fput), so the order of the events
// is the order of the releases.
TEST(ExitFactsTest, AKilledProcessReleasesItsFilesNewestFirst) {
  std::string dir = Path(Native(), "release_order");
  ASSERT_THAT(Mkdir(dir), IsOk());
  ASSERT_THAT(WriteFile(Path(dir, "older")), IsOk());
  ASSERT_THAT(WriteFile(Path(dir, "newer")), IsOk());
  ASSERT_OK_AND_ASSIGN(Holder holder,
                       StartHolder({Path(dir, "older"), Path(dir, "newer")}));
  ASSERT_LT(holder.fds[0], holder.fds[1]);
  ASSERT_OK_AND_ASSIGN(Notifier notifier, Notifier::Create());
  ASSERT_THAT(notifier.Watch(dir, IN_CLOSE_NOWRITE), IsOk());
  ASSERT_THAT(syscalls::kill(holder.pid, SIGKILL), IsOk());
  ASSERT_THAT(syscalls::waitpid(holder.pid, nullptr, 0), IsOk());
  ASSERT_OK_AND_ASSIGN(std::vector<Notifier::Event> events, notifier.Drain());
  std::vector<std::string> released;
  released.reserve(events.size());
  for (const Notifier::Event &e : events) released.push_back(e.name);
  EXPECT_THAT(released, ElementsAre("newer", "older"));
}

// ---------------------------------------------------------------------------
// A stopped ext4
//
// What a sync point relies on (dcfs/backing.cc, SyncfsMadeDurable): an ext4
// that stopped fails fsync, and its syncfs fails from Linux 6.13 on but
// succeeds on 6.12. The ext4 is the test's own (test/qemu/BUILD.bazel,
// kernel_facts_test_ext4 and _btrfs: vdc), mounted errors=remount-ro and
// stopped by an error, through ext4's sysfs trigger of ext4_error
// (trigger_test_error). Under that option ext4_handle_error stops it: 6.12 sets
// the shutdown flag FS_IOC_SHUTDOWN sets (fs/ext4/super.c:703-704 at
// v6.12), 6.15 and later emergency_ro. ext4_sync_file then fails first thing:
// EIO for the shutdown flag at v6.12 (fs/ext4/fsync.c:135-136),
// ext4_emergency_state's EIO or EROFS now. Lines of the newest code are Linux
// v7.3-rc7's: the trigger fs/ext4/sysfs.c:118 (117 at v6.12), emergency_ro
// fs/ext4/super.c:748, fs/ext4/fsync.c:134-136, fs/ext4/ext4.h:2434-2441.
// ---------------------------------------------------------------------------

// vdc is ext4 in two kernel_facts_test_* variants and xfs in the third (a
// microvm guest has no device left for a second one). The variant is the
// filesystem of vdb, where TestTmp() lives: vdc is xfs exactly when vdb is, so
// a missing or unreadable vdc fails the test that needs it instead of
// skipping it.
absl::StatusOr<bool> VariantIsXfs() {
  ASSIGN_OR_RETURN(struct statfs fs, syscalls::statfs(TestTmp()));
  return static_cast<uint32_t>(fs.f_type) == XFS_SUPER_MAGIC;
}

// Fails unless vdc is readable and has `magic` at `offset` of its superblock.
void ExpectVdcMagic(off_t offset, std::string_view magic) {
  ASSERT_OK_AND_ASSIGN(FileDescriptor fd,
                       BackingOpenat(DirFd::kCwd, "/dev/vdc", O_RDONLY));
  std::string buf(magic.size(), '\0');
  ASSERT_OK_AND_ASSIGN(size_t n,
                       BackingPread(fd, buf.data(), buf.size(), offset));
  ASSERT_EQ(n, buf.size());
  ASSERT_EQ(buf, magic);
}

// The ext4 magic 0xEF53, little-endian, at s_magic: 56 bytes into the
// superblock, which starts 1024 bytes in.
constexpr off_t kExt4MagicOffset = 1024 + 56;

// The ext4 on vdc, mounted, and its root open.
class StoppedExt4FactsTest : public ::testing::Test {
 protected:
  void SetUp() override {
    ASSERT_OK_AND_ASSIGN(bool xfs, VariantIsXfs());
    if (xfs) GTEST_SKIP() << "vdc is xfs in this variant";
    ASSERT_NO_FATAL_FAILURE(
        ExpectVdcMagic(kExt4MagicOffset, std::string_view("\x53\xEF", 2)));
    ASSERT_OK_AND_ASSIGN(mount_point_, syscalls::mkdtemp(absl::StrCat(
                                           TestTmp(), "/stopped_XXXXXX")));
    ASSERT_THAT(
        BackingMount("/dev/vdc", mount_point_, "ext4", 0, "errors=remount-ro"),
        IsOk());
    mounted_ = true;
    ASSERT_OK_AND_ASSIGN(root_, BackingOpenat(DirFd::kCwd, mount_point_,
                                              O_RDONLY | O_DIRECTORY));
  }

  void TearDown() override {
    root_ = FileDescriptor();  // Closed before the unmount.
    if (mounted_) EXPECT_THAT(BackingUmount2(mount_point_, 0), IsOk());
  }

  static void Stop() {
    ASSERT_THAT(
        WriteFile("/sys/fs/ext4/vdc/trigger_fs_error", "kernel_facts_test"),
        IsOk());
  }

  std::string mount_point_;
  bool mounted_ = false;
  FileDescriptor root_;
};

TEST_F(StoppedExt4FactsTest, FsyncOfItsRootFails) {
  ASSERT_EQ(Result(BackingFsync(root_)), "ok");
  ASSERT_NO_FATAL_FAILURE(Stop());
  EXPECT_THAT(Result(BackingFsync(root_)), AnyOf("EIO", "EROFS"));
}

// Linux 150c174a6053 ("ext4: return error on syncfs after shutdown",
// v6.13-rc1) made ext4_sync_fs fail once the shutdown flag is set: it
// returned 0 at fs/ext4/super.c:6303-6304 (ext4_sync_fs, Linux v6.12), EIO
// from 6.13 at fs/ext4/super.c:6350-6351 (ext4_sync_fs, Linux v6.13), and
// since 6.15 ext4_emergency_state's EIO or EROFS at
// fs/ext4/super.c:6472-6474 (ext4_emergency_state, Linux v7.3-rc7), which
// syncfs returns at fs/sync.c:159 and :164 (ksys_syncfs, Linux v7.3-rc7).
// BackingFilesystem::syncfs_fails_when_stopped says which, by the release:
// a 6.12.y that took the change fails here, and then the version gate must
// move.
TEST_F(StoppedExt4FactsTest, SyncfsFailsFromLinux6Point13On) {
  ASSERT_EQ(Result(BackingSyncfs(root_)), "ok");
  ASSERT_NO_FATAL_FAILURE(Stop());
  ASSERT_OK_AND_ASSIGN(struct utsname uts, syscalls::uname());
  if (BackingFilesystemFor(EXT4_SUPER_MAGIC, uts.release)
          .syncfs_fails_when_stopped) {
    EXPECT_THAT(Result(BackingSyncfs(root_)), AnyOf("EIO", "EROFS"))
        << uts.release;
  } else {
    EXPECT_EQ(Result(BackingSyncfs(root_)), "ok") << uts.release;
  }
}

// ---------------------------------------------------------------------------
// A shut-down xfs
//
// What a sync point relies on (dcfs/backing.cc:SyncfsMadeDurable; F752):
// xfs_fs_sync_fs returns xfs_log_force's error (fs/xfs/xfs_super.c:874-876 at
// v7.3-rc7, 844-846 at v6.18, 783-785 at v6.12; commit 2d86293c7075, "xfs:
// return errors in xfs_fs_sync_fs", v5.17-rc3, and 5679897eb104, "vfs: make
// sync_filesystem return errors from ->sync_fs", v5.17-rc3, which lets syncfs
// see it), and xfs_log_force answers -EIO
// once the log is shut down (xlog_is_shutdown, fs/xfs/xfs_log.c:2831-2832 at
// v7.3-rc7, 2899-2900 at v6.18, 2920-2921 at v6.12; -EIO at its out_error). So
// syncfs on a shut-down xfs fails on every kernel from 5.17, the floor's 6.12
// included. The xfs is the test's own (test/qemu/BUILD.bazel,
// kernel_facts_test_xfs: vdc), shut down by `testutil shutdown nologflush`
// (bedrock's testutil.c, cmd_shutdown, FS_IOC_SHUTDOWN, the ioctl xfs has as
// XFS_IOC_GOINGDOWN).
// ---------------------------------------------------------------------------

constexpr char kTestutil[] = "/test/data/testutil";

// The xfs on vdc, mounted, and its root open.
class ShutDownXfsFactsTest : public ::testing::Test {
 protected:
  void SetUp() override {
    ASSERT_OK_AND_ASSIGN(bool xfs, VariantIsXfs());
    if (!xfs) GTEST_SKIP() << "vdc is ext4 in this variant";
    ASSERT_NO_FATAL_FAILURE(ExpectVdcMagic(0, "XFSB"));
    ASSERT_OK_AND_ASSIGN(mount_point_, syscalls::mkdtemp(absl::StrCat(
                                           TestTmp(), "/shutdown_XXXXXX")));
    ASSERT_THAT(BackingMount("/dev/vdc", mount_point_, "xfs", 0, nullptr),
                IsOk());
    mounted_ = true;
    ASSERT_OK_AND_ASSIGN(root_, BackingOpenat(DirFd::kCwd, mount_point_,
                                              O_RDONLY | O_DIRECTORY));
  }

  void TearDown() override {
    root_ = FileDescriptor();  // Closed before the unmount.
    if (mounted_) EXPECT_THAT(BackingUmount2(mount_point_, 0), IsOk());
  }

  std::string mount_point_;
  bool mounted_ = false;
  FileDescriptor root_;
};

// Only syncfs is pinned: xfs_dir_fsync calls xfs_log_force_inode
// (fs/xfs/xfs_file.c:78 at Linux v7.3-rc7), which returns 0 when the
// directory has no uncommitted log item (!iip or !seq,
// fs/xfs/xfs_inode.c:2681-2689 at Linux v7.3-rc7) without looking at
// xlog_is_shutdown, so an fsync of an idle root cannot say that the xfs
// stopped.
TEST_F(ShutDownXfsFactsTest, SyncfsFails) {
  ASSERT_EQ(Result(BackingSyncfs(root_)), "ok");
  ASSERT_THAT(RunCommand({kTestutil, "shutdown", mount_point_, "nologflush"}),
              IsOk());
  EXPECT_EQ(Result(BackingSyncfs(root_)), "EIO");
}

// ---------------------------------------------------------------------------
// An ext4 whose journal aborted
//
// What a sync point that calls syncfs or fsync for the durability of a change
// meets on an ext4 whose journal commit failed. A failed commit aborts the
// journal, and the aborted commit's buffers are never written to their place
// (Linux v7.3-rc7: fs/jbd2/commit.c:jbd2_journal_commit_transaction clears
// jbddirty of a forgotten buffer once is_journal_aborted), so the change is
// gone from the disk. ext4 itself stops only when a handle next starts
// (fs/ext4/ext4_jbd2.c:ext4_journal_check_start, "Detected aborted journal",
// which calls ext4_abort and fails with EROFS), and an idle filesystem starts
// none. Until then:
// - the call that asked for the commit fails: ext4_sync_fs waits with
//   jbd2_log_wait_commit (fs/ext4/super.c:ext4_sync_fs), which answers EIO
//   for an aborted journal (fs/jbd2/journal.c:jbd2_log_wait_commit);
// - an fsync of a directory is ext4_force_commit (fs/ext4/fsync.c:
//   ext4_fsync_journal), which finds no transaction left and returns 0 with
//   no I/O at all (fs/jbd2/journal.c:__jbd2_journal_force_commit), though the
//   disk still fails writes;
// - another syncfs fails while the disk fails writes, as the cache flush
//   fails (fs/ext4/super.c:ext4_sync_fs, blkdev_issue_flush). Once the disk
//   works, one syncfs fails and the next succeeds: the failed write of a
//   block-device buffer left AS_EIO on the block device's mapping
//   (fs/buffer.c:mark_buffer_write_io_error), and sync_filesystem reads and
//   clears it once, in sync_blockdev (fs/sync.c:sync_filesystem, via
//   mm/filemap.c:filemap_check_errors).
// The ext4 is the test's own (test/qemu/BUILD.bazel, kernel_facts_test_ext4
// and _btrfs: vdc, under a device-mapper device, bedrock/testonly/dm_device.h,
// whose table the test switches between linear and a dm-flakey that fails
// every write). The xfs variant has no ext4 on vdc, and skips these.
// ---------------------------------------------------------------------------

// The ext4 on vdc, under a device-mapper device that works, to be mounted.
class AbortedJournalFactsTest : public ::testing::Test {
 protected:
  // The device's table: every I/O reaches the disk; then every write fails and
  // reads work (dm-flakey, always in its down interval).
  static constexpr std::string_view kWorks = "/dev/vdc 0";
  static constexpr std::string_view kFailsWrites =
      "/dev/vdc 0 0 1 1 error_writes";
  // commit=2147483: the journal commits when a sync asks for it, not on its
  // timer, so a change is still uncommitted when the writes start to fail.
  // The value is the largest whole number of seconds that fits ext4's bound
  // INT_MAX / HZ at HZ=1000 (fs/ext4/super.c:ext4_parse_param, Opt_commit, at
  // Linux v7.3-rc7), about 25 days: no timer can commit within a test.
  // noinit_itable: no thread zeroing inode tables, whose handles would find
  // the abort; the filesystem is idle.
  static constexpr std::string_view kOptions = "commit=2147483,noinit_itable";

  void SetUp() override {
    ASSERT_OK_AND_ASSIGN(bool xfs, VariantIsXfs());
    if (xfs) GTEST_SKIP() << "vdc is xfs in this variant";
    ASSERT_NO_FATAL_FAILURE(
        ExpectVdcMagic(kExt4MagicOffset, std::string_view("\x53\xEF", 2)));
    // The cache flush through dm-flakey is what fails a syncfs while the disk
    // fails writes: a write-through disk has no flush to fail.
    ASSERT_OK_AND_ASSIGN(std::string cache,
                         ReadFileToString("/sys/block/vdc/queue/write_cache"));
    ASSERT_EQ(cache, "write back\n");
    ASSERT_OK_AND_ASSIGN(uint64_t sectors, DiskSectors("vdc"));
    ASSERT_OK_AND_ASSIGN(
        DmDevice dm,
        DmDevice::Create("aborted_journal", sectors, "linear", kWorks));
    dm_ = std::make_unique<DmDevice>(std::move(dm));
    ASSERT_OK_AND_ASSIGN(mount_point_, syscalls::mkdtemp(absl::StrCat(
                                           TestTmp(), "/aborted_XXXXXX")));
  }

  // After the test's own unmounts: nothing may have the device open.
  void TearDown() override {
    if (dm_ != nullptr) EXPECT_THAT(dm_->Remove(), IsOk());
  }

  absl::Status MountExt4(std::string_view options) const {
    return BackingMount(dm_->path().c_str(), mount_point_, "ext4", 0,
                        std::string(options).c_str());
  }

  // "yes" if statvfs reports the filesystem read-only.
  static std::string ReadOnlyInStatvfs(const FileDescriptor &root) {
    absl::StatusOr<struct statvfs> vfs = BackingFstatvfs(root);
    if (!vfs.ok()) return Result(vfs.status());
    return (vfs->f_flag & ST_RDONLY) != 0 ? "yes" : "no";
  }

  // The device's name for ext4's sysfs directory (sb->s_id): "dm-<minor>".
  std::string SysfsDirectory() const {
    return absl::StrCat("/sys/fs/ext4/",
                        dm_->path().substr(dm_->path().rfind('/') + 1));
  }

  std::unique_ptr<DmDevice> dm_;
  std::string mount_point_;
};

// The facts of the first bullets above, over one lost change: a directory
// created, never committed.
TEST_F(AbortedJournalFactsTest, AnIdleExt4ReportsSuccessOverALostChange) {
  std::string lost = Path(mount_point_, "lost");
  std::vector<std::string> steps;
  {
    ASSERT_THAT(MountExt4(kOptions), IsOk());
    absl::Cleanup unmount = [&] {
      EXPECT_THAT(BackingUmount2(mount_point_, 0), IsOk());
    };
    // Declared after the cleanup, so closed before the unmount.
    ASSERT_OK_AND_ASSIGN(
        FileDescriptor root,
        BackingOpenat(DirFd::kCwd, mount_point_, O_RDONLY | O_DIRECTORY));
    // Whatever the mount wrote is committed: the change is all the next
    // commit holds.
    ASSERT_EQ(Result(BackingSyncfs(root)), "ok");
    ASSERT_THAT(Mkdir(lost), IsOk());  // metadata only
    ASSERT_THAT(dm_->Switch("flakey", kFailsWrites), IsOk());
    steps.push_back(
        absl::StrCat("syncfs, which commits: ", Result(BackingSyncfs(root))));
    steps.push_back(
        absl::StrCat("fsync of the root: ", Result(BackingFsync(root))));
    steps.push_back(
        absl::StrCat("syncfs again: ", Result(BackingSyncfs(root))));
    ASSERT_THAT(dm_->Switch("linear", kWorks), IsOk());
    steps.push_back(
        absl::StrCat("the disk works; syncfs: ", Result(BackingSyncfs(root))));
    steps.push_back(
        absl::StrCat("syncfs again: ", Result(BackingSyncfs(root))));
    steps.push_back(
        absl::StrCat("fsync of the root: ", Result(BackingFsync(root))));
    steps.push_back(absl::StrCat("stat of the change: ",
                                 Result(syscalls::stat(lost).status())));
  }
  ASSERT_THAT(MountExt4(kOptions), IsOk());
  absl::Cleanup unmount = [&] {
    EXPECT_THAT(BackingUmount2(mount_point_, 0), IsOk());
  };
  steps.push_back(absl::StrCat("after a remount, stat of the change: ",
                               Result(syscalls::stat(lost).status())));
  EXPECT_THAT(steps,
              ElementsAre("syncfs, which commits: EIO", "fsync of the root: ok",
                          "syncfs again: EIO", "the disk works; syncfs: EIO",
                          "syncfs again: ok", "fsync of the root: ok",
                          "stat of the change: ok",
                          "after a remount, stat of the change: ENOENT"));
}

// A device-mapper device whose table the kernel refuses is not left made:
// linear's constructor fails on a well-formed table (its device and offset)
// that names a device that does not exist, after the device was created, and
// a later Create of the name still works (else it fails with EBUSY, and so
// would the next test run's).
TEST(DmDeviceTest, AFailedCreateLeavesNoDeviceBehind) {
  constexpr std::string_view kName = "dm_failed_create";
  EXPECT_THAT(DmDevice::Create(kName, 8, "linear", "/dev/no_such_device 0"),
              Not(IsOk()));
  ASSERT_OK_AND_ASSIGN(DmDevice dm, DmDevice::Create(kName, 8, "error", ""));
  EXPECT_THAT(dm.Remove(), IsOk());
}

// Whether a kernel of release `release` (uname's) is Linux 6.15 or later, where
// ext4 stops with emergency_ro (f3054e53c2f3, v6.15-rc1; 8f984530c242 "ext4:
// correct behavior under errors=remount-ro mode"). Before it, ext4_handle_error
// set the shutdown flag (fs/ext4/super.c:ext4_handle_error, Linux v6.12).
bool StopsWithEmergencyReadOnly(std::string_view release) {
  constexpr int kMajor = 6;
  constexpr int kMinor = 15;
  std::vector<std::string_view> parts =
      absl::StrSplit(release, absl::ByAnyChar(".-"));
  int major = 0;
  int minor = 0;
  return parts.size() >= 2 && absl::SimpleAtoi(parts[0], &major) &&
         absl::SimpleAtoi(parts[1], &minor) &&
         (major > kMajor || (major == kMajor && minor >= kMinor));
}

// What a syncfs, a second syncfs and an fsync of the root answer on an ext4
// whose journal aborted, once a write found the abort, by kernel. (What each
// kind of change answers is kernel_facts_ext4_fsync_test's.)
struct AnswersAfterTheAbort {
  std::string syncfs;
  std::string syncfs_again;
  std::string fsync;
};

// Three regimes, by kernel.
AnswersAfterTheAbort AnswersAfterTheAbortOn(std::string_view release) {
  // 6.15 and later: emergency_ro, so every entry that asks
  // ext4_emergency_state fails with EROFS (fs/ext4/ext4.h:ext4_emergency_state;
  // fs/ext4/inode.c:ext4_setattr, fs/ext4/fsync.c:ext4_sync_file,
  // fs/ext4/super.c:ext4_sync_fs, Linux v7.3-rc7): no later sync point sees
  // success.
  if (StopsWithEmergencyReadOnly(release)) {
    return {.syncfs = "EROFS", .syncfs_again = "EROFS", .fsync = "EROFS"};
  }
  // Before 6.15, with syncfs reporting a stopped ext4 (6.13 on, or a 6.12.y
  // that took 150c174a6053; syncfs_fails_when_stopped): the shutdown flag, so
  // ext4_setattr and ext4_sync_file return EIO (fs/ext4/inode.c:ext4_setattr,
  // fs/ext4/fsync.c:ext4_sync_file, Linux v6.12) and so does ext4_sync_fs
  // (fs/ext4/super.c:ext4_sync_fs, Linux v6.13): no later sync point sees
  // success either.
  if (BackingFilesystemFor(EXT4_SUPER_MAGIC, release)
          .syncfs_fails_when_stopped) {
    return {.syncfs = "EIO", .syncfs_again = "EIO", .fsync = "EIO"};
  }
  // Before 6.15, without it (plain 6.12): ext4_sync_fs returns 0 on shutdown
  // (fs/ext4/super.c:ext4_sync_fs, Linux v6.12), so syncfs reaches
  // sync_blockdev, which reports once the AS_EIO the failed write left, as
  // above: one syncfs fails, and the next succeeds over the lost change.
  return {.syncfs = "EIO", .syncfs_again = "ok", .fsync = "EIO"};
}

// What the same ext4 does with writes after its journal aborted: the first
// handle to start finds the abort (fs/ext4/ext4_jbd2.c:ext4_journal_check_start
// as above) and fails with EROFS, and ext4_abort, which is __ext4_error with
// force_ro, stops the filesystem whatever the errors= option says
// (fs/ext4/ext4.h:ext4_abort; fs/ext4/super.c:ext4_handle_error), errors=panic
// aside. How it stops differs by kernel (AnswersAfterTheAbortOn); neither sets
// SB_RDONLY, so statvfs does not report the filesystem read-only.
TEST_F(AbortedJournalFactsTest, WritesAfterTheAbortAreRefused) {
  ASSERT_OK_AND_ASSIGN(struct utsname uts, syscalls::uname());
  AnswersAfterTheAbort answers = AnswersAfterTheAbortOn(uts.release);
  // The default errors= option, and errors=remount-ro, as fault_shutdown_test
  // mounts its backing ext4. Each pass names its own files: the filesystem is
  // the same.
  std::vector<std::string> passes = {
      std::string(kOptions), absl::StrCat(kOptions, ",errors=remount-ro")};
  for (size_t pass = 0; pass < passes.size(); ++pass) {
    SCOPED_TRACE(passes[pass]);
    std::vector<std::string> steps;
    ASSERT_THAT(MountExt4(passes[pass]), IsOk());
    absl::Cleanup unmount = [&] {
      EXPECT_THAT(BackingUmount2(mount_point_, 0), IsOk());
    };
    std::string file = Path(mount_point_, absl::StrCat("file", pass));
    {
      // Declared after the cleanup, so closed before the unmount.
      ASSERT_OK_AND_ASSIGN(
          FileDescriptor root,
          BackingOpenat(DirFd::kCwd, mount_point_, O_RDONLY | O_DIRECTORY));
      ASSERT_THAT(WriteFile(file, ""), IsOk());
      ASSERT_EQ(Result(BackingSyncfs(root)), "ok");
      ASSERT_THAT(Mkdir(Path(mount_point_, absl::StrCat("lost", pass))),
                  IsOk());
      ASSERT_THAT(dm_->Switch("flakey", kFailsWrites), IsOk());
      steps.push_back(
          absl::StrCat("syncfs, which commits: ", Result(BackingSyncfs(root))));
      ASSERT_THAT(dm_->Switch("linear", kWorks), IsOk());
      // The write that finds the abort. Its answer, and every other kind's, is
      // pinned by kernel_facts_ext4_fsync_test.
      ASSERT_THAT(Mkdir(Path(mount_point_, absl::StrCat("after", pass))),
                  Not(IsOk()));
      steps.push_back(
          absl::StrCat("read-only in statvfs: ", ReadOnlyInStatvfs(root)));
      steps.push_back(absl::StrCat("syncfs: ", Result(BackingSyncfs(root))));
      steps.push_back(
          absl::StrCat("syncfs again: ", Result(BackingSyncfs(root))));
      steps.push_back(
          absl::StrCat("fsync of the root: ", Result(BackingFsync(root))));
    }
    EXPECT_THAT(
        steps,
        ElementsAre("syncfs, which commits: EIO", "read-only in statvfs: no",
                    absl::StrCat("syncfs: ", answers.syncfs),
                    absl::StrCat("syncfs again: ", answers.syncfs_again),
                    absl::StrCat("fsync of the root: ", answers.fsync)));
  }
}

// How many errors ext4 has recorded, as /sys/fs/ext4/<device>/errors_count
// shows it, read from the in-memory copy of the on-disk superblock
// (fs/ext4/sysfs.c:ext4_attr_show). The time of the first error is not read:
// the filesystem is shared with the other tests, so whether an error is the
// first depends on which ran before.
absl::StatusOr<uint32_t> ReadErrorCount(std::string_view sysfs) {
  ASSIGN_OR_RETURN(std::string text,
                   ReadFileToString(Path(sysfs, "errors_count")));
  uint32_t count = 0;
  if (!absl::SimpleAtoi(absl::StripAsciiWhitespace(text), &count)) {
    return InternalErrorBuilder() << "errors_count: " << text;
  }
  return count;
}

// What ext4 recorded since `then`: "errors_count +1".
std::string RecordedSince(uint32_t then, std::string_view sysfs) {
  absl::StatusOr<uint32_t> now = ReadErrorCount(sysfs);
  if (!now.ok()) return Result(now.status());
  return absl::StrCat("errors_count +", *now - then);
}

// The next run over an ext4 whose journal aborted, on the live mount: a new
// description of the root, opened after the error, finds no read-only
// filesystem, and the lost change is still there to stat. An idle filesystem
// has not stopped, so one syncfs, by any description, fails with the AS_EIO
// the failed writes left on the block device's mapping (Linux v7.3-rc7:
// fs/buffer.c:mark_buffer_write_io_error; not the superblock's s_wb_err that
// syncfs checks per description), which sync_blockdev clears for all
// (mm/filemap.c:filemap_check_errors): a dcfs sync point is fooled when
// anything syncs first (formal/limitations/idle_journal_abort). One that a
// write found aborted answers as AnswersAfterTheAbortOn says by kernel.
TEST_F(AbortedJournalFactsTest, TheNextRunsSyncfsSucceedsOverTheLostChange) {
  ASSERT_OK_AND_ASSIGN(struct utsname uts, syscalls::uname());
  AnswersAfterTheAbort answers = AnswersAfterTheAbortOn(uts.release);
  // The first run writes nothing after the abort, then it tries to. Each pass
  // names its own files: the filesystem is the same, and the facts above used
  // it, so its error record is compared with the one at the pass's mount.
  for (bool writes : {false, true}) {
    SCOPED_TRACE(writes ? "a write after the abort" : "idle");
    std::string_view pass = writes ? "_writes" : "_idle";
    std::vector<std::string> steps;
    std::string lost = Path(mount_point_, absl::StrCat("next_lost", pass));
    uint32_t at_mount = 0;
    {
      ASSERT_THAT(MountExt4(kOptions), IsOk());
      absl::Cleanup unmount = [&] {
        EXPECT_THAT(BackingUmount2(mount_point_, 0), IsOk());
      };
      ASSERT_OK_AND_ASSIGN(at_mount, ReadErrorCount(SysfsDirectory()));
      // Another program's description, opened before the error and still
      // open: the error is the device's, so whichever description syncs
      // first takes it, and this one, syncing second, is told nothing.
      // Declared after the cleanup, so closed before the unmount.
      ASSERT_OK_AND_ASSIGN(
          FileDescriptor other,
          BackingOpenat(DirFd::kCwd, mount_point_, O_RDONLY | O_DIRECTORY));
      {
        // The first run's description, declared after the cleanup, so closed
        // before the unmount.
        ASSERT_OK_AND_ASSIGN(
            FileDescriptor root,
            BackingOpenat(DirFd::kCwd, mount_point_, O_RDONLY | O_DIRECTORY));
        ASSERT_EQ(Result(BackingSyncfs(root)), "ok");
        ASSERT_THAT(Mkdir(lost), IsOk());  // metadata only
        ASSERT_THAT(dm_->Switch("flakey", kFailsWrites), IsOk());
        steps.push_back(absl::StrCat("syncfs, which commits: ",
                                     Result(BackingSyncfs(root))));
        ASSERT_THAT(dm_->Switch("linear", kWorks), IsOk());
        if (writes) {
          steps.push_back(absl::StrCat(
              "the disk works; mkdir: ",
              Result(Mkdir(
                  Path(mount_point_, absl::StrCat("next_after", pass))))));
        }
      }
      // The next run's description, opened after the error.
      ASSERT_OK_AND_ASSIGN(
          FileDescriptor root,
          BackingOpenat(DirFd::kCwd, mount_point_, O_RDONLY | O_DIRECTORY));
      steps.push_back(absl::StrCat("the next run: ",
                                   RecordedSince(at_mount, SysfsDirectory())));
      steps.push_back(
          absl::StrCat("read-only in statvfs: ", ReadOnlyInStatvfs(root)));
      steps.push_back(absl::StrCat("syncfs: ", Result(BackingSyncfs(root))));
      steps.push_back(absl::StrCat("another description's syncfs: ",
                                   Result(BackingSyncfs(other))));
      steps.push_back(
          absl::StrCat("syncfs again: ", Result(BackingSyncfs(root))));
      steps.push_back(
          absl::StrCat("fsync of the root: ", Result(BackingFsync(root))));
      steps.push_back(absl::StrCat("stat of the change: ",
                                   Result(syscalls::stat(lost).status())));
    }
    ASSERT_THAT(MountExt4(kOptions), IsOk());
    absl::Cleanup unmount = [&] {
      EXPECT_THAT(BackingUmount2(mount_point_, 0), IsOk());
    };
    steps.push_back(absl::StrCat("after a remount: ",
                                 RecordedSince(at_mount, SysfsDirectory())));
    steps.push_back(absl::StrCat("stat of the change: ",
                                 Result(syscalls::stat(lost).status())));
    // ext4 records an error when a handle starts after the abort
    // (fs/ext4/ext4_jbd2.c:ext4_journal_check_start), ext4_handle_error saving
    // it and committing the superblock (fs/ext4/super.c:save_error_info). An
    // idle filesystem starts none, so records nothing; nor does the unmount
    // (the `aborted` test in fs/ext4/super.c:ext4_put_super), nor the next
    // mount: jbd2's record of the abort never reached the failing disk
    // (fs/ext4/super.c:ext4_clear_journal_err).
    if (!writes) {
      EXPECT_THAT(
          steps,
          ElementsAre("syncfs, which commits: EIO",
                      "the next run: errors_count +0",
                      "read-only in statvfs: no", "syncfs: EIO",
                      "another description's syncfs: ok", "syncfs again: ok",
                      "fsync of the root: ok", "stat of the change: ok",
                      "after a remount: errors_count +0",
                      "stat of the change: ENOENT"));
    } else {
      EXPECT_THAT(
          steps,
          ElementsAre(
              "syncfs, which commits: EIO", "the disk works; mkdir: EROFS",
              "the next run: errors_count +1", "read-only in statvfs: no",
              absl::StrCat("syncfs: ", answers.syncfs),
              absl::StrCat("another description's syncfs: ",
                           answers.syncfs_again),
              absl::StrCat("syncfs again: ", answers.syncfs_again),
              absl::StrCat("fsync of the root: ", answers.fsync),
              "stat of the change: ok", "after a remount: errors_count +1",
              "stat of the change: ENOENT"));
    }
  }
}

// What fuse_request.cc's ReplyOutcomeToStatus relies on (F605): the write of a
// reply fails with ENOENT when no request the kernel read has its unique id.
// A connection from which no request was read is enough: fs/fuse/dev.c:2217
// (Linux v6.18, `fuse_dev_do_write`) looks the id up in the processing queue
// and returns -ENOENT when there is none. This pins that branch only, not the
// aborted connection (:2258, `!fpq->connected`).
TEST(FuseDeviceFactsTest, AReplyWithNoPendingRequestFailsWithEnoent) {
  std::string mnt = Path(TestTmp(), "device_mnt");
  ASSERT_THAT(Mkdir(mnt), IsOk());
  absl::Cleanup remove_mnt = [&] {
    EXPECT_THAT(BackingUnlinkat(DirFd::kCwd, mnt, AT_REMOVEDIR), IsOk());
  };
  ASSERT_OK_AND_ASSIGN(FileDescriptor device,
                       BackingOpenat(DirFd::kCwd, "/dev/fuse", O_RDWR));
  std::string data = FuseMountData(device);
  ASSERT_THAT(BackingMount("device-fact", mnt, "fuse", 0, data.c_str()),
              IsOk());
  absl::Cleanup unmount = [&] { EXPECT_THAT(BackingUmount2(mnt, 0), IsOk()); };

  constexpr uint64_t kUnknownUnique = 0x1234;
  struct fuse_out_header out = {};
  out.len = sizeof(out);
  out.unique = kUnknownUnique;
  absl::StatusOr<size_t> written = BackingWrite(device, &out, sizeof(out));
  EXPECT_EQ(StatusToErrno(written.status()), ENOENT);
}

// What SessionLoop's reads rely on (F1583): a request the server has not read
// leaves /dev/fuse when its caller is killed, so a poll that saw the device
// readable does not promise that the next read finds a message. A fatal signal
// ends the caller's wait in request_wait_answer, which takes a request still
// FR_PENDING off the queue (fs/fuse/dev.c:request_wait_answer and
// fuse_remove_pending_req, Linux v7.3-rc7; inline in request_wait_answer at
// v6.12). A read of the emptied device then fails with EAGAIN on a
// non-blocking open, and on a blocking one sleeps until the next message
// (fs/fuse/dev.c:fuse_dev_do_read, wait_event_interruptible_exclusive).
TEST(FuseDeviceFactsTest, AKilledCallersUnreadRequestLeavesTheDevice) {
  std::string mnt = Path(TestTmp(), "withdrawn_mnt");
  ASSERT_THAT(Mkdir(mnt), IsOk());
  absl::Cleanup remove_mnt = [&] {
    EXPECT_THAT(BackingUnlinkat(DirFd::kCwd, mnt, AT_REMOVEDIR), IsOk());
  };
  ASSERT_OK_AND_ASSIGN(
      FileDescriptor device,
      BackingOpenat(DirFd::kCwd, "/dev/fuse", O_RDWR | O_NONBLOCK));
  std::string data = FuseMountData(device);
  ASSERT_THAT(BackingMount("withdrawn-fact", mnt, "fuse", 0, data.c_str()),
              IsOk());
  absl::Cleanup unmount = [&] { EXPECT_THAT(BackingUmount2(mnt, 0), IsOk()); };

  // The smallest buffer fuse_dev_do_read takes (FUSE_MIN_READ_BUFFER), enough
  // for the max_write the INIT reply grants: 4096, the least the kernel takes
  // (fs/fuse/inode.c:process_init_reply).
  constexpr uint32_t kMaxWrite = 4096;
  absl::FixedArray<char> buffer(FUSE_MIN_READ_BUFFER);
  // The mount queued the INIT (fs/fuse/inode.c:fuse_fill_super,
  // fuse_send_init), and the kernel holds back every other request until it is
  // answered.
  ASSERT_OK_AND_ASSIGN(size_t n,
                       BackingRead(device, buffer.data(), buffer.size()));
  ASSERT_GE(n, sizeof(fuse_in_header) + sizeof(fuse_init_in));
  std::span<const char> bytes(buffer);
  auto init = Load<fuse_in_header>(bytes);
  ASSERT_EQ(init.opcode, FUSE_INIT);
  auto init_in = Load<fuse_init_in>(bytes.subspan(sizeof(init)));
  struct {
    fuse_out_header header;
    fuse_init_out out;
  } reply = {};
  reply.header.len = sizeof(reply);
  reply.header.unique = init.unique;
  reply.out.major = FUSE_KERNEL_VERSION;
  reply.out.minor =
      std::min<uint32_t>(init_in.minor, FUSE_KERNEL_MINOR_VERSION);
  reply.out.max_write = kMaxWrite;
  ASSERT_THAT(BackingWrite(device, &reply, sizeof(reply)),
              IsOkAndHolds(sizeof(reply)));

  // The caller: its stat waits for the server's answer until it is killed.
  ASSERT_OK_AND_ASSIGN(pid_t pid, syscalls::fork());
  if (pid == 0) {
    // The parent sends SIGKILL while stat is blocked waiting for the FUSE
    // server; returning means the request ended before the kill.
    LogIfFailed(syscalls::stat(Path(mnt, "x")), "blocked stat in FUSE child");
    syscalls::_exit(0);
  }
  absl::Cleanup reap = [&] {
    // Runs only if an ASSERT fails before the explicit kill and waitpid below;
    // the child may already have exited, so ESRCH on kill is expected.
    EXPECT_THAT(OkIfErrno(syscalls::kill(pid, SIGKILL), ESRCH), IsOk());
    EXPECT_THAT(syscalls::waitpid(pid, nullptr, 0), IsOk());
  };
  ASSERT_OK_AND_ASSIGN(FileDescriptor caller, syscalls::pidfd_open(pid));
  // The caller's request is queued, or it ended without asking (a failure).
  syscalls::PollEntry fds[] = {{.fd = device, .events = POLLIN},
                               {.fd = caller, .events = POLLIN}};
  ASSERT_THAT(syscalls::poll(fds, absl::InfiniteDuration()), IsOk());
  ASSERT_EQ(fds[1].revents, 0) << "the caller ended without a request";
  ASSERT_EQ(fds[0].revents, POLLIN);

  ASSERT_THAT(syscalls::kill(pid, SIGKILL), IsOk());
  int wait_status = 0;
  ASSERT_THAT(syscalls::waitpid(pid, &wait_status, 0), IsOk());
  std::move(reap).Cancel();
  ASSERT_TRUE(WIFSIGNALED(wait_status)) << DescribeWaitStatus(wait_status);

  EXPECT_THAT(syscalls::poll(device, POLLIN, 0), IsOkAndHolds(0));
  absl::StatusOr<size_t> emptied =
      BackingRead(device, buffer.data(), buffer.size());
  EXPECT_EQ(StatusToErrno(emptied.status()), EAGAIN);
}

// ---------------------------------------------------------------------------
// The requests of a FUSE file without passthrough or a writeback cache
//
// What dcfs's declined path (DirCacheFS::Read, Write and Fsync) relies on, seen
// by a server of the test's own on /dev/fuse, so that dcfs is out of the loop:
// the INIT reply grants no capability, so there is no writeback cache, and the
// OPEN reply no backing id, so there is no passthrough, as on dcfs's declined
// path. At Linux v7.3-rc7:
// - A sync write is a FUSE_WRITE followed by a FUSE_FSYNC before the write
//   returns: fs/fuse/file.c:fuse_cache_write_iter sends the WRITE
//   (fuse_perform_write, or fuse_direct_IO for IOCB_DIRECT), then calls
//   include/linux/fs.h:generic_write_sync, which for a dsync kiocb calls
//   fs/sync.c:vfs_fsync_range and so fs/fuse/file.c:fuse_fsync, with
//   FUSE_FSYNC_FDATASYNC (fuse_fsync_common) unless IOCB_SYNC.
// - Every READ and WRITE carries the file's f_flags at the time of the request
//   (fs/fuse/file.c:fuse_read_args_fill; fuse_send_write through
//   fuse_write_flags, which adds O_DSYNC and O_SYNC for a sync kiocb), so a
//   flag F_SETFL set (fs/fcntl.c:setfl) is in the next request.
// ---------------------------------------------------------------------------

// The one file the recording server serves, in its root.
constexpr std::string_view kRecordedFile = "f";
// The file's node id (the root's is FUSE_ROOT_ID).
constexpr uint64_t kRecordedFileNode = 2;
// A two-level directory tree (/p/d) with a regular child "c", served when
// do_readdirplus is granted so READDIRPLUS can list ".", ".." (pointing to
// non-root node p) and "c", and all three nodes can be forgotten on reclaim.
constexpr std::string_view kRecordedParentName = "p";
constexpr uint64_t kRecordedParentNode = 3;
constexpr std::string_view kRecordedSubdirName = "d";
constexpr uint64_t kRecordedSubdirNode = 4;
constexpr std::string_view kRecordedChildName = "c";
constexpr uint64_t kRecordedChildNode = 5;
// Distinct offsets returned by FUSE_LSEEK when not replying ENOSYS, so a test
// can tell a server reply from generic_file_llseek's all-data-to-size answer.
constexpr uint64_t kRecordedLseekDataOffset = 128;
constexpr uint64_t kRecordedLseekHoleOffset = 256;
// A name of the root the server answers with a negative entry, which the
// kernel keeps (any other name but kRecordedFile is an ENOENT error, which
// it does not: fs/fuse/dir.c:fuse_lookup).
constexpr std::string_view kMissingName = "missing";
// The timeout of every entry and attributes the server replies: dcfs's,
// the longest libfuse sends, its reply for an infinite one
// (lib/fuse_lowlevel.c:calc_timeout_sec and calc_timeout_nsec, libfuse
// 3.18.2; dcfs/dir_cache_fs_internal.h:kKernelCacheTimeout), so the kernel asks
// again for neither a name nor attributes.
constexpr uint64_t kLongestSeconds = std::numeric_limits<uint64_t>::max();
constexpr uint32_t kLongestNanoseconds = 999'999'999;
// chosen: the usual modes of a directory and of a file.
constexpr mode_t kRecordedRootMode = S_IFDIR | 0755;
constexpr mode_t kRecordedFileMode = S_IFREG | 0644;
// The file's size as the server reports it: a page, so that a READ inside it
// reaches the server (fs/fuse/file.c:fuse_direct_IO answers one at or past
// i_size itself).
constexpr uint64_t kRecordedFileSize = kPage;
// The largest WRITE the server takes, and so the size of its request buffer
// (fs/fuse/dev.c:fuse_dev_do_read refuses a buffer smaller than a WRITE's
// headers plus max_write). chosen: 128 KiB, well above the tests' largest
// write, which is 100 bytes.
constexpr uint32_t kMaxWrite = 128 * 1024;
// The xattrs of every object the server serves, each of value
// kServedXattrValue, and its listing of them, NUL-terminated names.
constexpr std::string_view kServedTrustedXattr = "trusted.k";
constexpr std::string_view kServedUserXattr = "user.k";
constexpr std::string_view kServedXattrs("trusted.k\0user.k\0", 17);
constexpr std::string_view kServedXattrValue = "v";
// The xattr a file capability is stored in (include/uapi/linux/xattr.h:
// XATTR_NAME_CAPS).
constexpr std::string_view kCapabilityXattr = "security.capability";
// What the server answers a MKNOD, a CREATE and a TMPFILE. chosen: an errno
// none of the kernel's own checks of a mknod(2) returns (fs/namei.c:vfs_mknod
// and may_create answer EPERM, EACCES or EEXIST), so the caller's errno tells
// which refused it.
constexpr int kMknodAnswer = EXDEV;
// Room enough for the server's xattr value and for its list.
constexpr size_t kXattrBuffer = 64;

// "READ O_DIRECT|O_NOATIME"-style text of a request `opcode_name` and those of
// its `flags` that dcfs's declined path acts on
// (dcfs/dir_cache_fs_data.cc:kOwnFdFlags, and the sync flags); the name alone
// when it has none of them.
std::string RequestRecord(std::string_view opcode_name, uint32_t flags) {
  std::vector<std::string_view> names;
  if ((flags & O_DIRECT) != 0) names.emplace_back("O_DIRECT");
  if ((flags & O_NOATIME) != 0) names.emplace_back("O_NOATIME");
  if ((flags & O_SYNC) == O_SYNC) {
    names.emplace_back("O_SYNC");
  } else if ((flags & O_DSYNC) != 0) {
    names.emplace_back("O_DSYNC");
  }
  if (names.empty()) return std::string(opcode_name);
  return absl::StrCat(opcode_name, " ", absl::StrJoin(names, "|"));
}

// The record of a WRITE: RequestRecord's, and for an appending file its
// offset, the kernel's choice for each write (FuseRequestFactsTest's pin of
// an unappended write).
std::string WriteRecord(const fuse_write_in &in) {
  std::string record = RequestRecord("WRITE", in.flags);
  if ((in.flags & O_APPEND) != 0) absl::StrAppend(&record, " at ", in.offset);
  return record;
}

// What a RecordingFuseServer's INIT reply grants beyond the protocol's
// defaults, and the group of its file. A flag the kernel does not offer is
// recorded as a failure.
struct RecordingGrants {
  // FUSE_HANDLE_KILLPRIV_V2, as dcfs's reply grants it (DirCacheFS::Init),
  // which also gives the superblock SB_NOSEC
  // (fs/fuse/inode.c:process_init_reply (Linux v7.3-rc7)).
  bool handle_killpriv_v2 = false;
  // FUSE_POSIX_ACL, as dcfs's reply grants it: the kernel enforces ACLs, and
  // an ACL's set asks whether setgid goes (fs/fuse/acl.c:fuse_set_acl (Linux
  // v7.3-rc7)).
  bool posix_acl = false;
  // FUSE_SETXATTR_EXT, which dcfs's reply does not grant: a SETXATTR carries
  // the whole fuse_setxattr_in, its setxattr_flags included
  // (fs/fuse/xattr.c:fuse_setxattr (Linux v7.3-rc7)).
  bool setxattr_ext = false;
  // FUSE_EXPORT_SUPPORT, as dcfs's reply grants it: open_by_handle_at sends
  // FUSE_LOOKUP of "." when the inode is not in the cache
  // (fs/fuse/inode.c:fuse_get_dentry).
  bool export_support = false;
  // FUSE_DO_READDIRPLUS: directory reads send FUSE_READDIRPLUS so the server
  // can return entry attributes alongside names.
  bool do_readdirplus = false;
  // When true, LOOKUP replies carry a zero entry timeout so every walk
  // revalidates the dentry (fs/fuse/dir.c:fuse_dentry_revalidate).
  bool zero_entry_timeout = false;
  // The served file's group; its owner is root.
  gid_t file_gid = 0;
  // The root directory's, and its mode.
  gid_t root_gid = 0;
  mode_t root_mode = kRecordedRootMode;
};

// clang's -Wthread-safety-negative reads `!mutex_` in an annotation through
// an operator! that answers the mutex itself, which absl::Mutex lacks (clang's
// thread safety analysis documentation, "Negative capabilities").
[[maybe_unused]] const absl::Mutex &operator!(const absl::Mutex &mutex) {
  // The analysis wants the mutex itself back, not a copy.
  // NOLINTNEXTLINE(bugprone-return-const-ref-from-parameter)
  return mutex;
}

// A FUSE server, on a thread of its own, of a root directory holding one
// regular file, both root's. It records each READ, WRITE and FSYNC with the
// flags the kernel sent (Take), and each xattr request, SETATTR, MKNOD and
// IOCTL with what it names and the uid it carries (TakeChecked), and records
// a request before it replies, so a syscall that waited for a request's reply
// returns after the record is made.
class RecordingFuseServer {
 public:
  // Mounts the server at `mountpoint`, an empty directory, with the FUSE
  // mount options `options` (",default_permissions": none if empty) after
  // the device's, granting `grants` in its INIT reply.
  static absl::StatusOr<std::unique_ptr<RecordingFuseServer>> Mount(
      std::string mountpoint, std::string_view options = "",
      RecordingGrants grants = {}) {
    RETURN_IF_ERROR(Mkdir(mountpoint));
    ASSIGN_OR_RETURN(FileDescriptor device,
                     BackingOpenat(DirFd::kCwd, "/dev/fuse", O_RDWR));
    std::string data = absl::StrCat(FuseMountData(device), options);
    RETURN_IF_ERROR(
        BackingMount("recording-fact", mountpoint, "fuse", 0, data.c_str()));
    ASSIGN_OR_RETURN(FuseReadBuffer buffer,
                     FuseReadBuffer::OfSize(sizeof(fuse_in_header) +
                                            sizeof(fuse_write_in) + kMaxWrite));
    return std::unique_ptr<RecordingFuseServer>(new RecordingFuseServer(
        std::move(mountpoint), std::move(device), std::move(buffer), grants));
  }

  RecordingFuseServer(const RecordingFuseServer &) = delete;
  RecordingFuseServer &operator=(const RecordingFuseServer &) = delete;
  RecordingFuseServer(RecordingFuseServer &&) = delete;
  RecordingFuseServer &operator=(RecordingFuseServer &&) = delete;

  // Unmounts, which aborts the connection (fs/fuse/inode.c:fuse_conn_destroy),
  // so the server's next read of the device fails and its thread ends.
  ~RecordingFuseServer() {
    // The RELEASE of the test's last close is sent without a wait for it. If
    // the server took it while the connection is aborted, its read would fail
    // with ECONNABORTED (fs/fuse/dev.c:fuse_dev_do_read, Linux v6.18.68). It
    // takes its requests in turn, so once this one is answered it has that one.
    EXPECT_THAT(syscalls::statfs(mountpoint_), IsOk());
    EXPECT_THAT(BackingUmount2(mountpoint_, 0), IsOk());
    serving_.join();
    // What the server recorded after the test's last Take(): a failure.
    for (const std::string &record : Take()) ADD_FAILURE() << record;
    EXPECT_THAT(BackingUnlinkat(DirFd::kCwd, mountpoint_, AT_REMOVEDIR),
                IsOk());
  }

  // The path of the served file.
  std::string File() const { return Path(mountpoint_, kRecordedFile); }

  // The mountpoint directory.
  const std::string &Mountpoint() const { return mountpoint_; }

  // Overrides the nodeid returned for FUSE_LOOKUP of "." (0: header.nodeid).
  void SetDotReplyNodeid(uint64_t nodeid)
      ABSL_EXCLUSIVE_LOCKS_REQUIRED(!mutex_) {
    absl::MutexLock lock(mutex_);
    dot_reply_nodeid_ = nodeid;
  }

  // The path of `name` in the served root.
  std::string InRoot(std::string_view name) const {
    return Path(mountpoint_, name);
  }

  // The notification dcfs drops the served file's attributes with
  // (SessionLoop::DropAttributes): a negative offset, so no page goes.
  absl::Status DropAttributes() const {
    struct {
      fuse_out_header header;
      fuse_notify_inval_inode_out out;
    } message = {};
    message.header.len = sizeof(message);
    message.header.error = FUSE_NOTIFY_INVAL_INODE;
    message.out.ino = kRecordedFileNode;
    message.out.off = -1;
    return BackingWrite(device_, &message, sizeof(message)).status();
  }

  // The records made since the last call, in order.
  std::vector<std::string> Take() ABSL_EXCLUSIVE_LOCKS_REQUIRED(!mutex_) {
    absl::MutexLock lock(mutex_);
    return std::exchange(records_, {});
  }

  // From now on the served file carries FileCapability() as its
  // security.capability, until a REMOVEXATTR of it.
  void GiveCapability() ABSL_EXCLUSIVE_LOCKS_REQUIRED(!mutex_) {
    absl::MutexLock lock(mutex_);
    capability_ = true;
  }

  // The records of TakeChecked's kinds of request, made since the last call,
  // in order, that contain `part`: "SETXATTR trusted.k by 0", "SETATTR uid
  // 1000 by 0", "MKNOD name 1:3 by 0", "IOCTL FS_IOC_SETFLAGS by 0" (the uid
  // last). They are not a failure when left untaken: the kernel sends some on
  // its own, a GETXATTR of security.capability before a write or a chown
  // (security/commoncap.c:cap_inode_need_killpriv), which a test filters out
  // with `part`.
  std::vector<std::string> TakeChecked(std::string_view part)
      ABSL_EXCLUSIVE_LOCKS_REQUIRED(!mutex_) {
    absl::MutexLock lock(mutex_);
    std::vector<std::string> taken;
    for (std::string &record : std::exchange(checked_, {})) {
      if (absl::StrContains(record, part)) taken.push_back(std::move(record));
    }
    return taken;
  }

  // The LOOKUPs ("LOOKUP f"), GETATTRs ("GETATTR 1", of a node id) and OPENs
  // ("OPEN") made since the last call, in order: what a walk, stat or open
  // asked. Not a failure when left untaken: every test's walks make some.
  std::vector<std::string> TakeWalks() ABSL_EXCLUSIVE_LOCKS_REQUIRED(!mutex_) {
    absl::MutexLock lock(mutex_);
    return std::exchange(walks_, {});
  }

  // Replies to the next FUSE_OPEN requests with these errnos in order (0 for
  // success); further FUSE_OPEN requests succeed.
  void SetNextOpenErrors(std::vector<int> errors)
      ABSL_EXCLUSIVE_LOCKS_REQUIRED(!mutex_) {
    absl::MutexLock lock(mutex_);
    open_errors_.assign(errors.begin(), errors.end());
  }

  // Controls whether FUSE_LSEEK replies ENOSYS (default true) or returns
  // kRecordedLseekDataOffset / kRecordedLseekHoleOffset.
  void SetLseekEnosys(bool enosys) ABSL_EXCLUSIVE_LOCKS_REQUIRED(!mutex_) {
    absl::MutexLock lock(mutex_);
    lseek_enosys_ = enosys;
  }

  // Overrides the reply to FUSE_IOCTL (other than FS_IOC_SHUTDOWN): returns
  // `result` and `out` bytes verbatim when set.
  struct IoctlOverride {
    int32_t result = 0;
    std::string out;
  };
  void SetIoctlReply(std::optional<IoctlOverride> reply)
      ABSL_EXCLUSIVE_LOCKS_REQUIRED(!mutex_) {
    absl::MutexLock lock(mutex_);
    ioctl_reply_ = std::move(reply);
  }

  // Total nlookup forgotten for `nodeid` across FUSE_FORGET and
  // FUSE_BATCH_FORGET so far.
  uint64_t ForgetCount(uint64_t nodeid) ABSL_EXCLUSIVE_LOCKS_REQUIRED(!mutex_) {
    absl::MutexLock lock(mutex_);
    uint64_t total = 0;
    for (const auto &[id, nlookup] : forgets_) {
      if (id == nodeid) total += nlookup;
    }
    return total;
  }

 private:
  RecordingFuseServer(std::string mountpoint, FileDescriptor device,
                      FuseReadBuffer buffer, RecordingGrants grants)
      : mountpoint_(std::move(mountpoint)),
        device_(std::move(device)),
        buffer_(std::move(buffer)),
        grants_(grants),
        serving_([this] { Serve(); }) {}

  void Record(std::string record) ABSL_EXCLUSIVE_LOCKS_REQUIRED(!mutex_) {
    absl::MutexLock lock(mutex_);
    records_.push_back(std::move(record));
  }

  bool HasCapability() ABSL_EXCLUSIVE_LOCKS_REQUIRED(!mutex_) {
    absl::MutexLock lock(mutex_);
    return capability_;
  }

  uint64_t DotReplyNodeid() ABSL_EXCLUSIVE_LOCKS_REQUIRED(!mutex_) {
    absl::MutexLock lock(mutex_);
    return dot_reply_nodeid_;
  }

  int NextOpenError() ABSL_EXCLUSIVE_LOCKS_REQUIRED(!mutex_) {
    absl::MutexLock lock(mutex_);
    if (open_errors_.empty()) return 0;
    int error = open_errors_.front();
    open_errors_.pop_front();
    return error;
  }

  bool LseekEnosys() ABSL_EXCLUSIVE_LOCKS_REQUIRED(!mutex_) {
    absl::MutexLock lock(mutex_);
    return lseek_enosys_;
  }

  std::optional<IoctlOverride> IoctlReply()
      ABSL_EXCLUSIVE_LOCKS_REQUIRED(!mutex_) {
    absl::MutexLock lock(mutex_);
    return ioctl_reply_;
  }

  void RecordForget(uint64_t nodeid, uint64_t nlookup)
      ABSL_EXCLUSIVE_LOCKS_REQUIRED(!mutex_) {
    absl::MutexLock lock(mutex_);
    forgets_.emplace_back(nodeid, nlookup);
  }

  void RecordWalk(std::string record) ABSL_EXCLUSIVE_LOCKS_REQUIRED(!mutex_) {
    absl::MutexLock lock(mutex_);
    walks_.push_back(std::move(record));
  }

  // Records `what` of the request `header` for TakeChecked, with its uid.
  void RecordChecked(const fuse_in_header &header, std::string_view what)
      ABSL_EXCLUSIVE_LOCKS_REQUIRED(!mutex_) {
    absl::MutexLock lock(mutex_);
    checked_.push_back(absl::StrCat(what, " by ", header.uid));
  }

  // "SETATTR uid 1000 gid 1000 size 4 kill_suidgid": the owner, group and
  // size `in` sets, if it does, and `kill_suidgid` when the kernel asks the
  // set-id bits to go with them (FATTR_KILL_SUIDGID).
  static std::string SetattrRecord(const fuse_setattr_in &in) {
    std::string what = "SETATTR";
    if ((in.valid & FATTR_UID) != 0) absl::StrAppend(&what, " uid ", in.uid);
    if ((in.valid & FATTR_GID) != 0) absl::StrAppend(&what, " gid ", in.gid);
    if ((in.valid & FATTR_SIZE) != 0) absl::StrAppend(&what, " size ", in.size);
    if ((in.valid & FATTR_KILL_SUIDGID) != 0) {
      absl::StrAppend(&what, " kill_suidgid");
    }
    return what;
  }

  // Grants `flag` (named `name`) in `out` where `wanted`, recording a
  // failure if the kernel's INIT `in` does not offer it.
  void Grant(const fuse_init_in &in, bool wanted, uint32_t flag,
             std::string_view name, fuse_init_out &out)
      ABSL_EXCLUSIVE_LOCKS_REQUIRED(!mutex_) {
    if (!wanted) return;
    if ((in.flags & flag) == 0) {
      Record(absl::StrCat("the kernel offers no ", name));
    }
    out.flags |= flag;
  }

  // "SETXATTR user.k": the name a SETXATTR sets, and where the INIT reply
  // granted FUSE_SETXATTR_EXT, its setxattr_flags ("SETXATTR
  // system.posix_acl_access setxattr_flags 1"). Without the grant the
  // request carries the old, shorter fuse_setxattr_in, which has no room
  // for them (FUSE_COMPAT_SETXATTR_IN_SIZE, fs/fuse/xattr.c:fuse_setxattr
  // (Linux v7.3-rc7)): its body is that, the name and its NUL, and the value,
  // or the record says how long it was.
  std::string SetxattrRecord(std::span<const char> body) const {
    auto in = BodyAs<fuse_setxattr_in>(body);
    size_t header_size =
        grants_.setxattr_ext ? sizeof(in) : FUSE_COMPAT_SETXATTR_IN_SIZE;
    std::string_view name =
        NameAt(body.subspan(std::min(body.size(), header_size)));
    std::string what = absl::StrCat("SETXATTR ", name);
    if (grants_.setxattr_ext) {
      absl::StrAppend(&what, " setxattr_flags ", in.setxattr_flags);
    } else if (body.size() != header_size + name.size() + 1 + in.size) {
      absl::StrAppend(&what, " of ", body.size(), " bytes");
    }
    return what;
  }

  // "IOCTL FS_IOC_SETFLAGS": the two ioctls the tests expect by name, any
  // other by its number, which a kernel that sends another then shows.
  static std::string IoctlRecord(uint32_t cmd) {
    if (cmd == FS_IOC_FSGETXATTR) return "IOCTL FS_IOC_FSGETXATTR";
    if (cmd == FS_IOC_SETFLAGS) return "IOCTL FS_IOC_SETFLAGS";
    if (cmd == FITRIM) return "IOCTL FITRIM";
    if (cmd == FS_IOC_SETFSLABEL) return "IOCTL FS_IOC_SETFSLABEL";
    return absl::StrFormat("IOCTL %#x", cmd);
  }

  // "IOCTL FS_IOC_SHUTDOWN in 0 out 4 flag 2": the sizes the request frames
  // and the flag read at its `arg` from the caller's memory, with
  // process_vm_readv(2) of the calling thread (header.pid), or the errno of
  // that read. The server runs as root with every capability, as dcfs does.
  static std::string ShutdownRecord(const fuse_in_header &header,
                                    const fuse_ioctl_in &in) {
    std::string flag;
    std::array<char, sizeof(uint32_t)> raw = {};
    absl::StatusOr<size_t> n = syscalls::process_vm_readv(
        static_cast<pid_t>(header.pid), std::span<char>(raw), in.arg);
    auto value = std::bit_cast<uint32_t>(raw);
    if (!n.ok()) {
      flag = ErrnoToErrorName(StatusToErrno(n.status()));
    } else if (*n != sizeof(value)) {
      flag = absl::StrCat("short read of ", *n);
    } else {
      flag = absl::StrCat(value);
    }
    return absl::StrCat("IOCTL FS_IOC_SHUTDOWN in ", in.in_size, " out ",
                        in.out_size, " flag ", flag);
  }

  // An IOCTL: FS_IOC_SHUTDOWN is recorded by ShutdownRecord and answered
  // with success and no bytes, so nothing is copied to the caller
  // (fs/fuse/ioctl.c:fuse_do_ioctl copies what the reply carries); any other
  // is recorded by IoctlRecord and answered with success and out_size zero
  // bytes for what the caller reads (no attribute set, for
  // FS_IOC_FSGETXATTR): fs/fuse/ioctl.c:fuse_priv_ioctl takes a reply of
  // exactly that size.
  void AnswerIoctl(const fuse_in_header &header, std::span<const char> body)
      ABSL_EXCLUSIVE_LOCKS_REQUIRED(!mutex_) {
    auto in = BodyAs<fuse_ioctl_in>(body);
    fuse_ioctl_out out = {};
    if (in.cmd == kFsIocShutdown) {
      RecordChecked(header, ShutdownRecord(header, in));
      Reply(header, &out, sizeof(out));
      return;
    }
    RecordChecked(header, IoctlRecord(in.cmd));
    if (std::optional<IoctlOverride> custom = IoctlReply();
        custom.has_value()) {
      out.result = custom->result;
      std::string bytes(reinterpret_cast<const char *>(&out), sizeof(out));
      bytes.append(custom->out);
      Reply(header, bytes.data(), bytes.size());
      return;
    }
    std::string bytes(reinterpret_cast<const char *>(&out), sizeof(out));
    bytes.append(in.out_size, '\0');
    Reply(header, bytes.data(), bytes.size());
  }

  // A GETXATTR: kServedXattrValue for either served name, FileCapability()
  // for security.capability while the file carries it (GiveCapability),
  // else ENODATA.
  void AnswerGetxattr(const fuse_in_header &header, std::span<const char> body)
      ABSL_EXCLUSIVE_LOCKS_REQUIRED(!mutex_) {
    auto in = BodyAs<fuse_getxattr_in>(body);
    std::string_view name =
        NameAt(body.subspan(std::min(body.size(), sizeof(in))));
    RecordChecked(header, absl::StrCat("GETXATTR ", name));
    if (name == kCapabilityXattr && HasCapability()) {
      vfs_cap_data capability = FileCapability();
      ReplySized(header, in.size,
                 std::string_view(reinterpret_cast<const char *>(&capability),
                                  sizeof(capability)));
      return;
    }
    if (name != kServedTrustedXattr && name != kServedUserXattr) {
      ReplyError(header, ENODATA);
      return;
    }
    ReplySized(header, in.size, kServedXattrValue);
  }

  // The NUL-terminated name at the start of `body`.
  static std::string_view NameAt(std::span<const char> body) {
    std::string_view name(body.data(), body.size());
    return name.substr(0, name.find('\0'));
  }

  // Serves until the device is gone (ENODEV once the connection is aborted).
  void Serve() ABSL_EXCLUSIVE_LOCKS_REQUIRED(!mutex_) {
    while (true) {
      absl::StatusOr<std::span<const char>> message = buffer_.Read(device_);
      if (!message.ok()) {
        if (StatusToErrno(message.status()) != ENODEV) {
          Record(absl::StrCat("read of the device failed: ", message.status()));
        }
        return;
      }
      if (message->size() < sizeof(fuse_in_header)) {
        Record(absl::StrCat("a request of ", message->size(), " bytes"));
        return;
      }
      Answer(Load<fuse_in_header>(*message),
             message->subspan(sizeof(fuse_in_header)));
    }
  }

  // The request body `body` read as a `T` (zeroed past its end).
  template <typename T>
  static T BodyAs(std::span<const char> body) {
    std::array<char, sizeof(T)> raw = {};
    std::ranges::copy(body.first(std::min(sizeof(T), body.size())),
                      raw.begin());
    return std::bit_cast<T>(raw);
  }

  fuse_attr AttrOf(uint64_t node) const {
    fuse_attr attr = {};
    attr.ino = node;
    attr.nlink = 1;
    attr.blksize = kPage;
    if (node == FUSE_ROOT_ID) {
      attr.mode = grants_.root_mode;
      attr.gid = grants_.root_gid;
    } else if (node == kRecordedParentNode || node == kRecordedSubdirNode) {
      attr.mode = kRecordedRootMode;
    } else {
      attr.mode = kRecordedFileMode;
      attr.gid = grants_.file_gid;
      attr.size = kRecordedFileSize;
    }
    return attr;
  }

  void ReplyEntry(const fuse_in_header &header, uint64_t nodeid)
      ABSL_EXCLUSIVE_LOCKS_REQUIRED(!mutex_) {
    fuse_entry_out out = {};
    out.nodeid = nodeid;
    out.generation = 1;
    out.entry_valid = kLongestSeconds;
    out.entry_valid_nsec = kLongestNanoseconds;
    if (grants_.zero_entry_timeout) {
      out.entry_valid = 0;
      out.entry_valid_nsec = 0;
    }
    out.attr_valid = kLongestSeconds;
    out.attr_valid_nsec = kLongestNanoseconds;
    out.attr = AttrOf(nodeid);
    Reply(header, &out, sizeof(out));
  }

  void AppendDirentPlus(std::string &out, std::string_view name,
                        uint64_t nodeid, uint64_t off) const {
    fuse_direntplus entry = {};
    entry.entry_out.nodeid = nodeid;
    entry.entry_out.generation = 1;
    entry.entry_out.entry_valid = kLongestSeconds;
    entry.entry_out.entry_valid_nsec = kLongestNanoseconds;
    entry.entry_out.attr_valid = kLongestSeconds;
    entry.entry_out.attr_valid_nsec = kLongestNanoseconds;
    entry.entry_out.attr = AttrOf(nodeid);
    entry.dirent.ino = nodeid;
    entry.dirent.off = off;
    entry.dirent.namelen = static_cast<uint32_t>(name.size());
    entry.dirent.type = S_ISDIR(entry.entry_out.attr.mode) ? DT_DIR : DT_REG;
    out.append(reinterpret_cast<const char *>(&entry),
               FUSE_NAME_OFFSET_DIRENTPLUS);
    out.append(name);
    size_t aligned = FUSE_DIRENT_ALIGN(out.size());
    out.append(aligned - out.size(), '\0');
  }

  void AnswerReaddirplus(const fuse_in_header &header,
                         std::span<const char> body)
      ABSL_EXCLUSIVE_LOCKS_REQUIRED(!mutex_) {
    constexpr uint64_t kDotOffset = 1;
    constexpr uint64_t kDotDotOffset = 2;
    constexpr uint64_t kChildOffset = 3;
    auto in = BodyAs<fuse_read_in>(body);
    RecordWalk(absl::StrCat("READDIRPLUS ", header.nodeid, " at ", in.offset));
    if (header.nodeid != kRecordedSubdirNode || in.offset >= kChildOffset) {
      Reply(header, nullptr, 0);
      return;
    }
    std::string out;
    if (in.offset < kDotOffset) {
      AppendDirentPlus(out, ".", kRecordedSubdirNode, kDotOffset);
    }
    if (in.offset < kDotDotOffset) {
      AppendDirentPlus(out, "..", kRecordedParentNode, kDotDotOffset);
    }
    if (in.offset < kChildOffset) {
      AppendDirentPlus(out, kRecordedChildName, kRecordedChildNode,
                       kChildOffset);
    }
    Reply(header, out.data(), out.size());
  }

  void AnswerLseek(const fuse_in_header &header, std::span<const char> body)
      ABSL_EXCLUSIVE_LOCKS_REQUIRED(!mutex_) {
    auto in = BodyAs<fuse_lseek_in>(body);
    RecordChecked(header, absl::StrCat("LSEEK ", in.whence, " at ", in.offset));
    if (LseekEnosys()) {
      ReplyError(header, ENOSYS);
      return;
    }
    fuse_lseek_out out = {};
    out.offset = in.whence == kSeekHole ? kRecordedLseekHoleOffset
                                        : kRecordedLseekDataOffset;
    Reply(header, &out, sizeof(out));
  }

  void AnswerBatchForget(std::span<const char> body)
      ABSL_EXCLUSIVE_LOCKS_REQUIRED(!mutex_) {
    auto in = BodyAs<fuse_batch_forget_in>(body);
    std::span<const char> items =
        body.subspan(std::min(body.size(), sizeof(in)));
    for (uint32_t i = 0;
         i < in.count && items.size() >= sizeof(fuse_forget_one); ++i) {
      auto one = BodyAs<fuse_forget_one>(items);
      RecordForget(one.nodeid, one.nlookup);
      items = items.subspan(sizeof(fuse_forget_one));
    }
  }

  void AnswerLookup(const fuse_in_header &header, std::span<const char> body)
      ABSL_EXCLUSIVE_LOCKS_REQUIRED(!mutex_) {
    std::string_view name = NameAt(body);
    RecordWalk(absl::StrCat("LOOKUP ", name));
    if (grants_.export_support && name == ".") {
      uint64_t reply_nodeid = DotReplyNodeid();
      ReplyEntry(header, reply_nodeid == 0 ? header.nodeid : reply_nodeid);
      return;
    }
    if (header.nodeid == FUSE_ROOT_ID && name == kMissingName) {
      fuse_entry_out out = {};
      out.entry_valid = kLongestSeconds;
      out.entry_valid_nsec = kLongestNanoseconds;
      Reply(header, &out, sizeof(out));  // a negative entry: nodeid 0
      return;
    }
    if (grants_.do_readdirplus && header.nodeid == FUSE_ROOT_ID &&
        name == kRecordedParentName) {
      ReplyEntry(header, kRecordedParentNode);
      return;
    }
    if (grants_.do_readdirplus && header.nodeid == kRecordedParentNode &&
        name == kRecordedSubdirName) {
      ReplyEntry(header, kRecordedSubdirNode);
      return;
    }
    if (header.nodeid != FUSE_ROOT_ID || name != kRecordedFile) {
      ReplyError(header, ENOENT);
      return;
    }
    ReplyEntry(header, kRecordedFileNode);
  }

  void Answer(const fuse_in_header &header, std::span<const char> body)
      ABSL_EXCLUSIVE_LOCKS_REQUIRED(!mutex_) {
    switch (header.opcode) {
      case FUSE_INIT: {
        auto in = BodyAs<fuse_init_in>(body);
        fuse_init_out out = {};
        out.major = FUSE_KERNEL_VERSION;
        out.minor = std::min<uint32_t>(in.minor, FUSE_KERNEL_MINOR_VERSION);
        out.max_readahead = in.max_readahead;
        out.max_write = kMaxWrite;
        out.time_gran = 1;
        Grant(in, grants_.handle_killpriv_v2, FUSE_HANDLE_KILLPRIV_V2,
              "FUSE_HANDLE_KILLPRIV_V2", out);
        Grant(in, grants_.posix_acl, FUSE_POSIX_ACL, "FUSE_POSIX_ACL", out);
        Grant(in, grants_.setxattr_ext, FUSE_SETXATTR_EXT, "FUSE_SETXATTR_EXT",
              out);
        Grant(in, grants_.export_support, FUSE_EXPORT_SUPPORT,
              "FUSE_EXPORT_SUPPORT", out);
        Grant(in, grants_.do_readdirplus, FUSE_DO_READDIRPLUS,
              "FUSE_DO_READDIRPLUS", out);
        Reply(header, &out, sizeof(out));
        return;
      }
      case FUSE_LOOKUP:
        AnswerLookup(header, body);
        return;
      case FUSE_SETATTR:
        RecordChecked(header, SetattrRecord(BodyAs<fuse_setattr_in>(body)));
        [[fallthrough]];
      case FUSE_GETATTR: {
        if (header.opcode == FUSE_GETATTR) {
          RecordWalk(absl::StrCat("GETATTR ", header.nodeid));
        }
        fuse_attr_out out = {};
        out.attr_valid = kLongestSeconds;
        out.attr_valid_nsec = kLongestNanoseconds;
        out.attr = AttrOf(header.nodeid);
        Reply(header, &out, sizeof(out));
        return;
      }
      case FUSE_GETXATTR:
        AnswerGetxattr(header, body);
        return;
      case FUSE_LISTXATTR: {
        auto in = BodyAs<fuse_getxattr_in>(body);
        RecordChecked(header, "LISTXATTR");
        ReplySized(header, in.size, kServedXattrs);
        return;
      }
      case FUSE_SETXATTR:
        RecordChecked(header, SetxattrRecord(body));
        Reply(header, nullptr, 0);
        return;
      case FUSE_REMOVEXATTR:
        RecordChecked(header, absl::StrCat("REMOVEXATTR ", NameAt(body)));
        if (NameAt(body) == kCapabilityXattr) {
          absl::MutexLock lock(mutex_);
          capability_ = false;
        }
        Reply(header, nullptr, 0);
        return;
      case FUSE_FALLOCATE:
        RecordChecked(header, "FALLOCATE");
        Reply(header, nullptr, 0);
        return;
      case FUSE_COPY_FILE_RANGE: {
        auto in = BodyAs<fuse_copy_file_range_in>(body);
        RecordChecked(header, "COPY_FILE_RANGE");
        fuse_write_out out = {};
        out.size = static_cast<uint32_t>(in.len);
        Reply(header, &out, sizeof(out));
        return;
      }
      case FUSE_MKNOD: {
        auto in = BodyAs<fuse_mknod_in>(body);
        RecordChecked(header,
                      absl::StrFormat("MKNOD %s %u:%u",
                                      NameAt(body.subspan(std::min(
                                          body.size(), sizeof(fuse_mknod_in)))),
                                      major(in.rdev), minor(in.rdev)));
        RecordChecked(header, absl::StrFormat("makes %o", in.mode));
        ReplyError(header, kMknodAnswer);
        return;
      }
      case FUSE_CREATE:
      case FUSE_TMPFILE:
        RecordChecked(
            header,
            absl::StrFormat("makes %o", BodyAs<fuse_create_in>(body).mode));
        ReplyError(header, kMknodAnswer);
        return;
      case FUSE_IOCTL:
        AnswerIoctl(header, body);
        return;
      case FUSE_OPEN: {
        RecordWalk("OPEN");
        if (int error = NextOpenError(); error != 0) {
          ReplyError(header, error);
          return;
        }
        fuse_open_out out = {};
        out.fh = 1;
        Reply(header, &out, sizeof(out));
        return;
      }
      case FUSE_READ: {
        auto in = BodyAs<fuse_read_in>(body);
        Record(RequestRecord("READ", in.flags));
        uint64_t end =
            std::min<uint64_t>(in.offset + in.size, kRecordedFileSize);
        std::string data(end > in.offset ? end - in.offset : 0, 'r');
        Reply(header, data.data(), data.size());
        return;
      }
      case FUSE_WRITE: {
        auto in = BodyAs<fuse_write_in>(body);
        Record(WriteRecord(in));
        fuse_write_out out = {};
        out.size = in.size;
        Reply(header, &out, sizeof(out));
        return;
      }
      case FUSE_FSYNC: {
        auto in = BodyAs<fuse_fsync_in>(body);
        Record((in.fsync_flags & FUSE_FSYNC_FDATASYNC) != 0 ? "FSYNC fdatasync"
                                                            : "FSYNC fsync");
        Reply(header, nullptr, 0);
        return;
      }
      case FUSE_OPENDIR: {
        fuse_open_out out = {};
        out.fh = 1;
        Reply(header, &out, sizeof(out));
        return;
      }
      case FUSE_READDIRPLUS:
        AnswerReaddirplus(header, body);
        return;
      case FUSE_LSEEK:
        AnswerLseek(header, body);
        return;
      case FUSE_FLUSH:
      case FUSE_RELEASE:
      case FUSE_RELEASEDIR:
        Reply(header, nullptr, 0);
        return;
      case FUSE_STATFS: {
        fuse_statfs_out out = {};
        Reply(header, &out, sizeof(out));
        return;
      }
      // No reply is read for these (fs/fuse/dev.c:fuse_dev_do_write).
      case FUSE_FORGET:
        RecordForget(header.nodeid, BodyAs<fuse_forget_in>(body).nlookup);
        return;
      case FUSE_BATCH_FORGET:
        AnswerBatchForget(body);
        return;
      case FUSE_INTERRUPT:
        return;
      default:
        ReplyError(header, ENOSYS);
        return;
    }
  }

  void Reply(const fuse_in_header &header, const void *out, size_t size)
      ABSL_EXCLUSIVE_LOCKS_REQUIRED(!mutex_) {
    fuse_out_header reply = {};
    reply.len = static_cast<uint32_t>(sizeof(reply) + size);
    reply.unique = header.unique;
    std::string bytes(reinterpret_cast<const char *>(&reply), sizeof(reply));
    bytes.append(static_cast<const char *>(out), size);
    WriteReply(header, bytes);
  }

  // The reply to a GETXATTR or LISTXATTR whose caller's buffer is `size`
  // bytes, of `value`: its size if `size` is 0 (the caller asks how much),
  // ERANGE if it is too small, else `value` (fs/fuse/xattr.c:fuse_getxattr
  // and fuse_listxattr).
  void ReplySized(const fuse_in_header &header, uint32_t size,
                  std::string_view value)
      ABSL_EXCLUSIVE_LOCKS_REQUIRED(!mutex_) {
    if (size == 0) {
      fuse_getxattr_out out = {};
      out.size = static_cast<uint32_t>(value.size());
      Reply(header, &out, sizeof(out));
    } else if (size < value.size()) {
      ReplyError(header, ERANGE);
    } else {
      Reply(header, value.data(), value.size());
    }
  }

  void ReplyError(const fuse_in_header &header, int error)
      ABSL_EXCLUSIVE_LOCKS_REQUIRED(!mutex_) {
    fuse_out_header reply = {};
    reply.len = sizeof(reply);
    reply.error = -error;
    reply.unique = header.unique;
    WriteReply(header, std::string(reinterpret_cast<const char *>(&reply),
                                   sizeof(reply)));
  }

  void WriteReply(const fuse_in_header &header, const std::string &bytes)
      ABSL_EXCLUSIVE_LOCKS_REQUIRED(!mutex_) {
    absl::StatusOr<size_t> written =
        BackingWrite(device_, bytes.data(), bytes.size());
    // ENOENT: the request was interrupted or aborted meanwhile.
    if (!written.ok() && StatusToErrno(written.status()) != ENOENT) {
      Record(absl::StrCat("reply to opcode ", header.opcode,
                          " failed: ", written.status()));
    }
  }

  const std::string mountpoint_;
  const FileDescriptor device_;
  FuseReadBuffer buffer_;  // the serving thread's
  const RecordingGrants grants_;
  absl::Mutex mutex_;
  std::vector<std::string> records_ ABSL_GUARDED_BY(mutex_);
  std::vector<std::string> checked_ ABSL_GUARDED_BY(mutex_);
  std::vector<std::string> walks_ ABSL_GUARDED_BY(mutex_);
  bool capability_ ABSL_GUARDED_BY(mutex_) = false;
  uint64_t dot_reply_nodeid_ ABSL_GUARDED_BY(mutex_) = 0;
  std::deque<int> open_errors_ ABSL_GUARDED_BY(mutex_);
  bool lseek_enosys_ ABSL_GUARDED_BY(mutex_) = true;
  std::optional<IoctlOverride> ioctl_reply_ ABSL_GUARDED_BY(mutex_);
  std::vector<std::pair<uint64_t, uint64_t>> forgets_ ABSL_GUARDED_BY(mutex_);
  // Last, so that it starts once the members it uses are made.
  std::thread serving_;
};

// Writes one byte at 0 of the server's file, opened with `open_flags`, by
// pwritev2(2) with `rwf_flags`, and returns the records made by the time the
// write returned (the descriptor still open, so no FLUSH or RELEASE yet), or
// the open's or the write's error as the one record.
std::vector<std::string> WriteOneByte(RecordingFuseServer &server,
                                      int open_flags, int rwf_flags) {
  absl::StatusOr<FileDescriptor> fd =
      syscalls::open(server.File(), O_WRONLY | open_flags);
  if (!fd.ok()) return {absl::StrCat("open: ", fd.status())};
  char byte = 'w';
  struct iovec iov = {.iov_base = &byte, .iov_len = 1};
  absl::StatusOr<size_t> written =
      BackingPwritev2(*fd, std::span(&iov, 1), 0, rwf_flags);
  if (!written.ok()) return {absl::StrCat("pwritev2: ", written.status())};
  return server.Take();
}

TEST(FuseRequestFactsTest, ASyncWriteIsFollowedByAnFsyncBeforeItReturns) {
  ASSERT_OK_AND_ASSIGN(
      std::unique_ptr<RecordingFuseServer> server,
      RecordingFuseServer::Mount(Path(TestTmp(), "recording_sync")));
  // The control: a plain write is a WRITE alone.
  EXPECT_THAT(WriteOneByte(*server, 0, 0), ElementsAre("WRITE"));
  EXPECT_THAT(WriteOneByte(*server, O_DSYNC, 0),
              ElementsAre("WRITE O_DSYNC", "FSYNC fdatasync"));
  EXPECT_THAT(WriteOneByte(*server, O_SYNC, 0),
              ElementsAre("WRITE O_SYNC", "FSYNC fsync"));
  EXPECT_THAT(WriteOneByte(*server, 0, RWF_DSYNC),
              ElementsAre("WRITE O_DSYNC", "FSYNC fdatasync"));
  EXPECT_THAT(WriteOneByte(*server, 0, RWF_SYNC),
              ElementsAre("WRITE O_SYNC", "FSYNC fsync"));
}

// A write of an O_APPEND file arrives with the offset the kernel chose and the
// file's flags: the file's size for a plain write (fs/fuse/file.c:
// fuse_cache_write_iter, whose generic_write_checks sets an IOCB_APPEND
// write's position to i_size), the caller's own for one that
// RWF_NOAPPEND unappended (include/linux/fs.h:kiocb_set_rw_flags clears
// IOCB_APPEND). The request does not say which it is, so dcfs writes at the
// offset it is sent (F3065); the WRITE of a file that is not O_APPEND has no
// " at" in its record.
TEST(FuseRequestFactsTest, AnUnappendedWriteOfAnAppendingFileCarriesItsOffset) {
  ASSERT_OK_AND_ASSIGN(
      std::unique_ptr<RecordingFuseServer> server,
      RecordingFuseServer::Mount(Path(TestTmp(), "recording_noappend")));
  ASSERT_OK_AND_ASSIGN(FileDescriptor fd,
                       syscalls::open(server->File(), O_WRONLY | O_APPEND));
  char byte = 'w';
  struct iovec iov = {.iov_base = &byte, .iov_len = 1};
  // chosen: inside the file, and not its end.
  constexpr off_t kInside = 7;
  EXPECT_THAT(BackingWrite(fd, &byte, 1), IsOkAndHolds(1u));
  EXPECT_THAT(server->Take(),
              ElementsAre(absl::StrCat("WRITE at ", kRecordedFileSize)));
  EXPECT_THAT(BackingPwritev2(fd, std::span(&iov, 1), kInside, RWF_NOAPPEND),
              IsOkAndHolds(1u));
  EXPECT_THAT(server->Take(), ElementsAre(absl::StrCat("WRITE at ", kInside)));
}

TEST(FuseRequestFactsTest, AReadOrWriteCarriesTheFlagsTheFileHasThen) {
  ASSERT_OK_AND_ASSIGN(
      std::unique_ptr<RecordingFuseServer> server,
      RecordingFuseServer::Mount(Path(TestTmp(), "recording_setfl")));
  ASSERT_OK_AND_ASSIGN(FileDescriptor fd,
                       syscalls::open(server->File(), O_RDWR));
  // chosen: any length inside the file; FUSE's direct I/O asks no alignment
  // (fs/fuse/file.c:fuse_direct_IO).
  constexpr size_t kBytes = 100;
  std::array<char, kBytes> buf = {};
  // A buffered write is written through as it is made (fs/fuse/file.c:
  // fuse_perform_write); a buffered read could be served from the page cache,
  // so the reads below are direct.
  EXPECT_THAT(BackingPwrite(fd, buf.data(), kBytes, 0), IsOkAndHolds(kBytes));
  EXPECT_THAT(server->Take(), ElementsAre("WRITE"));

  ASSERT_OK_AND_ASSIGN(int flags, syscalls::fcntl<F_GETFL>(fd));
  ASSERT_THAT(syscalls::fcntl<F_SETFL>(fd, flags | O_DIRECT), IsOk());
  EXPECT_THAT(BackingPread(fd, buf.data(), kBytes, 0), IsOkAndHolds(kBytes));
  EXPECT_THAT(BackingPwrite(fd, buf.data(), kBytes, 0), IsOkAndHolds(kBytes));
  EXPECT_THAT(server->Take(), ElementsAre("READ O_DIRECT", "WRITE O_DIRECT"));

  ASSERT_THAT(syscalls::fcntl<F_SETFL>(fd, flags | O_DIRECT | O_NOATIME),
              IsOk());
  EXPECT_THAT(BackingPread(fd, buf.data(), kBytes, 0), IsOkAndHolds(kBytes));
  EXPECT_THAT(server->Take(), ElementsAre("READ O_DIRECT|O_NOATIME"));

  ASSERT_THAT(syscalls::fcntl<F_SETFL>(fd, flags), IsOk());
  EXPECT_THAT(BackingPwrite(fd, buf.data(), kBytes, 0), IsOkAndHolds(kBytes));
  EXPECT_THAT(server->Take(), ElementsAre("WRITE"));
}

// ---------------------------------------------------------------------------
// A file capability goes through the mount first
//
// A fallocate, a copy_file_range into a file and a truncate of one that
// carries security.capability take it away through the mount, with a
// REMOVEXATTR, before the request that changes the file reaches the server: so
// dcfs records the removal itself, and the backing's own removal, when its
// syscall runs, finds nothing left. The server grants
// FUSE_HANDLE_KILLPRIV_V2, as dcfs does, so the superblock is SB_NOSEC: a
// file found once with nothing to remove is S_NOSEC and is not asked again
// (fs/inode.c:file_remove_privs_flags, inode_has_no_xattr) until an attribute
// refresh (fs/fuse/inode.c:fuse_change_attributes_common) or a security.*
// setxattr through the mount (fs/xattr.c:__vfs_setxattr_noperm) clears it.
// A capability set on the backing behind dcfs's back while the FUSE inode is
// S_NOSEC is then removed by the backing alone: an out-of-band change, which
// dcfs's records do not claim to follow. At Linux v7.3-rc7:
//   fs/fuse/file.c:fuse_file_fallocate and fuse_copy_file_range call
//     file_modified before they send FALLOCATE or COPY_FILE_RANGE;
//   fs/inode.c:file_remove_privs_flags asks dentry_needs_remove_privs (a
//     GETXATTR: security/commoncap.c:cap_inode_need_killpriv), then
//     __remove_privs;
//   fs/open.c:do_truncate asks dentry_needs_remove_privs and sets
//     ATTR_KILL_PRIV;
//   fs/fuse/dir.c:fuse_do_setattr calls setattr_prepare (fs/attr.c), whose
//     ATTR_KILL_PRIV removes it (security/commoncap.c:cap_inode_killpriv, a
//     REMOVEXATTR) before SETATTR is sent.
// A passthrough write does the same
// (fs/backing-file.c:backing_file_write_iter: file_remove_privs of the FUSE
// file before the backing write), which PassthroughCapabilityFactsTest pins
// through dcfs. What dcfs relies on is only that these never add one
// (SetidFactsTest.NoChangeGivesAFileACapability): it keeps forgetting a
// present capability, because an nfsd truncate
// (fs/nfsd/vfs.c:__nfsd_setattr: notify_change with ATTR_SIZE and no
// ATTR_KILL_PRIV) does not take this path, and leaves the removal to the
// backing.
// ---------------------------------------------------------------------------

// The server's mount options for these tests: dcfs always mounts with
// default_permissions (dcfs/mount_dcfs.cc, dcfs/mount_options.h).
constexpr std::string_view kAsDcfsMounts = ",default_permissions";

// Where `want` is in `records`, or records.size() if it is not.
size_t IndexOf(const std::vector<std::string> &records, std::string_view want) {
  return static_cast<size_t>(absl::c_find(records, want) - records.begin());
}

// The longest timeout (kLongestSeconds and kLongestNanoseconds, what dcfs
// replies) has not ended at the next walk: fs/fuse/dir.c:fuse_time_to_jiffies
// gives kernel/time/time.c:timespec64_to_jiffies the seconds, which it
// clamps from MAX_SEC_IN_JIFFIES up to about MAX_JIFFY_OFFSET jiffies
// (include/linux/jiffies.h: 2^62 on a 64-bit kernel, millions of years),
// and the expiry it stores, get_jiffies_64() plus that, stays ahead of now
// for time_before64 (fuse_dentry_revalidate, fuse_update_get_attr; all
// Linux v6.12 and v7.3-rc7). A conversion that wrapped would put it behind,
// and the second stat of each name below would ask the server again.
TEST(FuseTimeoutFactsTest, TheLongestTimeoutHasNotEndedAtTheNextWalk) {
  ASSERT_OK_AND_ASSIGN(std::unique_ptr<RecordingFuseServer> server,
                       RecordingFuseServer::Mount(
                           Path(TestTmp(), "longest_timeout"), kAsDcfsMounts));
  std::string missing = server->InRoot(kMissingName);
  ASSERT_THAT(syscalls::stat(server->File()), IsOk());
  ASSERT_EQ(StatusToErrno(syscalls::stat(missing).status()), ENOENT);
  EXPECT_THAT(server->TakeWalks(),
              IsSupersetOf({absl::StrCat("LOOKUP ", kRecordedFile),
                            absl::StrCat("LOOKUP ", kMissingName)}))
      << "the first walks asked";

  ASSERT_THAT(syscalls::stat(server->File()), IsOk());
  ASSERT_EQ(StatusToErrno(syscalls::stat(missing).status()), ENOENT);
  EXPECT_THAT(server->TakeWalks(), IsEmpty()) << "the second walks asked again";
}

// An entry replied with entry_timeout 0 is expired at the next walk:
// fs/fuse/dir.c:fuse_dentry_revalidate sends FUSE_LOOKUP again on every walk
// (Linux v6.12, v6.18 and v7.3-rc7).
TEST(FuseTimeoutFactsTest, AZeroEntryTimeoutAsksOnEveryWalk) {
  ASSERT_OK_AND_ASSIGN(
      std::unique_ptr<RecordingFuseServer> server,
      RecordingFuseServer::Mount(Path(TestTmp(), "zero_entry_timeout"),
                                 kAsDcfsMounts, {.zero_entry_timeout = true}));
  ASSERT_THAT(syscalls::stat(server->File()), IsOk());
  EXPECT_THAT(server->TakeWalks(),
              IsSupersetOf({absl::StrCat("LOOKUP ", kRecordedFile)}));
  ASSERT_THAT(syscalls::stat(server->File()), IsOk());
  EXPECT_THAT(server->TakeWalks(),
              IsSupersetOf({absl::StrCat("LOOKUP ", kRecordedFile)}));
}

TEST(FuseRequestFactsTest, AChangeRemovesTheCapabilityThroughTheMountFirst) {
  // chosen: the truncate's new size and the copy's length; a fallocate of
  // two pages.
  constexpr off_t kChangeBytes = 4;
  constexpr off_t kFallocateBytes = 2 * kPage;
  struct Case {
    Change change;
    std::string_view name;
    std::string_view request;  // the record of the request that changes it
  };
  Case cases[] = {{.change = Change::kFallocate,
                   .name = "fallocate",
                   .request = "FALLOCATE by 0"},
                  {.change = Change::kCopyFileRange,
                   .name = "copy",
                   .request = "COPY_FILE_RANGE by 0"},
                  {.change = Change::kTruncate,
                   .name = "truncate",
                   .request = "SETATTR size 4 by 0"}};
  for (const auto &[change, name, request] : cases) {
    // A server of its own for each: its file is a new inode, never found
    // without a capability, so it is not S_NOSEC and the kernel asks.
    ASSERT_OK_AND_ASSIGN(std::unique_ptr<RecordingFuseServer> server,
                         RecordingFuseServer::Mount(
                             Path(TestTmp(), absl::StrCat("cap_first_", name)),
                             kAsDcfsMounts, {.handle_killpriv_v2 = true}));
    server->GiveCapability();
    std::string file = server->File();
    ASSERT_EQ(Capability(file), "cap") << request;
    server->TakeChecked("");
    auto make = [&]() -> absl::Status {
      if (change == Change::kTruncate) {
        return BackingTruncate(file, kChangeBytes);
      }
      ASSIGN_OR_RETURN(FileDescriptor fd, syscalls::open(file, O_RDWR));
      if (change == Change::kFallocate) {
        return BackingFallocate(fd, 0, 0, kFallocateBytes);
      }
      // The served file is a page long (kRecordedFileSize), so the copy is
      // not clamped to nothing and reaches the server.
      ASSIGN_OR_RETURN(size_t copied,
                       BackingCopyFileRange(fd, 0, fd, kPage, kChangeBytes, 0));
      if (copied != static_cast<size_t>(kChangeBytes)) {
        return absl::InternalError(absl::StrCat("copied ", copied));
      }
      return absl::OkStatus();
    };
    EXPECT_THAT(make(), IsOk()) << request;
    std::vector<std::string> records = server->TakeChecked("");
    size_t removed = IndexOf(records, "REMOVEXATTR security.capability by 0");
    size_t changed = IndexOf(records, request);
    EXPECT_LT(removed, records.size()) << absl::StrJoin(records, "; ");
    EXPECT_LT(changed, records.size()) << absl::StrJoin(records, "; ");
    EXPECT_LT(removed, changed) << absl::StrJoin(records, "; ");
    EXPECT_EQ(Capability(file), "ENODATA") << request;
  }
}

// A truncate carries FATTR_KILL_SUIDGID exactly when the caller lacks
// CAP_FSETID (fs/fuse/dir.c:fuse_do_setattr, under FUSE_HANDLE_KILLPRIV_V2):
// dcfs clears the set-id bits for what the request carries
// (TruncateKillsSuidgid), so it must be the kernel's own decision. The mount
// has no default_permissions, under which the kernel would refuse bob's
// truncate of a root-owned file before one request: here the server answers.
TEST(FuseRequestFactsTest, ATruncateCarriesKillSuidgidOnlyWithoutCapFsetid) {
  ASSERT_OK_AND_ASSIGN(
      std::unique_ptr<RecordingFuseServer> server,
      RecordingFuseServer::Mount(Path(TestTmp(), "recording_kill_suidgid"),
                                 ",allow_other", {.handle_killpriv_v2 = true}));
  std::string file = server->File();
  auto truncate = [](std::string_view path, off_t size) -> absl::Status {
    return BackingTruncate(path, size);
  };
  EXPECT_THAT(truncate(file, 4), IsOk());
  EXPECT_THAT(server->TakeChecked("SETATTR"),
              ElementsAre("SETATTR size 4 by 0"));
  Identity bob = Bob();
  EXPECT_EQ(ResultAs([&] { return truncate(file, 5); }, bob), "ok");
  EXPECT_THAT(
      server->TakeChecked("SETATTR"),
      ElementsAre(absl::StrCat("SETATTR size 5 kill_suidgid by ", kBobUid)));
}

// In a setgid directory a request to make a file asks for setgid only if its
// caller is in the directory's group, or has CAP_FSETID (fs/namei.c:
// vfs_prepare_mode, Linux v6.18): dcfs makes the file as asked, also where it
// cannot know the groups.
// No proof: tried none, as the claim is what the built kernel sends, whose code
// neither crux-llvm nor TLA+ runs.
TEST(FuseRequestFactsTest, SetgidIsAskedForByAMemberOfTheGroupAlone) {
  ASSERT_OK_AND_ASSIGN(
      std::unique_ptr<RecordingFuseServer> server,
      RecordingFuseServer::Mount(
          Path(TestTmp(), "setgid_directory"),
          absl::StrCat(kAsDcfsMounts, ",allow_other"),
          {.root_gid = kSharedGroup, .root_mode = S_IFDIR | 02777}));
  constexpr mode_t kSetgid = 02775;
  auto make_each = [&]() -> absl::Status {
    syscalls::umask(0);
    std::string name = server->InRoot("new");
    absl::Status made[] = {
        syscalls::open(name, O_CREAT | O_WRONLY, kSetgid).status(),
        BackingMknodat(DirFd::kCwd, name, S_IFREG | kSetgid, 0),
        BackingOpenat(DirFd::kCwd, server->Mountpoint(), O_TMPFILE | O_WRONLY,
                      kSetgid)
            .status()};
    for (const absl::Status &each : made) {
      if (StatusToErrno(each) != kMknodAnswer) return each;
    }
    return absl::OkStatus();
  };
  EXPECT_EQ(ResultAs(make_each, Alice()), "ok");
  std::string with = absl::StrCat("makes 102775 by ", kAliceUid);
  EXPECT_THAT(server->TakeChecked("makes"), ElementsAre(with, with, with));
  EXPECT_EQ(ResultAs(make_each, Bob()), "ok");
  std::string without = absl::StrCat("makes 100775 by ", kBobUid);
  EXPECT_THAT(server->TakeChecked("makes"),
              ElementsAre(without, without, without));
}

// A store through a shared writable mapping of a file that is not served by
// passthrough stays in the kernel's page cache until a writeback carries it
// to the server: msync(2) does, and so does the unmap (fs/fuse/file.c:
// fuse_vma_close's write_inode_now). Until then the page cache is ahead of
// what the server has, which is why dcfs answers lseek(SEEK_DATA|SEEK_HOLE)
// of such a file as all data. The write fault itself asks for nothing beyond
// the page (fs/fuse/file.c:fuse_page_mkwrite); that no WRITE can come between
// a store and its writeback is not claimed, as one may start at any time.
TEST(FuseRequestFactsTest, AStoresOfASharedMappingReachTheServerAtTheUnmap) {
  ASSERT_OK_AND_ASSIGN(
      std::unique_ptr<RecordingFuseServer> server,
      RecordingFuseServer::Mount(Path(TestTmp(), "recording_mapping"),
                                 kAsDcfsMounts));
  ASSERT_OK_AND_ASSIGN(FileDescriptor fd,
                       syscalls::open(server->File(), O_RDWR));
  ASSERT_OK_AND_ASSIGN(void *mapped,
                       syscalls::mmap(nullptr, kPage, PROT_READ | PROT_WRITE,
                                      MAP_SHARED, fd, 0));
  auto page = SpanOf(static_cast<char *>(mapped), kPage);
  // The read fault of the first store asks for the page ("READ"); the store
  // itself is carried to the server by the writeback that msync(2) makes.
  page[0] = 'w';
  ASSERT_THAT(syscalls::msync(mapped, kPage, MS_SYNC), IsOk());
  EXPECT_THAT(server->Take(), IsSupersetOf({"READ", "WRITE"}));
  // The second store's writeback is the unmap alone, which from 6.18 waits
  // for the WRITE it starts before it returns. A 6.12 kernel leaves the
  // WRITEs queued (kernel_facts_sync_calls_test's expected skips), so there
  // the WRITE is not ordered after the return: msync(2) carries the store
  // first, and nothing is claimed of the unmap.
  page[1] = 'x';
  ASSERT_OK_AND_ASSIGN(bool waits, KernelIsAtLeast(6, 18));
  if (!waits) {
    ASSERT_THAT(syscalls::msync(mapped, kPage, MS_SYNC), IsOk());
  }
  ASSERT_THAT(syscalls::munmap(mapped, kPage), IsOk());
  std::vector<std::string> recorded = server->Take();
  if (waits) {
    EXPECT_THAT(recorded, IsSupersetOf({"WRITE"}));
  }
}

// A handle decode on a FUSE mount with FUSE_EXPORT_SUPPORT sends FUSE_LOOKUP
// of "." when the inode is not cached and checks that the reply's nodeid
// matches the handle's (fs/fuse/inode.c:fuse_get_dentry returns -EIO on a
// mismatch, which fs/fhandle.c:do_handle_to_path turns into ESTALE).
TEST(FuseRequestFactsTest, AHandleDecodeChecksTheReplysNodeid) {
  ASSERT_OK_AND_ASSIGN(
      std::unique_ptr<RecordingFuseServer> server,
      RecordingFuseServer::Mount(Path(TestTmp(), "recording_export"),
                                 kAsDcfsMounts, {.export_support = true}));
  // The handle's size is at most MAX_HANDLE_SZ (name_to_handle_at(2)).
  constexpr size_t kMaxHandleBytes = 128;
  absl::FixedArray<unsigned char> raw(sizeof(file_handle) + kMaxHandleBytes);
  auto *handle = reinterpret_cast<file_handle *>(raw.data());
  handle->handle_bytes = kMaxHandleBytes;
  int mount_id = 0;
  ASSERT_THAT(
      BackingNameToHandleAt(DirFd::kCwd, server->File(), *handle, mount_id),
      IsOk());
  ASSERT_OK_AND_ASSIGN(
      FileDescriptor mount_fd,
      BackingOpenat(DirFd::kCwd, server->Mountpoint(), O_RDONLY | O_DIRECTORY));
  // echo 2 > drop_caches frees unused dentries and inodes, so ilookup5 misses.
  ASSERT_THAT(WriteStringToFile("/proc/sys/vm/drop_caches", "2"), IsOk());
  server->TakeWalks();
  {
    ASSERT_OK_AND_ASSIGN(FileDescriptor opened,
                         BackingOpenByHandleAt(mount_fd, *handle, O_PATH));
    ASSERT_OK_AND_ASSIGN(struct stat st, BackingFstat(opened));
    EXPECT_EQ(st.st_ino, kRecordedFileNode);
  }
  EXPECT_THAT(server->TakeWalks(), ::testing::Contains("LOOKUP ."));

  ASSERT_THAT(WriteStringToFile("/proc/sys/vm/drop_caches", "2"), IsOk());
  server->SetDotReplyNodeid(kRecordedFileNode + 1);
  server->TakeWalks();
  absl::StatusOr<FileDescriptor> mismatch =
      BackingOpenByHandleAt(mount_fd, *handle, O_PATH);
  EXPECT_EQ(StatusToErrno(mismatch.status()), ESTALE);
  EXPECT_THAT(server->TakeWalks(), ::testing::Contains("LOOKUP ."));
}

// An open(2) whose FUSE_OPEN fails with ESTALE is retried once by the VFS with
// LOOKUP_REVAL (fs/namei.c: do_filp_open / do_file_open and do_file_open_root,
// Linux v6.12, v6.18 and v7.3-rc7), sending a revalidating LOOKUP and a second
// OPEN, and returning the second OPEN's result. Another error (here EIO) is
// not retried.
TEST(FuseRequestFactsTest, AnOpenAnsweredEstaleRetriesOnceWithReval) {
  ASSERT_OK_AND_ASSIGN(
      std::unique_ptr<RecordingFuseServer> server,
      RecordingFuseServer::Mount(Path(TestTmp(), "recording_open_estale"),
                                 kAsDcfsMounts));
  ASSERT_THAT(syscalls::stat(server->File()), IsOk());
  server->TakeWalks();

  // Control: EIO is returned immediately with no retry.
  server->SetNextOpenErrors({EIO});
  EXPECT_EQ(StatusToErrno(syscalls::open(server->File(), O_RDONLY).status()),
            EIO);
  EXPECT_THAT(server->TakeWalks(), ElementsAre("OPEN"));

  // ESTALE retries once with LOOKUP_REVAL; a succeeding second OPEN wins.
  server->SetNextOpenErrors({ESTALE});
  EXPECT_THAT(syscalls::open(server->File(), O_RDONLY), IsOk());
  EXPECT_THAT(server->TakeWalks(), ElementsAre("OPEN", "LOOKUP f", "OPEN"));

  // A second ESTALE ends the call after the single retry, without looping.
  server->SetNextOpenErrors({ESTALE, ESTALE});
  EXPECT_EQ(StatusToErrno(syscalls::open(server->File(), O_RDONLY).status()),
            ESTALE);
  EXPECT_THAT(server->TakeWalks(), ElementsAre("OPEN", "LOOKUP f", "OPEN"));
}

// FUSE_READDIRPLUS links and counts a lookup for a regular entry with a
// nonzero nodeid, and skips "." and ".." even when their entry_out.nodeid is
// nonzero (fs/fuse/readdir.c:fuse_direntplus_link, Linux v6.12, v6.18 and
// v7.3-rc7).
TEST(FuseRequestFactsTest, ReaddirplusCountsNoLookupForDotOrDotDot) {
  ASSERT_OK_AND_ASSIGN(
      std::unique_ptr<RecordingFuseServer> server,
      RecordingFuseServer::Mount(Path(TestTmp(), "recording_readdirplus"), "",
                                 {.do_readdirplus = true}));
  {
    std::string dir =
        Path(server->InRoot(kRecordedParentName), kRecordedSubdirName);
    ASSERT_OK_AND_ASSIGN(FileDescriptor fd,
                         syscalls::open(dir, O_RDONLY | O_DIRECTORY));
    std::array<char, kPage> buf = {};
    while (true) {
      ASSERT_OK_AND_ASSIGN(ssize_t got,
                           BackingGetdents64(fd, buf.data(), buf.size()));
      if (got == 0) break;
    }
  }
  EXPECT_THAT(server->TakeWalks(),
              ElementsAre("LOOKUP p", "LOOKUP d", "READDIRPLUS 4 at 0",
                          "READDIRPLUS 4 at 3"));
  // Drain FUSE_RELEASEDIR so d's inode is no longer pinned before reclaim.
  ASSERT_THAT(syscalls::statfs(server->Mountpoint()), IsOk());
  ASSERT_OK_AND_ASSIGN(FileDescriptor drop,
                       syscalls::open("/proc/sys/vm/drop_caches", O_WRONLY));
  // Each pass clears DCACHE_REFERENCED / I_REFERENCED or evicts one level
  // (c -> d -> p); statfs drains queued forgets ahead of it
  // (fs/fuse/dev.c:fuse_dev_do_read serves up to 16 forgets first).
  constexpr int kMaxReclaimPasses = 16;
  for (int i = 0; i < kMaxReclaimPasses; ++i) {
    ASSERT_THAT(BackingWrite(drop, "3", 1), IsOkAndHolds(1));
    ASSERT_THAT(syscalls::statfs(server->Mountpoint()), IsOk());
    if (server->ForgetCount(kRecordedChildNode) > 0 &&
        server->ForgetCount(kRecordedSubdirNode) > 0 &&
        server->ForgetCount(kRecordedParentNode) > 0) {
      break;
    }
  }
  EXPECT_EQ(server->ForgetCount(kRecordedChildNode), 1u)
      << "control: READDIRPLUS counted one lookup for c";
  EXPECT_EQ(server->ForgetCount(kRecordedSubdirNode), 1u)
      << "only LOOKUP of d, none for . in READDIRPLUS";
  EXPECT_EQ(server->ForgetCount(kRecordedParentNode), 1u)
      << "only LOOKUP of p, none for .. in READDIRPLUS";
}

// The kernel sends FUSE_LSEEK only for SEEK_DATA and SEEK_HOLE on a regular
// file; it answers SEEK_SET, SEEK_CUR and SEEK_END itself, and every
// directory's lseek, without contacting the server, and on ENOSYS falls back
// to generic_file_llseek (all data to i_size, ENXIO at i_size;
// fs/fuse/file.c:fuse_file_llseek and fuse_lseek, fs/fuse/dir.c:
// fuse_dir_operations, Linux v6.12, v6.18 and v7.3-rc7).
TEST(FuseRequestFactsTest, LseekDataAndHoleOnly) {
  ASSERT_OK_AND_ASSIGN(
      std::unique_ptr<RecordingFuseServer> server,
      RecordingFuseServer::Mount(Path(TestTmp(), "recording_lseek")));
  server->SetLseekEnosys(false);
  ASSERT_OK_AND_ASSIGN(FileDescriptor file,
                       syscalls::open(server->File(), O_RDONLY));
  ASSERT_OK_AND_ASSIGN(
      FileDescriptor dir,
      syscalls::open(server->Mountpoint(), O_RDONLY | O_DIRECTORY));

  constexpr off_t kSeekSetOffset = 10;
  constexpr off_t kSeekCurDelta = 5;
  EXPECT_THAT(BackingLseek(file, kSeekSetOffset, SEEK_SET),
              IsOkAndHolds(kSeekSetOffset));
  EXPECT_THAT(BackingLseek(file, kSeekCurDelta, SEEK_CUR),
              IsOkAndHolds(kSeekSetOffset + kSeekCurDelta));
  EXPECT_THAT(BackingLseek(file, 0, SEEK_END),
              IsOkAndHolds(static_cast<off_t>(kRecordedFileSize)));
  EXPECT_THAT(BackingLseek(dir, 0, SEEK_SET), IsOkAndHolds(0));
  EXPECT_THAT(BackingLseek(dir, 0, SEEK_CUR), IsOkAndHolds(0));
  EXPECT_EQ(StatusToErrno(BackingLseek(dir, 0, kSeekData).status()), ENXIO);
  EXPECT_THAT(server->TakeChecked("LSEEK"), IsEmpty());

  EXPECT_THAT(BackingLseek(file, 0, kSeekData),
              IsOkAndHolds(static_cast<off_t>(kRecordedLseekDataOffset)));
  EXPECT_THAT(BackingLseek(file, 0, kSeekHole),
              IsOkAndHolds(static_cast<off_t>(kRecordedLseekHoleOffset)));
  EXPECT_THAT(server->TakeChecked("LSEEK"),
              ElementsAre(absl::StrCat("LSEEK ", kSeekData, " at 0 by 0"),
                          absl::StrCat("LSEEK ", kSeekHole, " at 0 by 0")));

  server->SetLseekEnosys(true);
  EXPECT_THAT(BackingLseek(file, 0, kSeekData), IsOkAndHolds(0));
  EXPECT_THAT(BackingLseek(file, 0, kSeekHole),
              IsOkAndHolds(static_cast<off_t>(kRecordedFileSize)));
  EXPECT_EQ(
      StatusToErrno(
          BackingLseek(file, static_cast<off_t>(kRecordedFileSize), kSeekData)
              .status()),
      ENXIO);
  EXPECT_EQ(
      StatusToErrno(
          BackingLseek(file, static_cast<off_t>(kRecordedFileSize), kSeekHole)
              .status()),
      ENXIO);
  EXPECT_THAT(server->TakeChecked("LSEEK"),
              ElementsAre(absl::StrCat("LSEEK ", kSeekData, " at 0 by 0")));
}

// fs/fuse/ioctl.c:fuse_do_ioctl copies the reply's output bytes into the
// caller's buffer before returning outarg.result, even when result is a
// negative errno; an empty reply leaves the caller's buffer untouched
// (Linux v6.12, v6.18 and v7.3-rc7).
TEST(FuseRequestFactsTest, IoctlCopiesReplyBytesOutEvenOnError) {
  ASSERT_OK_AND_ASSIGN(
      std::unique_ptr<RecordingFuseServer> server,
      RecordingFuseServer::Mount(Path(TestTmp(), "recording_ioctl_err"),
                                 kAsDcfsMounts));
  ASSERT_OK_AND_ASSIGN(
      FileDescriptor dir,
      syscalls::open(server->Mountpoint(), O_RDONLY | O_DIRECTORY));
  constexpr uint64_t kInitialLen = 4096;
  constexpr uint64_t kReplyLen = 12345;

  // Non-empty reply with -EIO: bytes are copied out and the call returns EIO.
  struct fstrim_range reply_range = {.start = 0, .len = kReplyLen, .minlen = 0};
  server->SetIoctlReply(RecordingFuseServer::IoctlOverride{
      .result = -EIO,
      .out = std::string(reinterpret_cast<const char *>(&reply_range),
                         sizeof(reply_range))});
  struct fstrim_range range = {.start = 0, .len = kInitialLen, .minlen = 0};
  EXPECT_EQ(StatusToErrno(BackingIoctl<FITRIM>(dir, &range).status()), EIO);
  EXPECT_EQ(range.len, kReplyLen);

  // Empty reply with -EIO: caller's buffer stays untouched.
  server->SetIoctlReply(
      RecordingFuseServer::IoctlOverride{.result = -EIO, .out = ""});
  range = {.start = 0, .len = kInitialLen, .minlen = 0};
  EXPECT_EQ(StatusToErrno(BackingIoctl<FITRIM>(dir, &range).status()), EIO);
  EXPECT_EQ(range.len, kInitialLen);
}

// A name longer than the backing's statfs f_namelen is refused with
// ENAMETOOLONG on lookup (ext4, xfs and btrfs: fs/ext4/namei.c:ext4_lookup,
// fs/xfs/xfs_iops.c:xfs_vn_lookup, fs/btrfs/inode.c:btrfs_lookup), while a
// name of exactly f_namelen bytes is accepted (dcfs/backing.cc:IsUncached).
TEST(NameLimitFactsTest, ANameOverStatfsNamelenIsEnametoolong) {
  std::string dir = Path(TestTmp(), "name_limit");
  ASSERT_THAT(Mkdir(dir), IsOk());
  ASSERT_OK_AND_ASSIGN(FileDescriptor dir_fd,
                       BackingOpenat(DirFd::kCwd, dir, O_RDONLY | O_DIRECTORY));
  ASSERT_OK_AND_ASSIGN(struct statfs fs, BackingFstatfs(dir_fd));
  // ext4, xfs and btrfs each have a 255-byte name limit.
  constexpr size_t kExpectedNamelen = 255;
  ASSERT_EQ(static_cast<size_t>(fs.f_namelen), kExpectedNamelen);
  std::string max_name(kExpectedNamelen, 'a');
  std::string too_long(kExpectedNamelen + 1, 'a');
  ASSERT_THAT(
      BackingOpenat(dir_fd, max_name, O_CREAT | O_EXCL | O_WRONLY, 0600),
      IsOk());
  EXPECT_THAT(
      BackingStatx(dir_fd, max_name, AT_SYMLINK_NOFOLLOW, STATX_BASIC_STATS),
      IsOk());
  EXPECT_EQ(StatusToErrno(BackingStatx(dir_fd, too_long, AT_SYMLINK_NOFOLLOW,
                                       STATX_BASIC_STATS)
                              .status()),
            ENAMETOOLONG);
  EXPECT_EQ(StatusToErrno(BackingOpenat(dir_fd, too_long, O_RDONLY).status()),
            ENAMETOOLONG);
}

// ---------------------------------------------------------------------------
// The capability checks the kernel makes before a FUSE request is sent
//
// Which capabilities a request from uid 0 carries to the backing (follow-up
// F1471) rests on a split by who checks: what the kernel checks on the FUSE
// side, against the credentials the request is made with (the ones whose
// fsuid fills its uid: fs/fuse/dev.c:fuse_get_req at v6.18), is
// checked before the request exists, so dcfs may do it as it does today,
// with no reading of /proc; what only the backing checks needs the caller's
// own capabilities. These tests pin the first half on a server of the test's
// own, mounted with default_permissions as dcfs is: a root without the
// capability is refused, and the server never sees the request the check
// guards (it may see what the kernel asks before the check, as each test
// lists); root with every capability is not, and the server sees the
// request. At Linux v7.3-rc7:
// - trusted.* xattrs: fs/xattr.c:xattr_permission asks CAP_SYS_ADMIN for a
//   set, get or remove (EPERM for a change, ENODATA for a get); a listing is
//   not filtered (fs/xattr.c:vfs_listxattr, fs/fuse/xattr.c:fuse_listxattr),
//   so the server's list reaches a caller without the capability whole.
// - chown: fs/attr.c:setattr_prepare (chown_ok), which
//   fs/fuse/dir.c:fuse_do_setattr calls before it sends SETATTR, asks
//   CAP_CHOWN for a change of owner, with default_permissions only (without
//   it, ATTR_FORCE skips the check). Before it, fs/attr.c:notify_change asks
//   whether the file carries a capability to remove, as chown_common's
//   ATTR_KILL_PRIV has it (security/commoncap.c:cap_inode_need_killpriv:
//   a GETXATTR of security.capability), whoever calls.
// - mknod: fs/namei.c:vfs_mknod asks CAP_MKNOD for a character or block
//   device, but not for the 0:0 character device, the whiteout.
// - immutable flag: fs/file_attr.c:vfs_fileattr_set reads the attributes
//   it holds as they are (its old_ma, zeroed, so without flags_valid: a
//   FUSE_IOCTL FS_IOC_FSGETXATTR, fs/fuse/ioctl.c:fuse_fileattr_get), then
//   fileattr_set_prepare asks CAP_LINUX_IMMUTABLE for a change of
//   FS_IMMUTABLE_FL before fuse_fileattr_set sends FS_IOC_SETFLAGS.
// ---------------------------------------------------------------------------

TEST(FuseCheckedCapabilityFactsTest, TrustedXattrsWithoutCapSysAdminStayLocal) {
  ASSERT_OK_AND_ASSIGN(std::unique_ptr<RecordingFuseServer> server,
                       RecordingFuseServer::Mount(
                           Path(TestTmp(), "checked_trusted"), kAsDcfsMounts));
  std::string file = server->File();
  constexpr uint8_t kValue[] = {'v'};
  auto set = [&] {
    return BackingSetxattr(file, kServedTrustedXattr, kValue, 0);
  };
  auto get = [&]() -> absl::Status {
    std::array<char, kXattrBuffer> value = {};
    return BackingGetxattr(file, kServedTrustedXattr, value.data(),
                           value.size())
        .status();
  };
  auto remove = [&] { return BackingRemovexattr(file, kServedTrustedXattr); };
  EXPECT_EQ(ResultWithout(CAP_SYS_ADMIN, set), "EPERM");
  EXPECT_EQ(ResultWithout(CAP_SYS_ADMIN, get), "ENODATA");
  EXPECT_EQ(ResultWithout(CAP_SYS_ADMIN, remove), "EPERM");
  EXPECT_THAT(server->TakeChecked("trusted.k"), IsEmpty());

  EXPECT_EQ(ResultAs(set, std::nullopt), "ok");
  EXPECT_EQ(ResultAs(get, std::nullopt), "ok");
  EXPECT_EQ(ResultAs(remove, std::nullopt), "ok");
  EXPECT_THAT(server->TakeChecked("trusted.k"),
              ElementsAre("SETXATTR trusted.k by 0", "GETXATTR trusted.k by 0",
                          "REMOVEXATTR trusted.k by 0"));
}

TEST(FuseCheckedCapabilityFactsTest, AListingReachesTheServerAndIsNotFiltered) {
  ASSERT_OK_AND_ASSIGN(std::unique_ptr<RecordingFuseServer> server,
                       RecordingFuseServer::Mount(
                           Path(TestTmp(), "checked_list"), kAsDcfsMounts));
  std::string file = server->File();
  absl::StatusOr<std::string> listed =
      InChild([&]() -> absl::StatusOr<std::string> {
        RETURN_IF_ERROR(DropMyCapability(CAP_SYS_ADMIN));
        std::array<char, kXattrBuffer> list = {};
        ASSIGN_OR_RETURN(size_t n,
                         BackingListxattr(file, list.data(), list.size()));
        return absl::StrJoin(absl::StrSplit(std::string_view(list.data(), n),
                                            '\0', absl::SkipEmpty()),
                             " ");
      });
  EXPECT_THAT(listed, IsOkAndHolds("trusted.k user.k"));
  EXPECT_THAT(server->TakeChecked("LISTXATTR"), ElementsAre("LISTXATTR by 0"));
}

TEST(FuseCheckedCapabilityFactsTest, AChownWithoutCapChownStaysLocal) {
  ASSERT_OK_AND_ASSIGN(std::unique_ptr<RecordingFuseServer> server,
                       RecordingFuseServer::Mount(
                           Path(TestTmp(), "checked_chown"), kAsDcfsMounts));
  std::string file = server->File();
  // The served file is root's (RecordingFuseServer::AttrOf).
  auto give_to_alice = [&] {
    return BackingFchownat(DirFd::kCwd, file, kAliceUid, static_cast<gid_t>(-1),
                           0);
  };
  // Every checked record (an empty part matches all): the killpriv probe,
  // then, for root alone, the SETATTR.
  constexpr std::string_view kKillprivProbe =
      "GETXATTR security.capability by 0";
  EXPECT_EQ(ResultWithout(CAP_CHOWN, give_to_alice), "EPERM");
  EXPECT_THAT(server->TakeChecked(""), ElementsAre(kKillprivProbe));

  EXPECT_EQ(ResultAs(give_to_alice, std::nullopt), "ok");
  EXPECT_THAT(server->TakeChecked(""),
              ElementsAre(kKillprivProbe,
                          absl::StrCat("SETATTR uid ", kAliceUid, " by 0")));
}

TEST(FuseCheckedCapabilityFactsTest, ADeviceWithoutCapMknodStaysLocal) {
  ASSERT_OK_AND_ASSIGN(std::unique_ptr<RecordingFuseServer> server,
                       RecordingFuseServer::Mount(
                           Path(TestTmp(), "checked_mknod"), kAsDcfsMounts));
  auto make = [&](std::string_view name, dev_t dev) {
    return [&server, name, dev] {
      return BackingMknodat(DirFd::kCwd, server->InRoot(name),
                            S_IFCHR | S_IRUSR | S_IWUSR, dev);
    };
  };
  // 1:3 is /dev/null's number (Documentation/admin-guide/devices.txt).
  EXPECT_EQ(ResultWithout(CAP_MKNOD, make("null", makedev(1, 3))), "EPERM");
  EXPECT_EQ(ResultWithout(CAP_MKNOD, make("whiteout", makedev(0, 0))),
            ErrnoToErrorName(kMknodAnswer));
  EXPECT_THAT(server->TakeChecked("MKNOD"),
              ElementsAre("MKNOD whiteout 0:0 by 0"));

  EXPECT_EQ(ResultAs(make("root_null", makedev(1, 3)), std::nullopt),
            ErrnoToErrorName(kMknodAnswer));
  EXPECT_THAT(server->TakeChecked("MKNOD"),
              ElementsAre("MKNOD root_null 1:3 by 0"));
}

TEST(FuseCheckedCapabilityFactsTest,
     TheImmutableFlagWithoutCapLinuxImmutableStaysLocal) {
  ASSERT_OK_AND_ASSIGN(
      std::unique_ptr<RecordingFuseServer> server,
      RecordingFuseServer::Mount(Path(TestTmp(), "checked_immutable"),
                                 kAsDcfsMounts));
  std::string file = server->File();
  auto set_immutable = [&]() -> absl::Status {
    ASSIGN_OR_RETURN(FileDescriptor fd, syscalls::open(file, O_RDONLY));
    int flags = FS_IMMUTABLE_FL;
    return BackingIoctl<FS_IOC_SETFLAGS>(fd, &flags).status();
  };
  EXPECT_EQ(ResultWithout(CAP_LINUX_IMMUTABLE, set_immutable), "EPERM");
  EXPECT_THAT(server->TakeChecked("IOCTL"),
              ElementsAre("IOCTL FS_IOC_FSGETXATTR by 0"));

  EXPECT_EQ(ResultAs(set_immutable, std::nullopt), "ok");
  EXPECT_THAT(server->TakeChecked("IOCTL"),
              ElementsAre("IOCTL FS_IOC_FSGETXATTR by 0",
                          "IOCTL FS_IOC_SETFLAGS by 0"));
}

// FITRIM and FS_IOC_SETFSLABEL are not checked for CAP_SYS_ADMIN on the FUSE
// side (fs/fuse/ioctl.c:fuse_do_ioctl, Linux v6.12, v6.18 and v7.3-rc7): a
// root without CAP_SYS_ADMIN reaches the server, which must enforce the
// caller's own capabilities.
TEST(FuseCheckedCapabilityFactsTest, FitrimAndSetLabelReachTheServer) {
  ASSERT_OK_AND_ASSIGN(
      std::unique_ptr<RecordingFuseServer> server,
      RecordingFuseServer::Mount(Path(TestTmp(), "checked_fs_ioctls"),
                                 kAsDcfsMounts));
  std::string dir_path = server->Mountpoint();
  auto trim = [&]() -> absl::Status {
    ASSIGN_OR_RETURN(FileDescriptor fd,
                     syscalls::open(dir_path, O_RDONLY | O_DIRECTORY));
    struct fstrim_range range = {};
    return BackingIoctl<FITRIM>(fd, &range).status();
  };
  auto set_label = [&]() -> absl::Status {
    ASSIGN_OR_RETURN(FileDescriptor fd,
                     syscalls::open(dir_path, O_RDONLY | O_DIRECTORY));
    std::array<char, FSLABEL_MAX> label = {};
    return BackingIoctl<FS_IOC_SETFSLABEL>(fd, label.data()).status();
  };
  EXPECT_EQ(ResultWithout(CAP_SYS_ADMIN, trim), "ok");
  EXPECT_EQ(ResultWithout(CAP_SYS_ADMIN, set_label), "ok");
  EXPECT_THAT(server->TakeChecked("IOCTL"),
              ElementsAre("IOCTL FITRIM by 0", "IOCTL FS_IOC_SETFSLABEL by 0"));
}

// ---------------------------------------------------------------------------
// What a file system says of itself (dcfs/backing_filesystem.h)
// ---------------------------------------------------------------------------

// Whether trusted.k is in the listing of `fd`'s names that a root without
// CAP_SYS_ADMIN gets, and in the one that a root with it gets.
absl::StatusOr<std::string> TrustedNameListedTo(const FileDescriptor &fd) {
  auto listed = [&]() -> absl::StatusOr<std::string> {
    constexpr size_t kEnough = 256;
    std::array<char, kEnough> names = {};
    ASSIGN_OR_RETURN(size_t size,
                     BackingFlistxattr(fd, names.data(), names.size()));
    std::vector<std::string_view> all =
        absl::StrSplit(std::string_view(names.data(), size), '\0');
    return absl::c_linear_search(all, "trusted.k") ? "yes" : "no";
  };
  ASSIGN_OR_RETURN(std::string with, InChild(listed));
  ASSIGN_OR_RETURN(std::string without,
                   InChild([&]() -> absl::StatusOr<std::string> {
                     RETURN_IF_ERROR(DropMyCapability(CAP_SYS_ADMIN));
                     return listed();
                   }));
  return absl::StrCat("with: ", with, ", without: ", without);
}

// listxattr(2) leaves out trusted.* names for a caller without CAP_SYS_ADMIN
// on ext4, xfs and tmpfs, and on btrfs lists them to anyone
// (fs/ext4/xattr_trusted.c:ext4_xattr_trusted_list,
// fs/xfs/xfs_xattr.c:xfs_xattr_put_listent, mm/shmem.c:shmem_listxattr,
// fs/btrfs/xattr.c:btrfs_listxattr, Linux v6.12, v6.18 and v7.3-rc7).
TEST(FilesystemAnswersFactsTest, OnlyBtrfsListsTrustedNamesToAnyone) {
  std::string tmpfs = Path(TestTmp(), "trusted_tmpfs");
  ASSERT_THAT(Mkdir(tmpfs), IsOk());
  ASSERT_THAT(BackingMount("trusted", tmpfs, "tmpfs", 0, nullptr), IsOk());
  std::vector<std::string> found;
  for (const std::string &directory : {Native(), tmpfs}) {
    std::string path = Path(directory, "trusted-name");
    ASSERT_THAT(WriteFile(path), IsOk());
    ASSERT_OK_AND_ASSIGN(FileDescriptor fd, syscalls::open(path, O_RDONLY));
    ASSERT_THAT(BackingFsetxattr(fd, "trusted.k", BlobOf("v"), 0), IsOk());
    ASSERT_OK_AND_ASSIGN(std::string listed, TrustedNameListedTo(fd));
    found.push_back(listed);
  }
  EXPECT_THAT(BackingUmount2(tmpfs, 0), IsOk());
  ASSERT_OK_AND_ASSIGN(struct statfs fs, syscalls::statfs(Native()));
  bool btrfs = static_cast<uint32_t>(fs.f_type) == BTRFS_SUPER_MAGIC;
  EXPECT_THAT(found, ElementsAre(btrfs ? "with: yes, without: yes"
                                       : "with: yes, without: no",
                                 "with: yes, without: no"));
}

// FS_IOC_GETFSUUID (fs/ioctl.c:ioctl_getfsuuid) gives ext4's and xfs's uuid,
// and is ENOTTY on btrfs, which calls no super_set_uuid.
TEST(FilesystemAnswersFactsTest, OnlyBtrfsHasNoGenericUuid) {
  ASSERT_OK_AND_ASSIGN(FileDescriptor fd,
                       syscalls::open(Native(), O_RDONLY | O_DIRECTORY));
  ASSERT_OK_AND_ASSIGN(struct statfs fs, syscalls::statfs(Native()));
  bool btrfs = static_cast<uint32_t>(fs.f_type) == BTRFS_SUPER_MAGIC;
  fsuuid2 uuid = {};
  absl::Status got = BackingIoctl<FS_IOC_GETFSUUID>(fd, &uuid).status();
  EXPECT_EQ(StatusToErrno(got), btrfs ? ENOTTY : 0) << got;
  EXPECT_EQ(uuid.len, btrfs ? 0 : sizeof(uuid.uuid));
}

// ---------------------------------------------------------------------------
// FS_IOC_SHUTDOWN through FUSE (row F1442)
//
// The ioctl's number says _IOR (include/uapi/linux/fs.h, Linux v7.3-rc7), but
// its argument is a flag the filesystem reads. FUSE frames a regular file's
// ioctl as restricted (fs/fuse/ioctl.c:fuse_file_ioctl passes no
// FUSE_IOCTL_UNRESTRICTED) and sizes its buffers by the number's direction
// (fuse_do_ioctl: an _IOC_READ command has an out buffer only; Linux v6.12
// and v7.3-rc7), so the server gets in_size 0, out_size 4 and the caller's
// pointer, never the flag. The caller waits for the reply uninterruptibly
// once the server has read the request (fs/fuse/dev.c:request_wait_answer),
// so its memory is there to read: a server running as root reads the flag
// with process_vm_readv(2) of the calling thread, even of a caller of another
// uid, whose setuid made it non-dumpable (dcfs's DirCacheFS::Ioctl does). A
// reply that carries no bytes leaves the caller's u32 as it was, as the
// native filesystems do.
// ---------------------------------------------------------------------------

TEST(FuseShutdownFactsTest, TheServerGetsOnlyThePointerAndReadsTheFlagThere) {
  ASSERT_OK_AND_ASSIGN(
      std::unique_ptr<RecordingFuseServer> server,
      RecordingFuseServer::Mount(Path(TestTmp(), "recording_shutdown"),
                                 ",allow_other"));
  std::string file = server->File();
  absl::StatusOr<std::string> result = InChild(
      [&]() -> absl::StatusOr<std::string> {
        ASSIGN_OR_RETURN(FileDescriptor fd, syscalls::open(file, O_RDONLY));
        uint32_t flag = kShutdownNologflush;
        RETURN_IF_ERROR(BackingIoctl<kFsIocShutdown>(fd, &flag).status());
        return absl::StrCat("flag after the call ", flag);
      },
      Bob());
  EXPECT_THAT(result, IsOkAndHolds("flag after the call 2"));
  EXPECT_THAT(server->TakeChecked("FS_IOC_SHUTDOWN"),
              ElementsAre(absl::StrCat(
                  "IOCTL FS_IOC_SHUTDOWN in 0 out 4 flag 2 by ", kBobUid)));
}

// ---------------------------------------------------------------------------
// process_vm_readv(2), with which dcfs reads a FS_IOC_SHUTDOWN caller's flag
// (row F1442; FuseRequest::ReadCallerMemory)
//
// It reads what the task itself could read, no more: process_vm_rw_core
// pins the pages with pin_user_pages_remote and no FOLL_FORCE
// (mm/process_vm_access.c:process_vm_rw_single_vec, Linux v6.12 and
// v7.3-rc7), so mm/gup.c:check_vma_flags refuses a mapping without
// VM_READ, as get_user does natively; /proc/<pid>/mem reads with
// FOLL_FORCE (fs/proc/base.c:mem_rw), so it would read a PROT_NONE page.
// Where nothing readable is at the address the call fails with EFAULT, also
// for an address no user mapping can have; a read that runs off the
// readable memory returns what it read before (the bytes count, short); a
// task that does not exist is ESRCH (find_get_task_by_vpid). The reads are
// of this process's own memory.
// ---------------------------------------------------------------------------

// x86-64's PAGE_SIZE (arch/x86/include/asm/page_types.h, Linux v7.3-rc7).
constexpr size_t kVmPageBytes = 4096;

// "ok N" with the bytes read, or the errno's name, of a read of four bytes
// at `address` in this process.
std::string ReadFourAt(uint64_t address) {
  std::array<char, sizeof(uint32_t)> value = {};
  absl::StatusOr<size_t> n = syscalls::process_vm_readv(
      syscalls::getpid(), std::span<char>(value), address);
  if (!n.ok()) return ErrnoToErrorName(StatusToErrno(n.status()));
  return absl::StrCat("ok ", *n);
}

TEST(ProcessVmReadvFactsTest, NothingReadableThereIsEfault) {
  ASSERT_OK_AND_ASSIGN(
      void *page,
      syscalls::mmap(nullptr, kVmPageBytes, PROT_NONE,
                     MAP_PRIVATE | MAP_ANONYMOUS, FileDescriptor(), 0));
  EXPECT_EQ(ReadFourAt(reinterpret_cast<uint64_t>(page)), "EFAULT")
      << "a PROT_NONE page";
  // Above every x86-64 user address space (TASK_SIZE_MAX, 2^47 or 2^56:
  // arch/x86/include/asm/page_64_types.h, Linux v7.3-rc7).
  EXPECT_EQ(ReadFourAt(uint64_t{1} << 62), "EFAULT") << "2^62";
  EXPECT_EQ(ReadFourAt(uint64_t{1} << 63), "EFAULT") << "2^63";
  EXPECT_EQ(ReadFourAt(~uint64_t{0}), "EFAULT") << "the last address";
  EXPECT_THAT(syscalls::munmap(page, kVmPageBytes), IsOk());
}

TEST(ProcessVmReadvFactsTest, AReadThatRunsOffTheReadableMemoryIsShort) {
  ASSERT_OK_AND_ASSIGN(
      void *pages,
      syscalls::mmap(nullptr, 2 * kVmPageBytes, PROT_READ | PROT_WRITE,
                     MAP_PRIVATE | MAP_ANONYMOUS, FileDescriptor(), 0));
  std::span<std::byte> bytes =
      SpanOf(static_cast<std::byte *>(pages), 2 * kVmPageBytes);
  std::byte *second = &bytes[kVmPageBytes];
  ASSERT_THAT(syscalls::mmap(second, kVmPageBytes, PROT_NONE,
                             MAP_PRIVATE | MAP_ANONYMOUS | MAP_FIXED,
                             FileDescriptor(), 0)
                  .status(),
              IsOk());
  EXPECT_EQ(ReadFourAt(reinterpret_cast<uint64_t>(second) - 2), "ok 2");
  EXPECT_THAT(syscalls::munmap(pages, 2 * kVmPageBytes), IsOk());
}

// Another process's memory needs ptrace attach access by the real ids
// (PTRACE_MODE_ATTACH_REALCREDS, kernel/ptrace.c:__ptrace_may_access, Linux
// v7.3-rc7): without CAP_SYS_PTRACE a caller of another real uid is refused
// whatever its effective one, and one of another effective uid is not.
TEST(ProcessVmReadvFactsTest, WithoutCapSysPtraceTheRealUidDecides) {
  // The task read is a child of root's without the capability, which its own
  // child may then read only by its uids.
  absl::StatusOr<std::string> answers =
      InChild([]() -> absl::StatusOr<std::string> {
        ASSIGN_OR_RETURN(syscalls::CapabilitySets sets, syscalls::capget());
        sets.effective = Without(sets.effective, CAP_SYS_PTRACE);
        sets.permitted = Without(sets.permitted, CAP_SYS_PTRACE);
        RETURN_IF_ERROR(syscalls::capset(sets));
        pid_t target = syscalls::getpid();
        std::array<char, sizeof(uint32_t)> there = {};
        std::string all;
        for (auto [real, effective] :
             {std::pair<uid_t, uid_t>{0, 0}, {kBobUid, 0}, {0, kBobUid}}) {
          ASSIGN_OR_RETURN(
              std::string answer, InChild([&]() -> absl::StatusOr<std::string> {
                RETURN_IF_ERROR(syscalls::setresuid(real, effective, 0));
                std::array<char, sizeof(uint32_t)> value = {};
                absl::StatusOr<size_t> n = syscalls::process_vm_readv(
                    target, std::span<char>(value),
                    reinterpret_cast<uint64_t>(&there));
                return n.ok() ? absl::StrCat("ok ", *n)
                              : ErrnoToErrorName(StatusToErrno(n.status()));
              }));
          absl::StrAppend(&all, "real ", real, " effective ", effective, ": ",
                          answer, "; ");
        }
        return all;
      });
  EXPECT_THAT(answers, IsOkAndHolds(absl::StrCat(
                           "real 0 effective 0: ok 4; real ", kBobUid,
                           " effective 0: EPERM; real 0 effective ", kBobUid,
                           ": ok 4; ")));
}

TEST(ProcessVmReadvFactsTest, NoSuchTaskIsEsrch) {
  // One above PID_MAX_LIMIT (include/linux/threads.h, 4 * 1024 * 1024 on
  // 64-bit, Linux v7.3-rc7): no task can have it.
  constexpr pid_t kNoTask = (4 * 1024 * 1024) + 1;
  std::array<char, sizeof(uint32_t)> value = {};
  absl::StatusOr<size_t> n = syscalls::process_vm_readv(
      kNoTask, std::span<char>(value), reinterpret_cast<uint64_t>(&value));
  EXPECT_EQ(StatusToErrno(n.status()), ESRCH) << n.status();
}

// ---------------------------------------------------------------------------
// An access ACL's setgid removal through FUSE
//
// Under FUSE_POSIX_ACL the kernel asks, before it sends an ACL's SETXATTR,
// whether the caller is outside the file's group and lacks CAP_FSETID over it
// (in_group_or_capable), as a native set would clear setgid then, and says so
// with FUSE_SETXATTR_ACL_KILL_SGID (fs/fuse/acl.c:fuse_set_acl). The flag
// lives in fuse_setxattr_in's setxattr_flags, which the request carries only
// to a server that granted FUSE_SETXATTR_EXT: to any other the kernel sends
// the old, shorter struct (fs/fuse/xattr.c:fuse_setxattr; all Linux
// v7.3-rc7). dcfs grants FUSE_POSIX_ACL and not FUSE_SETXATTR_EXT (whose flag
// libfuse 3.18.2 would not hand over anyway: lib/fuse_lowlevel.c:
// _do_setxattr), so its backing setxattr has to decide setgid with the
// caller's CAP_FSETID itself (as_caller.h's AsCallerWithCapFsetidOf).
// ---------------------------------------------------------------------------

// The setxattr_flags bit of the removal (include/uapi/linux/fuse.h:
// FUSE_SETXATTR_ACL_KILL_SGID (Linux v7.3-rc7)), as SetxattrRecord prints it.
constexpr std::string_view kAclKillSgid = "setxattr_flags 1";

TEST(FuseAclFactsTest, TheAclKillSgidFlagReachesOnlyAServerWithSetxattrExt) {
  static_assert(FUSE_SETXATTR_ACL_KILL_SGID == 1);
  constexpr std::string_view kAclSet = "SETXATTR system.posix_acl_access";
  for (bool setxattr_ext : {false, true}) {
    SCOPED_TRACE(setxattr_ext ? "with setxattr_ext" : "without setxattr_ext");
    // The served file is of group 2000, which root (group 0) is not in.
    ASSERT_OK_AND_ASSIGN(
        std::unique_ptr<RecordingFuseServer> server,
        RecordingFuseServer::Mount(
            Path(TestTmp(), setxattr_ext ? "acl_ext" : "acl_compat"),
            kAsDcfsMounts,
            {.posix_acl = true,
             .setxattr_ext = setxattr_ext,
             .file_gid = kSharedGroup}));
    std::string file = server->File();
    auto set = [&] { return SetMinimalAcl(file); };
    EXPECT_EQ(ResultWithout(CAP_FSETID, set), "ok");
    EXPECT_EQ(ResultAs(set, std::nullopt), "ok");
    std::string without_fsetid = absl::StrCat(kAclSet, " by 0");
    std::string with_fsetid = without_fsetid;
    if (setxattr_ext) {
      without_fsetid = absl::StrCat(kAclSet, " ", kAclKillSgid, " by 0");
      with_fsetid = absl::StrCat(kAclSet, " setxattr_flags 0 by 0");
    }
    EXPECT_THAT(server->TakeChecked("SETXATTR"),
                ElementsAre(without_fsetid, with_fsetid));
  }
}

// The kernel keeps a file's ACL, and that it has none, until the server drops
// the file's attributes (fs/fuse/inode.c:fuse_reverse_inval_inode's
// forget_all_cached_acls, Linux v6.18): dcfs drops both by the one
// notification.
TEST(FuseAclFactsTest, ADropOfTheAttributesDropsTheAcl) {
  constexpr std::string_view kAcl = "system.posix_acl_access";
  ASSERT_OK_AND_ASSIGN(
      std::unique_ptr<RecordingFuseServer> server,
      RecordingFuseServer::Mount(Path(TestTmp(), "acl_dropped"), kAsDcfsMounts,
                                 {.posix_acl = true}));
  std::string file = server->File();
  auto asked = [&] {
    EXPECT_EQ(Result(BackingGetxattr(file, kAcl, nullptr, 0).status()),
              "ENODATA");
    return server->TakeChecked(kAcl).size();
  };
  EXPECT_EQ(asked(), 1u);
  EXPECT_EQ(asked(), 0u) << "the kernel answers";
  ASSERT_THAT(server->DropAttributes(), IsOk());
  EXPECT_EQ(asked(), 1u);
}

// ---------------------------------------------------------------------------
// What /proc shows of the thread a request comes from
//
// FUSE gives a request the id of the thread it is made in
// (fs/fuse/dev.c:fuse_get_req at v6.18), and /proc shows that
// thread's own credentials, not the ones it acts with (fs/proc/array.c:
// task_state reads the real_cred). For a kernel thread, which acts for
// others with credentials of theirs, /proc shows root's full set, so the
// coming design (F1471) gives a request from one the daemon's capabilities
// instead of reading them: it tells such a thread by the flags field of its
// stat file (fs/proc/array.c:do_task_stat prints task->flags) and by the
// Kthread line of its status file (task_state, from Linux 6.4).
// ---------------------------------------------------------------------------

// From include/linux/sched.h (v6.18 and v7.3-rc7), which no uapi header
// exports.
constexpr uint64_t kPfKthread = 0x00200000;
constexpr uint64_t kPfIoWorker = 0x00000010;

// "<comm> PF_KTHREAD PF_IO_WORKER Kthread:<n>" for thread `tid` of process
// `pid`: its name, those of the two flags its stat file's field 9 has, and
// its status file's Kthread line, or the error that stopped the reading.
std::string ThreadMarks(pid_t pid, pid_t tid) {
  std::string dir = absl::StrCat("/proc/", pid, "/task/", tid);
  absl::StatusOr<std::string> stat = ReadProcFile(Path(dir, "stat"));
  if (!stat.ok()) return Result(stat.status());
  // The name is in parentheses and may hold anything, ") " included, so
  // the fields are counted from the last ')' (proc_pid_stat(5)): the state
  // is field 3, the flags field 9.
  size_t open = stat->find('(');
  size_t close = stat->rfind(')');
  if (open == std::string::npos || close == std::string::npos) return *stat;
  std::vector<std::string_view> fields = absl::StrSplit(
      std::string_view(*stat).substr(close + 1), ' ', absl::SkipEmpty());
  constexpr size_t kFlagsAfterName = 9 - 3;
  uint64_t flags = 0;
  if (fields.size() <= kFlagsAfterName ||
      !absl::SimpleAtoi(fields[kFlagsAfterName], &flags)) {
    return *stat;
  }
  absl::StatusOr<std::string> status = ReadProcFile(Path(dir, "status"));
  if (!status.ok()) return Result(status.status());
  std::string marks = stat->substr(open + 1, close - open - 1);
  if ((flags & kPfKthread) != 0) absl::StrAppend(&marks, " PF_KTHREAD");
  if ((flags & kPfIoWorker) != 0) absl::StrAppend(&marks, " PF_IO_WORKER");
  for (std::string_view line : absl::StrSplit(*status, '\n')) {
    if (absl::ConsumePrefix(&line, "Kthread:")) {
      absl::StrAppend(&marks, " Kthread:", absl::StripAsciiWhitespace(line));
    }
  }
  return marks;
}

TEST(ProcFactsTest, AKernelThreadIsMarkedAndAUserThreadIsNot) {
  // kthreadd is pid 2, the second thread init/main.c:rest_init starts (the
  // guest runs its tests in the first pid namespace).
  constexpr pid_t kKthreadd = 2;
  EXPECT_EQ(ThreadMarks(kKthreadd, kKthreadd), "kthreadd PF_KTHREAD Kthread:1");
  // A thread of this process, as a request's caller is: its name is the
  // process's, which it inherited.
  ASSERT_OK_AND_ASSIGN(std::string name, ReadProcFile("/proc/self/comm"));
  pid_t me = syscalls::getpid();
  std::string mine = std::async(std::launch::async, [me] {
                       return ThreadMarks(me, syscalls::gettid());
                     }).get();
  EXPECT_EQ(mine, absl::StrCat(absl::StripTrailingAsciiWhitespace(name),
                               " Kthread:0"));
}

// RunProgram (bedrock/subprocess.cc) sends a child its input with MSG_DONTWAIT
// after poll reports POLLOUT, and does not handle EAGAIN or EINTR from that
// send. The fact it relies on: on an AF_UNIX stream socket, POLLOUT is
// unix_writable (net/unix/af_unix.c), the socket's allocated memory times four
// within its send buffer, and a send then passes the check for room of
// sock_alloc_send_pskb (net/core/sock.c: sk_wmem_alloc_get(sk) <
// sk->sk_sndbuf) and, never waiting, has no EINTR to give. So a send after
// POLLOUT, of more than the free space, sends part of it. No timer: the reads
// free the space, and each poll is a check with no wait.
TEST(UnixSocketFactsTest, ASendAfterPolloutOfMoreThanTheRoomSendsPartOfIt) {
  ASSERT_OK_AND_ASSIGN(auto pair,
                       syscalls::socketpair(AF_UNIX, SOCK_STREAM, 0));
  // chosen: 64 KiB per send and read, 4 MiB for the last send, which is more
  // than any socket buffer has room for.
  constexpr size_t kChunkBytes = size_t{1} << 16;
  constexpr size_t kBigBytes = size_t{1} << 22;
  std::string chunk(kChunkBytes, 'x');
  // Fill the sender until the kernel says there is no room.
  while (true) {
    absl::StatusOr<size_t> sent = syscalls::send(
        pair.first, chunk.data(), chunk.size(), MSG_DONTWAIT | MSG_NOSIGNAL);
    if (!sent.ok()) {
      ASSERT_EQ(StatusToErrno(sent.status()), EAGAIN);
      break;
    }
  }
  // Read from the peer until poll reports POLLOUT: it does so only after the
  // reads have taken the socket's memory to a quarter of its send buffer.
  std::string sink(kChunkBytes, '\0');
  while (true) {
    ASSERT_OK_AND_ASSIGN(size_t got,
                         BackingRead(pair.second, sink.data(), sink.size()));
    ASSERT_GT(got, 0u);
    std::array<syscalls::PollEntry, 1> entries{
        {{.fd = pair.first, .events = POLLOUT}}};
    ASSERT_OK_AND_ASSIGN(int ready,
                         syscalls::poll(entries, absl::ZeroDuration()));
    if (ready == 1 && (entries[0].revents & POLLOUT) != 0) break;
  }
  std::string big(kBigBytes, 'y');
  ASSERT_OK_AND_ASSIGN(size_t sent,
                       syscalls::send(pair.first, big.data(), big.size(),
                                      MSG_DONTWAIT | MSG_NOSIGNAL));
  EXPECT_GT(sent, 0u);
  EXPECT_LT(sent, big.size());
}

// DirCacheFS::Lseek asks the backing what a negative offset is: ext4 and xfs
// refuse it (fs/iomap/seek.c:iomap_seek_hole and iomap_seek_data), btrfs takes
// it as 0 (fs/btrfs/file.c:find_desired_extent; Linux v7.3-rc7). It asks for a
// hole: for data btrfs answers ENXIO from there, though the file starts with
// some, once that is on the disk (before, it was seen to answer 0).
TEST(LseekFactsTest, ANegativeOffsetIsRefusedOrIsTheStart) {
  std::string path = absl::StrCat(TestTmp(), "/negative_offset");
  ASSERT_OK_AND_ASSIGN(FileDescriptor fd, CreateSparse(path, 0, kPage));
  ASSERT_OK_AND_ASSIGN(struct statfs fs, syscalls::statfs(TestTmp()));
  bool btrfs = static_cast<uint32_t>(fs.f_type) == BTRFS_SUPER_MAGIC;
  auto seek = [&](int whence) -> int64_t {
    absl::StatusOr<off_t> at = BackingLseek(fd, -1, whence);
    return at.ok() ? *at : -StatusToErrno(at.status());
  };
  EXPECT_EQ(seek(kSeekHole), btrfs ? 0 : -ENXIO);
  EXPECT_EQ(seek(kSeekData), -ENXIO) << "of a file that is one hole";
  ASSERT_THAT(BackingPwrite(fd, "x", 1, 0), IsOkAndHolds(1u));
  ASSERT_THAT(BackingFsync(fd), IsOk());
  EXPECT_EQ(seek(kSeekHole), btrfs ? static_cast<int64_t>(kPage) : -ENXIO);
  EXPECT_EQ(seek(kSeekData), -ENXIO) << "of a file that starts with data";
}

// The other wakeup of RunProgram's send (bedrock/subprocess.cc, SendSome): poll
// reports POLLHUP and no POLLOUT when the child has gone while the sender's
// buffer is full. unix_release_sock (net/unix/af_unix.c) sets SHUTDOWN_MASK on
// the peer's socket, and unix_stream_sendmsg checks SEND_SHUTDOWN, answering
// EPIPE, before it asks for room: so a full socket whose peer has closed gives
// EPIPE, never EAGAIN.
TEST(UnixSocketFactsTest, ASendToAClosedPeerOfAFullSocketIsEpipeNotEagain) {
  ASSERT_OK_AND_ASSIGN(auto pair,
                       syscalls::socketpair(AF_UNIX, SOCK_STREAM, 0));
  // chosen: 64 KiB per send.
  constexpr size_t kChunkBytes = size_t{1} << 16;
  std::string chunk(kChunkBytes, 'x');
  while (true) {
    absl::StatusOr<size_t> sent = syscalls::send(
        pair.first, chunk.data(), chunk.size(), MSG_DONTWAIT | MSG_NOSIGNAL);
    if (!sent.ok()) {
      ASSERT_EQ(StatusToErrno(sent.status()), EAGAIN);
      break;
    }
  }
  ASSERT_THAT(pair.second.Close(), IsOk());
  absl::StatusOr<size_t> sent = syscalls::send(
      pair.first, chunk.data(), chunk.size(), MSG_DONTWAIT | MSG_NOSIGNAL);
  ASSERT_FALSE(sent.ok());
  EXPECT_EQ(StatusToErrno(sent.status()), EPIPE);
}

}  // namespace
}  // namespace dcfs
