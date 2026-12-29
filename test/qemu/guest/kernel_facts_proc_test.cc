// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
// What /proc shows of a process and of a mount, and what the kernel makes of
// an exec, an exit and a mount's options, where dcfs reads or relies on it
// (dcfs/mount_holders.cc, proc_status.h, mounts_below.cc, mount_dcfs.cc,
// main.cc, fusectl.h, syscalls.h). No dcfs. Read at Linux v6.12, v6.18 and
// v7.3-rc7, and run on each.

// No proof: tried crux-llvm and TLA+, which cannot execute the Linux kernel's
// procfs, sysfs and VFS readlink paths; only running the calls shows it.
#include <fcntl.h>
#include <linux/capability.h>
#include <linux/limits.h>
#include <linux/mount.h>
#include <linux/stat.h>
#include <sched.h>
// include-cleaner looks for the SIG* macros in <signal.h>, not <csignal>.
// NOLINTNEXTLINE(modernize-deprecated-headers): the macros' header
#include <signal.h>
#include <sys/mount.h>  // IWYU pragma: keep (MS_* macros)
#include <sys/statfs.h>
#include <sys/wait.h>
#include <unistd.h>

#include <array>
#include <cerrno>
#include <cstddef>
#include <cstdint>
#include <initializer_list>
#include <span>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

#include "absl/algorithm/container.h"
#include "absl/status/status.h"
#include "absl/status/status_macros.h"
#include "absl/status/status_matchers.h"
#include "absl/status/statusor.h"
#include "absl/strings/ascii.h"
#include "absl/strings/match.h"
#include "absl/strings/numbers.h"
#include "absl/strings/str_cat.h"
#include "absl/strings/str_join.h"
#include "absl/strings/str_split.h"
#include "bedrock/backing_syscalls.h"
#include "bedrock/capability_set.h"
#include "bedrock/dirents.h"
#include "bedrock/fd.h"
#include "bedrock/status.h"
#include "bedrock/syscalls.h"
#include "bedrock/syscalls_process.h"
#include "bedrock/testonly/assert_ok_and_assign.h"
#include "bedrock/testonly/files.h"
#include "gmock/gmock.h"
#include "gtest/gtest.h"
#include "test/qemu/guest/guest.h"

namespace dcfs {
namespace {

using ::absl_testing::IsOk;
using ::absl_testing::IsOkAndHolds;
using ::testing::ElementsAre;
using ::testing::HasSubstr;
using ::testing::StartsWith;
using ::testing::UnorderedElementsAreArray;

std::string ErrorName(const absl::Status &status) {
  return status.ok() ? "ok" : ErrnoToErrorName(StatusToErrno(status));
}

// ---------------------------------------------------------------------------
// A process that ends
// ---------------------------------------------------------------------------

// A maps file opened before its process ended and was reaped reads ESRCH
// (fs/proc/task_mmu.c:m_start).
TEST(ProcessEndFactsTest, TheMapsOfAReapedProcessReadEsrch) {
  ASSERT_OK_AND_ASSIGN(pid_t pid, syscalls::fork());
  if (pid == 0) {
    while (true) LogIfFailed(syscalls::pause(), "the child waits again");
  }
  absl::StatusOr<FileDescriptor> maps = BackingOpenat(
      DirFd::kCwd, absl::StrCat("/proc/", pid, "/maps"), O_RDONLY);
  EXPECT_THAT(syscalls::kill(pid, SIGKILL), IsOk());
  ASSERT_THAT(syscalls::waitpid(pid, nullptr, 0), IsOkAndHolds(pid));
  ASSERT_THAT(maps, IsOk());
  char byte = 0;
  EXPECT_EQ(ErrorName(BackingRead(*maps, &byte, 1).status()), "ESRCH");
}

// The mountinfo of a process that has exited and is not reaped is EINVAL at
// its open: it has no namespaces (fs/proc_namespace.c:mounts_open_common).
TEST(ProcessEndFactsTest, TheMountinfoOfAZombieIsEinval) {
  ASSERT_OK_AND_ASSIGN(pid_t pid, syscalls::fork());
  if (pid == 0) syscalls::_exit(0);
  ASSERT_THAT(syscalls::waitid(pid, WEXITED | WNOWAIT), IsOk());
  absl::StatusOr<FileDescriptor> mountinfo = BackingOpenat(
      DirFd::kCwd, absl::StrCat("/proc/", pid, "/mountinfo"), O_RDONLY);
  EXPECT_THAT(syscalls::waitpid(pid, nullptr, 0), IsOkAndHolds(pid));
  EXPECT_EQ(ErrorName(mountinfo.status()), "EINVAL");
}

// The parent gets the low eight bits of an exit status
// (kernel/exit.c:exit_group).
TEST(ProcessEndFactsTest, AnExitStatusIsEightBits) {
  constexpr int kLow = 7;
  constexpr int kAbove = 256;
  ASSERT_OK_AND_ASSIGN(pid_t pid, syscalls::fork());
  if (pid == 0) syscalls::_exit(kAbove + kLow);
  int ended = 0;
  ASSERT_THAT(syscalls::waitpid(pid, &ended, 0), IsOkAndHolds(pid));
  EXPECT_TRUE(WIFEXITED(ended));
  EXPECT_EQ(WEXITSTATUS(ended), kLow);
}

// A program started with no arguments at all has one, the empty string
// (fs/exec.c:do_execveat_common): busybox, which takes its applet's name from
// it, finds none of that name.
TEST(ExecFactsTest, AProgramStartedWithNoArgumentsHasAnEmptyOne) {
  std::string path = absl::StrCat(TestTmp(), "/no_arguments");
  ASSERT_OK_AND_ASSIGN(
      FileDescriptor out,
      BackingOpenat(DirFd::kCwd, path, O_WRONLY | O_CREAT | O_EXCL, 0600));
  ASSERT_OK_AND_ASSIGN(pid_t pid, syscalls::fork());
  if (pid == 0) {
    if (syscalls::dup2(out, STDERR_FILENO).ok()) {
      // Returns only if the exec failed.
      LogIfFailed(syscalls::execv("/bin/busybox", {}), "the test");
    }
    syscalls::_exit(1);
  }
  int ended = 0;
  ASSERT_THAT(syscalls::waitpid(pid, &ended, 0), IsOkAndHolds(pid));
  EXPECT_TRUE(WIFEXITED(ended)) << ended;
  EXPECT_THAT(ReadFileToString(path),
              IsOkAndHolds(StartsWith(": applet not found")));
}

// A close(2) of a mount's /dev/fuse has no error to give, nor has one of
// /dev/null: neither has a flush (fs/fuse/dev.c:fuse_dev_operations,
// drivers/char/mem.c:null_fops).
TEST(CloseFactsTest, AFuseDeviceAndDevNullCloseWithNoError) {
  std::string mountpoint = absl::StrCat(TestTmp(), "/closed");
  ASSERT_THAT(Mkdir(mountpoint), IsOk());
  ASSERT_OK_AND_ASSIGN(FileDescriptor device,
                       BackingOpenat(DirFd::kCwd, "/dev/fuse", O_RDWR));
  std::string data = FuseMountData(device);
  ASSERT_THAT(BackingMount("closed", mountpoint, "fuse", 0, data.c_str()),
              IsOk());
  EXPECT_THAT(syscalls::close(std::move(device)), IsOk());
  EXPECT_THAT(BackingUmount2(mountpoint, 0), IsOk());
  ASSERT_OK_AND_ASSIGN(FileDescriptor null,
                       BackingOpenat(DirFd::kCwd, "/dev/null", O_RDWR));
  EXPECT_THAT(syscalls::close(std::move(null)), IsOk());
}

// How long the kernel keeps a lazytime access time in memory where nobody set
// it, in seconds (fs/fs-writeback.c:dirtytime_expire_interval). The other two
// periods of its writeback the guest's init sets: noisy_kernel_test reads the
// kernel's own.
TEST(WritebackFactsTest, ALazyAccessTimeIsWrittenAfterHalfADay) {
  EXPECT_THAT(ReadFileToString("/proc/sys/vm/dirtytime_expire_seconds"),
              IsOkAndHolds("43200\n"));
}

// ---------------------------------------------------------------------------
// /proc/PID/status
// ---------------------------------------------------------------------------

// The lines of this process's status file that start with one of `names`.
absl::StatusOr<std::string> StatusLines(
    std::initializer_list<std::string_view> names) {
  ASSIGN_OR_RETURN(std::string status, ReadFileToString("/proc/self/status"));
  std::vector<std::string_view> found;
  for (std::string_view line : absl::StrSplit(status, '\n')) {
    if (absl::c_any_of(names, [&](std::string_view name) {
          return absl::StartsWith(line, name);
        })) {
      found.push_back(line);
    }
  }
  return absl::StrJoin(found, "\n");
}

// "Uid:" has the real, effective, saved and filesystem uid, "Groups:" the
// supplementary groups, both in decimal, and "CapEff:" the effective
// capabilities in 16 hex digits (fs/proc/array.c:task_state, task_cap).
TEST(StatusFactsTest, AStatusShowsUidsGroupsAndCapabilities) {
  constexpr gid_t kLowGroup = 5;
  constexpr uid_t kFsUid = 3;
  EXPECT_THAT(InChild([]() -> absl::StatusOr<std::string> {
                std::vector<gid_t> groups = {kSharedGroup, kLowGroup};
                RETURN_IF_ERROR(syscalls::setgroups(groups));
                RETURN_IF_ERROR(syscalls::setresuid(kAliceUid, 0, kBobUid));
                RETURN_IF_ERROR(syscalls::setfsuid(kFsUid));
                ASSIGN_OR_RETURN(syscalls::CapabilitySets sets,
                                 syscalls::capget());
                sets.effective = CapabilitySet();
                sets.effective.Add(CAP_KILL);
                RETURN_IF_ERROR(syscalls::capset(sets));
                return StatusLines({"Uid:", "Groups:", "CapEff:"});
              }),
              IsOkAndHolds("Uid:\t1000\t0\t1001\t3\n"
                           "Groups:\t5 2000 \n"
                           "CapEff:\t0000000000000020"));
}

// "NSpid:" has the pid in the namespace of the /proc read, then in each
// namespace down to the process's own (fs/proc/array.c:task_state): the first
// process of a new one is 1 there.
TEST(StatusFactsTest, NspidHasAPidForEachNamespace) {
  ASSERT_OK_AND_ASSIGN(
      std::string lines, InChild([]() -> absl::StatusOr<std::string> {
        RETURN_IF_ERROR(syscalls::unshare(CLONE_NEWPID));
        return InChild([] { return StatusLines({"Pid:", "NSpid:"}); });
      }));
  std::vector<std::string> pid_and_nspid = absl::StrSplit(lines, '\n');
  ASSERT_EQ(pid_and_nspid.size(), 2u) << lines;
  EXPECT_EQ(pid_and_nspid[1],
            absl::StrCat("NSpid", pid_and_nspid[0].substr(3), "\t1"));
}

// clone3(2)'s set_tid names the pid in the child's own namespace first, then
// in each one above (kernel/pid.c:alloc_pid): the first process of a new
// namespace is 1 there, and at the pid asked for to its parent.
TEST(Clone3FactsTest, SetTidNamesTheInnermostNamespaceFirst) {
  ASSERT_OK_AND_ASSIGN(std::string pid_max,
                       ReadFileToString("/proc/sys/kernel/pid_max"));
  pid_t max = 0;
  ASSERT_TRUE(absl::SimpleAtoi(absl::StripAsciiWhitespace(pid_max), &max));
  EXPECT_THAT(InChild([&]() -> absl::StatusOr<std::string> {
                RETURN_IF_ERROR(syscalls::unshare(CLONE_NEWPID));
                // Down from the highest, past those taken.
                for (pid_t outer = max - 1; outer > 1; --outer) {
                  std::vector<pid_t> set_tid = {1, outer};
                  absl::StatusOr<pid_t> pid = syscalls::clone3(set_tid);
                  if (StatusToErrno(pid.status()) == EEXIST) continue;
                  RETURN_IF_ERROR(pid.status());
                  if (*pid == 0)
                    syscalls::_exit(syscalls::getpid() == 1 ? 0 : 1);
                  int ended = 0;
                  RETURN_IF_ERROR(syscalls::waitpid(*pid, &ended, 0).status());
                  return absl::StrCat(*pid == outer ? "as asked" : "another",
                                      ", ended ", ended);
                }
                return "no pid is free";
              }),
              IsOkAndHolds("as asked, ended 0"));
}

// A record of getdents64(2) has the entry's inode number and its name where
// syscalls::linux_dirent64 has them (include/linux/dirent.h).
TEST(DirentFactsTest, ARecordHasTheInodeNumberAndTheName) {
  std::string path = absl::StrCat(TestTmp(), "/listed");
  ASSERT_THAT(Mkdir(path), IsOk());
  ASSERT_THAT(Mkdir(absl::StrCat(path, "/a")), IsOk());
  ASSERT_THAT(WriteFile(absl::StrCat(path, "/longer name")), IsOk());
  ASSERT_OK_AND_ASSIGN(
      FileDescriptor dir,
      BackingOpenat(DirFd::kCwd, path, O_RDONLY | O_DIRECTORY));
  constexpr size_t kRoom = 4096;
  std::vector<char> records(kRoom);
  ASSERT_OK_AND_ASSIGN(auto size,
                       BackingGetdents64(dir, records.data(), records.size()));
  std::vector<std::pair<std::string, uint64_t>> listed;
  ASSERT_THAT(ForEachDirent(std::span<const char>(records).first(
                                static_cast<size_t>(size)),
                            [&](uint64_t ino, std::string_view name) {
                              listed.emplace_back(name, ino);
                            }),
              IsOk());
  std::vector<std::pair<std::string, uint64_t>> wanted;
  for (std::string_view name : {"a", "longer name"}) {
    ASSERT_OK_AND_ASSIGN(struct stat st, BackingFstatat(dir, name));
    wanted.emplace_back(name, st.st_ino);
  }
  EXPECT_THAT(listed, UnorderedElementsAreArray(wanted));
}

// ---------------------------------------------------------------------------
// mountinfo and a mount's options
// ---------------------------------------------------------------------------

// A mountinfo line (fs/proc_namespace.c:show_mountinfo): the first field is
// statx(2)'s STATX_MNT_ID and the fifth the mountpoint; optional fields, such
// as a shared mount's, end at a "-"; after it come the type, with its subtype
// (show_type), the source, and the super options.
TEST(MountinfoFactsTest, ALineHasTheIdTheTypeAndTheSource) {
  std::string mountpoint = absl::StrCat(TestTmp(), "/subtype");
  ASSERT_THAT(Mkdir(mountpoint), IsOk());
  // Never served: what follows sends no request.
  ASSERT_OK_AND_ASSIGN(FileDescriptor device,
                       BackingOpenat(DirFd::kCwd, "/dev/fuse", O_RDWR));
  std::string data = FuseMountData(device);
  ASSERT_THAT(
      BackingMount("the-source", mountpoint, "fuse.facts", 0, data.c_str()),
      IsOk());
  ASSERT_THAT(BackingMount(nullptr, mountpoint, nullptr, MS_SHARED, nullptr),
              IsOk());
  ASSERT_OK_AND_ASSIGN(
      struct statx stx,
      BackingStatx(DirFd::kCwd, mountpoint, AT_STATX_DONT_SYNC, STATX_MNT_ID));
  ASSERT_OK_AND_ASSIGN(std::string mountinfo,
                       ReadFileToString("/proc/self/mountinfo"));
  EXPECT_THAT(BackingUmount2(mountpoint, 0), IsOk());
  constexpr size_t kMountPoint = 4;
  constexpr size_t kOptionalFields = 6;
  std::vector<std::string> fields;
  for (std::string_view line : absl::StrSplit(mountinfo, '\n')) {
    std::vector<std::string> of_line = absl::StrSplit(line, ' ');
    if (of_line.size() > kOptionalFields &&
        of_line[kMountPoint] == mountpoint) {
      fields = of_line;
    }
  }
  ASSERT_GT(fields.size(), kOptionalFields) << mountinfo;
  EXPECT_EQ(fields[0], absl::StrCat(stx.stx_mnt_id));
  std::span<std::string> rest = std::span(fields).subspan(kOptionalFields);
  EXPECT_THAT(rest, ElementsAre(StartsWith("shared:"), "-", "fuse.facts",
                                "the-source", StartsWith("rw,")));
}

// Of ro and rw the last one given wins (fs/fs_context.c:vfs_parse_sb_flag).
TEST(MountOptionsFactsTest, TheLastOfRoAndRwWins) {
  std::vector<std::string> shown;
  for (const std::vector<std::string_view> &keys :
       {std::vector<std::string_view>{"ro", "rw"}, {"rw", "ro"}}) {
    ASSERT_OK_AND_ASSIGN(FileDescriptor context, syscalls::fsopen("tmpfs", 0));
    for (std::string_view key : keys) {
      ASSERT_THAT(syscalls::fsconfig(context, FSCONFIG_SET_FLAG, key), IsOk());
    }
    ASSERT_THAT(syscalls::fsconfig(context, FSCONFIG_CMD_CREATE), IsOk());
    ASSERT_OK_AND_ASSIGN(FileDescriptor mount,
                         syscalls::fsmount(context, 0, 0));
    ASSERT_OK_AND_ASSIGN(struct statfs fs, BackingFstatfs(mount));
    shown.emplace_back((fs.f_flags & ST_RDONLY) != 0 ? "ro" : "rw");
  }
  EXPECT_THAT(shown, ElementsAre("rw", "ro"));
}

// fusectl is made in the initial user namespace alone, tmpfs in any
// (fs/super.c:mount_capable, FS_USERNS_MOUNT): a root of its own user and mount
// namespace gets EPERM.
TEST(MountOptionsFactsTest, FusectlNeedsTheInitialUserNamespace) {
  EXPECT_THAT(
      InChild([]() -> absl::StatusOr<std::string> {
        RETURN_IF_ERROR(syscalls::unshare(CLONE_NEWUSER | CLONE_NEWNS));
        std::vector<std::string> answers;
        for (std::string_view type : {"fusectl", "tmpfs"}) {
          ASSIGN_OR_RETURN(FileDescriptor context, syscalls::fsopen(type, 0));
          answers.push_back(
              ErrorName(syscalls::fsconfig(context, FSCONFIG_CMD_CREATE)));
        }
        return absl::StrJoin(answers, ", ");
      }),
      IsOkAndHolds("EPERM, ok"));
}

// A symlink's target is less than PATH_MAX bytes (fs/namei.c:getname), so a
// buffer of PATH_MAX holds any that symlink(2) made.
TEST(SymlinkFactsTest, ATargetIsShorterThanPathMax) {
  std::string link = absl::StrCat(TestTmp(), "/long_link");
  std::string longest(PATH_MAX - 1, 't');
  EXPECT_EQ(ErrorName(syscalls::symlink(absl::StrCat(longest, "t"), link)),
            "ENAMETOOLONG");
  ASSERT_THAT(syscalls::symlink(longest, link), IsOk());
  EXPECT_THAT(syscalls::readlink(link), IsOkAndHolds(longest));
}

// readlink_copy (fs/namei.c) truncates a symlink's target to the caller's
// buffer with no cap of its own, so a buffer of size + 1 fills iff the target
// is longer than size. Procfs and sysfs links report i_size 0
// (fs/proc/self.c, fs/proc/base.c, fs/kernfs/inode.c) and return less than
// PATH_MAX bytes (fs/proc/base.c:do_proc_readlink, fs/kernfs/symlink.c), so
// dcfs/backing.cc:ReadLinkAt's PATH_MAX buffer never fills for them.
TEST(SymlinkFactsTest, ReadlinkTruncatesAndVirtualLinksReportZeroSize) {
  std::string link = absl::StrCat(TestTmp(), "/trunc_link");
  constexpr std::string_view kTarget = "target";
  ASSERT_THAT(syscalls::symlink(kTarget, link), IsOk());
  ASSERT_OK_AND_ASSIGN(FileDescriptor link_fd,
                       BackingOpenat(DirFd::kCwd, link, O_PATH | O_NOFOLLOW));
  ASSERT_OK_AND_ASSIGN(
      struct statx link_stx,
      BackingStatx(link_fd, "", AT_EMPTY_PATH, STATX_BASIC_STATS));
  EXPECT_EQ(link_stx.stx_size, kTarget.size());
  // chosen: shorter than kTarget.size(), to observe truncation.
  constexpr size_t kShortBuf = 4;
  std::array<char, kShortBuf> short_buf = {};
  ASSERT_OK_AND_ASSIGN(
      size_t short_len,
      BackingReadlinkat(link_fd, "", short_buf.data(), short_buf.size()));
  EXPECT_EQ(short_len, kShortBuf);
  EXPECT_EQ(std::string_view(short_buf.data(), short_len),
            kTarget.substr(0, kShortBuf));
  std::array<char, kTarget.size() + 1> fit_buf = {};
  ASSERT_OK_AND_ASSIGN(
      size_t fit_len,
      BackingReadlinkat(link_fd, "", fit_buf.data(), fit_buf.size()));
  EXPECT_EQ(std::string_view(fit_buf.data(), fit_len), kTarget);

  auto check_virtual = [](std::string_view path,
                          std::string_view expected_substr) {
    SCOPED_TRACE(path);
    ASSERT_OK_AND_ASSIGN(struct statx stx,
                         BackingStatx(DirFd::kCwd, path, AT_SYMLINK_NOFOLLOW,
                                      STATX_BASIC_STATS));
    EXPECT_EQ(stx.stx_size, 0u);
    std::array<char, PATH_MAX> buf = {};
    ASSERT_OK_AND_ASSIGN(
        size_t n, BackingReadlinkat(DirFd::kCwd, path, buf.data(), buf.size()));
    EXPECT_GT(n, 0u);
    EXPECT_LT(n, static_cast<size_t>(PATH_MAX));
    EXPECT_THAT(std::string(buf.data(), n), HasSubstr(expected_substr));
  };
  check_virtual("/proc/self", absl::StrCat(syscalls::getpid()));
  // /proc/self/cwd is instantiated by fs/proc/base.c:proc_pident_instantiate
  // (no i_size) and read by do_proc_readlink.
  check_virtual("/proc/self/cwd", "/");
  // /dev/null is char 1:3; its sysfs link is a kernfs symlink.
  check_virtual("/sys/dev/char/1:3", "null");
}

}  // namespace
}  // namespace dcfs
