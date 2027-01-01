// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
// After startup the daemon holds no path
// (docs/rules/design/fds-never-paths.md). The shipped daemon runs under
// strace from its start, a workload goes through the mount, and no syscall
// after its mount(2) may resolve a path from the current directory or from /
// (PathUsesAfterMount). strace sees what SQLite and glibc do too;
// seccomp in log mode cannot read a path argument (seccomp(2): a filter sees
// registers, not the memory they point to). The canned-log tests check the
// verdict: each wrong reading of a line must come out the other way.

#include <fcntl.h>
#include <linux/fs.h>  // FS_IOC_*
#include <sched.h>     // CLONE_NEWNS
// include-cleaner looks for RENAME_* in <stdio.h>, not <cstdio>.
// NOLINTNEXTLINE(modernize-deprecated-headers): the macros' header
#include <stdio.h>
// include-cleaner looks for WIFEXITED in <stdlib.h>, not <cstdlib>.
// NOLINTNEXTLINE(modernize-deprecated-headers): the macro's header
#include <stdlib.h>
#include <sys/mount.h>  // IWYU pragma: keep (MNT_DETACH)
#include <sys/poll.h>
#include <sys/socket.h>
#include <sys/stat.h>
#include <sys/types.h>
#include <sys/un.h>
#include <unistd.h>  // IWYU pragma: keep (STDERR_FILENO)

#include <array>
#include <cerrno>
#include <csignal>
#include <cstdint>
#include <ctime>
#include <memory>
#include <optional>
#include <span>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

#include "absl/cleanup/cleanup.h"
#include "absl/log/log.h"
#include "absl/status/status.h"
#include "absl/status/status_macros.h"
#include "absl/status/status_matchers.h"
#include "absl/strings/ascii.h"
#include "absl/strings/match.h"
#include "absl/strings/numbers.h"
#include "absl/strings/str_cat.h"
#include "absl/strings/str_join.h"
#include "absl/strings/str_split.h"
#include "bedrock/backing_syscalls.h"
#include "bedrock/fd.h"
#include "bedrock/ioctl_requests.h"  // IWYU pragma: keep
#include "bedrock/proc_file.h"
#include "bedrock/status.h"
#include "bedrock/subprocess.h"
#include "bedrock/syscalls.h"
#include "bedrock/syscalls_process.h"
#include "bedrock/testonly/assert_ok_and_assign.h"
#include "bedrock/testonly/files.h"
#include "dcfs/exit_status.h"
#include "dcfs/mount_dcfs.h"
#include "gmock/gmock.h"
#include "gtest/gtest.h"
#include "test/qemu/guest/dcfs_mount.h"
#include "test/qemu/guest/guest.h"
#include "test/qemu/guest/path_syscalls.h"

namespace dcfs {
namespace {

using ::absl_testing::IsOk;
using ::absl_testing::IsOkAndHolds;
using ::absl_testing::StatusIs;
using ::testing::AllOf;
using ::testing::ElementsAre;
using ::testing::ElementsAreArray;
using ::testing::HasSubstr;
using ::testing::IsEmpty;
using ::testing::StartsWith;

// The successful mount(2) that the log's verdict starts after, as strace -f
// -o prints the daemon's FUSE mount (main.cc, MountFuse).
constexpr std::string_view kMountLine =
    "7 mount(\"dcfs\", \"/mnt\", \"fuse.dcfs\", MS_NOSUID|MS_NODEV, "
    "\"fd=5,rootmode=40000,user_id=0,group_id=0\") = 0";

absl::StatusOr<std::vector<std::string>> Uses(
    std::vector<std::string_view> after) {
  std::vector<std::string_view> lines = {
      "7 openat(AT_FDCWD, \"/src\", O_RDONLY|O_CLOEXEC|O_DIRECTORY) = 3",
      kMountLine};
  lines.insert(lines.end(), after.begin(), after.end());
  return PathUsesAfterMount(absl::StrJoin(lines, "\n"));
}

TEST(PathUsesAfterMountTest, StartupPathsBeforeTheMountAreNotUses) {
  EXPECT_THAT(Uses({}), IsOkAndHolds(IsEmpty()));
}

TEST(PathUsesAfterMountTest, ALogWithoutASuccessfulMountIsAnError) {
  EXPECT_THAT(PathUsesAfterMount(
                  "7 openat(AT_FDCWD, \"/src\", O_RDONLY) = 3\n"
                  "7 mount(\"dcfs\", \"/mnt\", \"fuse.dcfs\", 0, \"\") = -1 "
                  "EPERM (Operation not permitted)\n"),
              StatusIs(absl::StatusCode::kFailedPrecondition));
}

// A mount(2) that only makes mounts private (CloneSource's, before
// the FUSE mount) mounts nothing: the paths after it are still startup's.
TEST(PathUsesAfterMountTest, APropagationChangeIsNotTheMount) {
  EXPECT_THAT(
      PathUsesAfterMount(
          "8 mount(NULL, \"/\", NULL, MS_REC|MS_PRIVATE, NULL) = 0\n"
          "8 openat(AT_FDCWD, \"/src\", O_RDONLY|O_PATH|O_DIRECTORY) = 4\n"
          "7 openat(AT_FDCWD, \"/cache/dcfs.db\", O_RDWR) = 5\n"),
      StatusIs(absl::StatusCode::kFailedPrecondition));
  EXPECT_THAT(PathUsesAfterMount(absl::StrCat(
                  "8 mount(NULL, \"/\", NULL, MS_REC|MS_PRIVATE, NULL) = 0\n"
                  "8 openat(AT_FDCWD, \"/src\", O_RDONLY|O_PATH) = 4\n",
                  kMountLine, "\n")),
              IsOkAndHolds(IsEmpty()));
  // A bind has no type either, and mounts something.
  EXPECT_THAT(PathUsesAfterMount(
                  "8 mount(\"/src\", \"/mnt\", NULL, MS_BIND, NULL) = 0\n"
                  "8 openat(AT_FDCWD, \"/src\", O_RDONLY|O_PATH) = 4\n"),
              IsOkAndHolds(ElementsAre(HasSubstr("\"/src\""))));
}

TEST(PathUsesAfterMountTest, APathFromTheCurrentDirectoryOrRootIsAUse) {
  for (std::string_view line : {
           "8 openat(AT_FDCWD, \"/proc/9/task/9/status\", O_RDONLY) = 4",
           "8 openat(AT_FDCWD, \"relative\", O_RDONLY) = 4",
           "8 openat(5, \"/etc/absolute\", O_RDONLY) = 4",
           "8 newfstatat(AT_FDCWD, \"/proc/self/ns/user\", {st_mode=0}, 0) = 0",
           "8 stat(\"/proc/self/ns/user\", {st_mode=0}) = 0",
           "8 unlink(\"relative\") = 0",
           R"x(8 renameat2(5, "a", AT_FDCWD, "b", 0) = 0)x",
           R"x(8 linkat(5, "a", 6, "/abs", 0) = 0)x",
           R"x(8 symlinkat("target", AT_FDCWD, "link") = 0)x",
           "8 mkdir(\"/run/dcfs\", 0700) = 0",
           R"x(8 getxattr("/proc/self/fd/7/x", "user.a", NULL, 0) = 1)x",
           "8 openat(AT_FDCWD, \"/proc/self/fdinfo/7\", O_RDONLY) = 4",
           "8 quotactl(0x80000400, \"/proc/self/fd/9/x\", 0, NULL) = 0",
           R"x(8 fsconfig(9, FSCONFIG_SET_PATH, "d", "r", AT_FDCWD) = 0)x",
           "[pid 8] openat(AT_FDCWD, \"/x\", O_RDONLY <unfinished ...>",
       }) {
    EXPECT_THAT(Uses({line}), IsOkAndHolds(ElementsAre(line)));
  }
}

// A socket address that is an AF_UNIX path is resolved as a file name is
// (unix(7)), whichever call takes it; an abstract or unnamed one, the magic
// link of a descriptor, another family's, and a call on a connected socket,
// which takes none, are not.
TEST(PathUsesAfterMountTest, AUnixSocketPathIsAUse) {
  std::vector<std::string_view> paths = {
      R"x(8 connect(3, {sa_family=AF_UNIX, sun_path="/dev/log"}, 110) = 0)x",
      R"x(8 bind(3, {sa_family=AF_UNIX, sun_path="sock"}, 110) = 0)x",
      R"x(8 sendto(3, "x", 1, MSG_NOSIGNAL, {sa_family=AF_UNIX, sun_path="/run/x"}, 110) = 1)x",
      R"x(8 sendmsg(3, {msg_name={sa_family=AF_UNIX, sun_path="/run/n"}, msg_namelen=110, msg_iov=[{iov_base="x", iov_len=1}], msg_iovlen=1, msg_controllen=0, msg_flags=0}, 0) = 1)x",
      R"x(8 sendmmsg(3, [{msg_hdr={msg_name={sa_family=AF_UNIX, sun_path="/run/m"}, msg_namelen=110}, msg_len=1}], 1, 0) = 1)x",
      R"x(8 connect(3, {sa_family=AF_UNIX, sun_path="/proc/self/fd/7/log"}, 110) = 0)x",
      // An unnamed address beside a path: the path is still a use.
      R"x(8 sendmmsg(3, [{msg_hdr={msg_name={sa_family=AF_UNIX, sun_path=""}, msg_namelen=3}, msg_len=1}, {msg_hdr={msg_name={sa_family=AF_UNIX, sun_path="/run/m2"}, msg_namelen=110}, msg_len=1}], 2, 0) = 2)x",
  };
  std::vector<std::string_view> none = {
      R"x(8 bind(3, {sa_family=AF_UNIX, sun_path=@"abstract"}, 11) = 0)x",
      R"x(8 bind(3, {sa_family=AF_UNIX}, 2) = 0)x",
      R"x(8 connect(3, {sa_family=AF_UNIX, sun_path="/proc/self/fd/7"}, 110) = 0)x",
      R"x(8 connect(3, {sa_family=AF_UNIX, sun_path=""}, 3) = -1 ENOENT)x",
      R"x(8 connect(4, {sa_family=AF_INET, sin_port=htons(53), sin_addr=inet_addr("10.0.0.1")}, 16) = 0)x",
      R"x(8 sendto(3, "x", 1, MSG_NOSIGNAL, NULL, 0) = -1 ECONNREFUSED (Connection refused))x",
  };
  std::vector<std::string_view> all = paths;
  all.insert(all.end(), none.begin(), none.end());
  EXPECT_THAT(Uses(all), IsOkAndHolds(ElementsAreArray(paths)));
}

TEST(PathUsesAfterMountTest, DescriptorsAndTheirMagicLinksAreNotUses) {
  EXPECT_THAT(
      Uses({
          "8 openat(5, \"child\", O_RDONLY|O_NOFOLLOW) = 4",
          "8 newfstatat(5, \"\", {st_mode=0}, AT_EMPTY_PATH) = 0",
          "8 statx(4, \"\", AT_EMPTY_PATH, STATX_ALL, {stx_mask=0}) = 0",
          "8 openat(AT_FDCWD, \"/proc/self/fd/7\", O_RDONLY) = 4",
          "8 getxattr(\"/proc/self/fd/7\", \"user.a\", NULL, 0) = 1",
          "8 fchmodat(AT_FDCWD, \"/proc/self/fd/12\", 0644) = 0",
          "8 quotactl(0x80000400, \"/proc/self/fd/9\", 0, NULL) = 0",
          "8 fsconfig(9, FSCONFIG_CMD_CREATE, NULL, NULL, 0) = 0",
          R"x(8 fsconfig(9, FSCONFIG_SET_PATH, "dir", "below", 5) = 0)x",
          "8 utimensat(4, NULL, [UTIME_NOW, UTIME_NOW], 0) = 0",
          "8 symlinkat(\"/abs/target\", 5, \"link\") = 0",
          "8 renameat2(5, \"a\", 6, \"b\", RENAME_NOREPLACE) = 0",
          "8 <... openat resumed>) = 4",
          "--- SIGCHLD {si_signo=SIGCHLD} ---",
          "+++ exited with 0 +++",
          "",
      }),
      IsOkAndHolds(IsEmpty()));
}

TEST(PathUsesAfterMountTest, ACommaInsideAStringDoesNotMoveTheArguments) {
  EXPECT_THAT(Uses({"8 openat(5, \"a,b\", O_RDONLY) = 4",
                    "8 renameat2(5, \"x,\\\"y\", 6, \"/z\", 0) = 0"}),
              IsOkAndHolds(ElementsAre(
                  "8 renameat2(5, \"x,\\\"y\", 6, \"/z\", 0) = 0")));
}

// The clone of the mount and the way back out of the namespace it was made in
// (MountFuse) belong to the mount, right after it and once; anywhere else, or
// to another directory, they are uses.
TEST(PathUsesAfterMountTest, LeavingTheMountsNamespaceIsNotAUse) {
  constexpr std::string_view kClone =
      "7 open_tree(AT_FDCWD, \"/mnt\", OPEN_TREE_CLONE|OPEN_TREE_CLOEXEC) = 6";
  constexpr std::string_view kBack = "7 chroot(\".\") = 0";
  constexpr std::string_view kElsewhere = "7 chroot(\"/x\") = 0";
  EXPECT_THAT(Uses({kClone, kBack}), IsOkAndHolds(IsEmpty()));
  EXPECT_THAT(Uses({kClone, kBack, kClone, kBack}),
              IsOkAndHolds(ElementsAre(kClone, kBack)));
  EXPECT_THAT(Uses({kBack}), IsOkAndHolds(ElementsAre(kBack)));
  EXPECT_THAT(Uses({kClone, kElsewhere}),
              IsOkAndHolds(ElementsAre(kClone, kElsewhere)));
}

TEST(PathUsesAfterMountTest, AResumedMountStartsTheCheck) {
  EXPECT_THAT(
      PathUsesAfterMount("7 mount(\"dcfs\", \"/mnt\", \"fuse.dcfs\", 0, \"\" "
                         "<unfinished ...>\n"
                         "8 openat(AT_FDCWD, \"/before\", O_RDONLY) = 4\n"
                         "7 <... mount resumed>) = 0\n"
                         "8 openat(AT_FDCWD, \"/after\", O_RDONLY) = 4\n"),
      IsOkAndHolds(
          ElementsAre("8 openat(AT_FDCWD, \"/after\", O_RDONLY) = 4")));
}

TEST(PathUsesAfterMountTest, AnUnknownFileSyscallIsAnError) {
  EXPECT_THAT(Uses({"8 frobnicateat(AT_FDCWD, \"/x\") = 0"}),
              StatusIs(absl::StatusCode::kInternal, HasSubstr("frobnicateat")));
}

TEST(ExplainUsesTest, AKnownFindingExplainsItsLinesWhateverTheNumbers) {
  constexpr KnownFinding kKnown[] = {
      {.syscall = "openat", .path = "/proc/#/task/#/status"},
  };
  Explained explained = ExplainUses(
      {"8 openat(AT_FDCWD, \"/proc/12/task/12/status\", O_RDONLY) = 4",
       "8 openat(AT_FDCWD, \"/proc/12/stat\", O_RDONLY) = 4",
       "8 newfstatat(AT_FDCWD, \"/proc/12/task/12/status\", {}, 0) = 0"},
      kKnown);
  // Another path, or the same path by another syscall, is not explained.
  EXPECT_THAT(
      explained.unexplained,
      ElementsAre("8 openat(AT_FDCWD, \"/proc/12/stat\", O_RDONLY) = 4",
                  "8 newfstatat(AT_FDCWD, \"/proc/12/task/12/status\", {}, "
                  "0) = 0"));
  EXPECT_THAT(explained.unseen, IsEmpty());
}

TEST(ExplainUsesTest, AFindingRowThatMatchesNoUseIsRefused) {
  // A fix removes its rows: a row no use needs any more is reported.
  constexpr KnownFinding kKnown[] = {
      {.syscall = "mkdir", .path = "/run/dcfs"},
      {.syscall = "openat", .path = "/proc/#/stat"},
  };
  Explained explained = ExplainUses(
      {"8 openat(AT_FDCWD, \"/proc/12/stat\", O_RDONLY) = 4"}, kKnown);
  EXPECT_THAT(explained.unexplained, IsEmpty());
  EXPECT_THAT(explained.unseen, ElementsAre("mkdir /run/dcfs"));
}

// The post-mount path uses of today's daemon that the rule does not allow
// (russ, 2026-12-11: "Agreed. FDs only."): interim rows, each removed by
// the commit that fixes it; the test fails on any other use and on a row
// no use needs. tools/repo_shape_fds_never_paths.txt lists the functions.
// None today: the last, Product's reads of a caller's /proc by path, went
// when they moved to the /proc of startup (ProcDir).
constexpr std::span<const KnownFinding> kKnownFindings;

// The syscalls the daemon is traced for: those PathUsesAfterMount reads.
constexpr std::string_view kTracedCalls =
    "trace=%file,connect,bind,sendto,sendmsg,sendmmsg";

// guest/init made /mnt and /cache; the backing tree is on the test's disk.
constexpr std::string_view kMnt = "/mnt";

std::string Mnt(std::string_view name) { return absl::StrCat(kMnt, "/", name); }

absl::StatusOr<FileDescriptor> Open(std::string_view path, int flags,
                                    mode_t mode = 0) {
  return BackingOpenat(DirFd::kCwd, path, flags, mode);
}

// Drives every request the daemon serves (FuseDispatch, dcfs/fuse_dispatch.h)
// through the mount, so that a path use in any of them is seen. Not
// driven: access, which the kernel never sends under default_permissions
// (which dcfs requires); INIT is the mount, and the session's end
// (DirCacheFS::Destroy) the daemon's exit; readdir and readdirplus are the
// kernel's choice for each listing (the large directory takes several of
// either).
absl::Status Workload() {
  // Lookups and reads of what was there before the mount, then a directory
  // listing of everything.
  RETURN_IF_ERROR(syscalls::stat(Mnt("dir/old")).status());
  RETURN_IF_ERROR(ReadFileToString(Mnt("dir/old")).status());
  RETURN_IF_ERROR(Snapshot(kMnt).status());
  // Creates, writes and reads.
  RETURN_IF_ERROR(Mkdir(Mnt("new")));
  RETURN_IF_ERROR(WriteFile(Mnt("new/f"), "written"));
  RETURN_IF_ERROR(ReadFileToString(Mnt("new/f")).status());
  RETURN_IF_ERROR(syscalls::chmod(Mnt("new/f"), 0600));
  RETURN_IF_ERROR(BackingFchownat(DirFd::kCwd, Mnt("new/f"), 1, 1, 0));
  RETURN_IF_ERROR(BackingTruncate(Mnt("new/f"), 1));
  constexpr struct timespec kTimes[2] = {{.tv_sec = 1, .tv_nsec = 0},
                                         {.tv_sec = 2, .tv_nsec = 0}};
  RETURN_IF_ERROR(BackingUtimensat(DirFd::kCwd, Mnt("new/f"), kTimes, 0));
  {
    // An open that truncates, then the operations on an open file.
    ASSIGN_OR_RETURN(FileDescriptor fd, Open(Mnt("new/f"), O_RDWR | O_TRUNC));
    RETURN_IF_ERROR(BackingWrite(fd, "abc", 3).status());
    RETURN_IF_ERROR(BackingFutimens(fd, kTimes));
    RETURN_IF_ERROR(BackingFallocate(fd, 0, 0, 4096));
    RETURN_IF_ERROR(BackingFsync(fd));
    int flags = 0;
    RETURN_IF_ERROR(BackingIoctl<FS_IOC_GETFLAGS>(fd, &flags).status());
    RETURN_IF_ERROR(BackingIoctl<FS_IOC_SETFLAGS>(fd, &flags).status());
    ASSIGN_OR_RETURN(FileDescriptor copy,
                     Open(Mnt("new/copy"), O_RDWR | O_CREAT, 0644));
    RETURN_IF_ERROR(BackingCopyFileRange(fd, 0, copy, 0, 3, 0).status());
  }
  RETURN_IF_ERROR(syscalls::statfs(kMnt).status());
  RETURN_IF_ERROR(
      BackingMknodat(DirFd::kCwd, Mnt("new/fifo"), S_IFIFO | 0644, 0));
  {
    // O_TMPFILE: the tmpfile operation.
    ASSIGN_OR_RETURN(FileDescriptor tmp,
                     Open(Mnt("new"), O_RDWR | O_TMPFILE, 0600));
  }
  {
    // fsync of a directory: fsyncdir.
    ASSIGN_OR_RETURN(FileDescriptor dir,
                     Open(Mnt("new"), O_RDONLY | O_DIRECTORY));
    RETURN_IF_ERROR(BackingFsync(dir));
  }
  // xattrs, which dcfs makes on a /proc/self/fd magic link where the
  // backing object is held by an O_PATH descriptor (the rule's item 5).
  std::array<uint8_t, 1> value = {'v'};
  RETURN_IF_ERROR(BackingSetxattr(Mnt("new/f"), "user.dcfs", value, 0));
  constexpr size_t kXattrBuffer = 64;  // "v" and the one name set
  char buf[kXattrBuffer];
  RETURN_IF_ERROR(
      BackingGetxattr(Mnt("new/f"), "user.dcfs", buf, sizeof(buf)).status());
  RETURN_IF_ERROR(BackingListxattr(Mnt("new/f"), buf, sizeof(buf)).status());
  RETURN_IF_ERROR(BackingRemovexattr(Mnt("new/f"), "user.dcfs"));
  // Links and renames, with each flag.
  RETURN_IF_ERROR(syscalls::symlink("f", Mnt("new/link")));
  RETURN_IF_ERROR(syscalls::readlink(Mnt("new/link")).status());
  RETURN_IF_ERROR(BackingLinkat(DirFd::kCwd, Mnt("new/f"), DirFd::kCwd,
                                Mnt("new/hard"), 0));
  RETURN_IF_ERROR(syscalls::rename(Mnt("new/f"), Mnt("dir/moved")));
  RETURN_IF_ERROR(syscalls::rename(Mnt("dir/old"), Mnt("new/old")));
  RETURN_IF_ERROR(BackingRenameat2(DirFd::kCwd, Mnt("new/old"), DirFd::kCwd,
                                   Mnt("new/copy"), RENAME_EXCHANGE));
  RETURN_IF_ERROR(BackingRenameat2(DirFd::kCwd, Mnt("new/copy"), DirFd::kCwd,
                                   Mnt("new/kept"), RENAME_NOREPLACE));
  // A directory large enough that a listing takes several READDIR (or
  // READDIRPLUS) requests, each a page of entries.
  // 300 names of 50 bytes: about 20 KiB of entries, several 4 KiB pages.
  constexpr int kBigDirEntries = 300;
  RETURN_IF_ERROR(Mkdir(Mnt("big")));
  for (int i = 0; i < kBigDirEntries; ++i) {
    RETURN_IF_ERROR(WriteFile(
        Mnt(absl::StrCat("big/a-name-long-enough-to-fill-pages-quickly-", i))));
  }
  RETURN_IF_ERROR(Snapshot(kMnt).status());
  // The kernel forgets the inodes it has no use for: forget and
  // forget_multi.
  RETURN_IF_ERROR(WriteFile("/proc/sys/vm/drop_caches", "2"));
  RETURN_IF_ERROR(Snapshot(kMnt).status());
  // Unlinks.
  for (int i = 0; i < kBigDirEntries; ++i) {
    RETURN_IF_ERROR(syscalls::unlink(
        Mnt(absl::StrCat("big/a-name-long-enough-to-fill-pages-quickly-", i))));
  }
  RETURN_IF_ERROR(syscalls::rmdir(Mnt("big")));
  RETURN_IF_ERROR(syscalls::unlink(Mnt("new/fifo")));
  RETURN_IF_ERROR(syscalls::unlink(Mnt("new/link")));
  RETURN_IF_ERROR(syscalls::unlink(Mnt("new/hard")));
  RETURN_IF_ERROR(syscalls::unlink(Mnt("new/old")));
  RETURN_IF_ERROR(syscalls::unlink(Mnt("new/kept")));
  RETURN_IF_ERROR(syscalls::unlink(Mnt("dir/moved")));
  RETURN_IF_ERROR(syscalls::rmdir(Mnt("new")));
  return Snapshot(kMnt).status();
}

// How StartTraced runs the daemon: strace's options naming the syscalls it
// logs, the daemon's dcfs flags (MountSpec::flags), and whether it stays in
// the foreground (MountSpec::foreground).
struct Traced {
  std::vector<std::string> trace = {"-e", std::string(kTracedCalls)};
  std::vector<std::string> flags = {};
  bool foreground = true;
};

// A source tree with a file in it, and the daemon started under strace as
// `how` says, logging to `log`. The program strace runs is a link named
// mount.dcfs, for the binary's argv[0] dispatch.
absl::StatusOr<std::unique_ptr<DaemonMount>> StartTraced(
    std::string_view name, const std::string &log, const Traced &how = {}) {
  std::string src = absl::StrCat(TestTmp(), "/", name, "_src");
  RETURN_IF_ERROR(Mkdir(src));
  RETURN_IF_ERROR(Mkdir(absl::StrCat(src, "/dir")));
  RETURN_IF_ERROR(WriteFile(absl::StrCat(src, "/dir/old"), "old"));
  // Anybody may create in it.
  RETURN_IF_ERROR(syscalls::chmod(absl::StrCat(src, "/dir"), 0777));
  std::string bin = absl::StrCat(TestTmp(), "/", name, "_bin");
  RETURN_IF_ERROR(Mkdir(bin));
  std::string helper = absl::StrCat(bin, "/mount.dcfs");
  RETURN_IF_ERROR(syscalls::symlink(kDcfsBinary, helper));
  // strace(1): -f follows the daemon's threads, -qq leaves out the attach
  // and exit messages.
  std::vector<std::string> run_under = {"/usr/bin/strace", "-f", "-qq"};
  run_under.insert(run_under.end(), how.trace.begin(), how.trace.end());
  run_under.insert(run_under.end(), {"-o", log, "--", helper});
  return StartDcfsMount({.source = src,
                         .mountpoint = std::string(kMnt),
                         .cache_db = absl::StrCat("/cache/", name, ".db"),
                         .flags = how.flags,
                         .run_under = std::move(run_under),
                         .foreground = how.foreground});
}

// Fails the test with each path use after the mount that kKnownFindings does
// not explain and, for the full Workload (`every_row`), with each row no use
// needs.
void ExpectNoPathUses(const std::string &log, bool every_row) {
  ASSERT_OK_AND_ASSIGN(std::string trace, ReadFileToString(log));
  ASSERT_OK_AND_ASSIGN(std::vector<std::string> uses,
                       PathUsesAfterMount(trace));
  Explained explained = ExplainUses(uses, kKnownFindings);
  EXPECT_THAT(explained.unexplained, IsEmpty())
      << "the daemon resolved these paths after its mount:\n"
      << absl::StrJoin(explained.unexplained, "\n");
  if (every_row) {
    EXPECT_THAT(explained.unseen, IsEmpty())
        << "known findings no syscall made any more: remove their rows";
  }
  if (testing::Test::HasFailure()) {
    LOG(INFO) << "the daemon's strace log:\n" << trace;
  }
}

TEST(FdsNeverPathsTest, TheMountedDaemonResolvesNoPathFromCwdOrRoot) {
  std::string log = absl::StrCat(TestTmp(), "/strace.log");
  ASSERT_OK_AND_ASSIGN(std::unique_ptr<DaemonMount> mount,
                       StartTraced("workload", log));
  EXPECT_THAT(Workload(), IsOk());
  ASSERT_THAT(mount->Unmount(), IsOk());
  ExpectNoPathUses(log, /*every_row=*/true);
}

// Where syslog daemons take messages (syslog(3)'s _PATH_LOG).
constexpr std::string_view kLogSocket = "/dev/log";

// A logger: a datagram socket bound at /dev/log, as syslogd's, whose reads
// do not block.
absl::StatusOr<FileDescriptor> BindLogger() {
  ASSIGN_OR_RETURN(FileDescriptor fd,
                   syscalls::socket(AF_UNIX, SOCK_DGRAM | SOCK_NONBLOCK, 0));
  sockaddr_un address = {};
  address.sun_family = AF_UNIX;
  kLogSocket.copy(address.sun_path, kLogSocket.size());
  RETURN_IF_ERROR(syscalls::bind(
      fd, reinterpret_cast<const sockaddr &>(address), sizeof(address)));
  return fd;
}

// The datagrams `logger` holds now, read until none is left; the daemon's
// sends do not wait for a full queue (they lose the line), so a test drains
// it wherever it makes requests.
absl::StatusOr<std::vector<std::string>> Drain(const FileDescriptor &logger) {
  constexpr size_t kLongest = 4096;  // longer than any line dcfs logs here
  std::array<char, kLongest> line{};
  std::vector<std::string> lines;
  while (true) {
    absl::StatusOr<size_t> n = BackingRead(logger, line.data(), line.size());
    if (!n.ok()) {
      if (StatusToErrno(n.status()) == EAGAIN) return lines;
      return n.status();
    }
    lines.emplace_back(line.data(), *n);
  }
}

// The datagrams `logger` gets up to the one holding `marker`, that one last:
// the line of a request the test made after those it looks for (a request's
// line is sent after its reply, so after the caller's syscall returned, and
// lines go in the order sent).
absl::StatusOr<std::vector<std::string>> ReceiveUpTo(
    const FileDescriptor &logger, std::string_view marker) {
  std::vector<std::string> lines;
  while (true) {
    ASSIGN_OR_RETURN(std::vector<std::string> now, Drain(logger));
    for (std::string &line : now) {
      lines.push_back(std::move(line));
      if (absl::StrContains(lines.back(), marker)) return lines;
    }
    RETURN_IF_ERROR(syscalls::poll(logger, POLLIN, -1).status());
  }
}

// How many of `lines` hold `needle`.
int Holding(const std::vector<std::string> &lines, std::string_view needle) {
  int holding = 0;
  for (const std::string &line : lines) {
    if (absl::StrContains(line, needle)) ++holding;
  }
  return holding;
}

// A copy of descriptor 2 of the daemon that sent `line`
// ("<PRI>dcfs[PID]: ...").
absl::StatusOr<FileDescriptor> StandardErrorOfSender(std::string_view line) {
  size_t open = line.find('[') + 1;
  size_t close = line.find(']');
  pid_t pid = 0;
  if (close == std::string_view::npos ||
      !absl::SimpleAtoi(line.substr(open, close - open), &pid)) {
    return InvalidArgumentErrorBuilder() << "no pid in " << line;
  }
  ASSIGN_OR_RETURN(FileDescriptor daemon, syscalls::pidfd_open(pid));
  return syscalls::pidfd_getfd(daemon, STDERR_FILENO);
}

// Writes `text` to `fd` with one write(2).
absl::Status WriteOnce(const FileDescriptor &fd, std::string_view text) {
  return BackingWrite(fd, text.data(), text.size()).status();
}

// A daemon (not in the foreground) logs to syslog (SyslogSink) through the
// socket it connected before its mount, and never by path after it: not for
// the lines it logs after the mount (every request, at INFO: v=2 and
// stderrthreshold=0), which reach the logger, and not after the logger
// went away (its socket closed and its name removed), when a send fails and
// the line is lost, nor when a new logger is bound at the name, which the
// daemon connects to by descriptor and which gets the lines from then on.
// The daemon's descriptor 2 is that socket too, so that what glibc or a
// library writes there is a line of the log, before and after the logger's
// restart; Abseil's own output to it is off, so no line comes twice.
TEST(FdsNeverPathsTest, ADaemonLogsToSyslogWithoutAPath) {
  std::string log = absl::StrCat(TestTmp(), "/strace_syslog.log");
  // The logger's queue, which a socket takes from net.unix.max_dgram_qlen when
  // it is made (unix(7)): far more than the lines of the requests below, so
  // that none is lost to a full queue (the daemon's sends do not wait) and
  // the verdict does not hang on the default of 10.
  constexpr std::string_view kQueueLength = "/proc/sys/net/unix/max_dgram_qlen";
  ASSERT_OK_AND_ASSIGN(std::string queue_length,
                       ReadFileToString(kQueueLength));
  ASSERT_THAT(WriteFile(kQueueLength, "512"), IsOk());
  absl::Cleanup restore_queue = [&queue_length, kQueueLength] {
    EXPECT_THAT(WriteFile(kQueueLength, queue_length), IsOk());
  };
  ASSERT_OK_AND_ASSIGN(FileDescriptor logger, BindLogger());
  absl::Cleanup remove_logger = [] {
    // ENOENT if the test exited between unlinking kLogSocket and rebinding it.
    EXPECT_THAT(OkIfErrno(syscalls::unlink(kLogSocket), ENOENT), IsOk());
  };
  ASSERT_OK_AND_ASSIGN(std::unique_ptr<DaemonMount> mount,
                       StartTraced("syslog", log,
                                   {.flags = {"stderrthreshold=0", "v=2"},
                                    .foreground = false}));
  // The startup's lines, sent before the mount, are there.
  ASSERT_OK_AND_ASSIGN(std::vector<std::string> startup, Drain(logger));
  ASSERT_THAT(startup, testing::Not(IsEmpty()));
  EXPECT_THAT(startup.front(), StartsWith("<30>dcfs["));
  // A request after the mount, whose line reaches the logger: the lookup of
  // "old" (fuse_dispatch.cc, LogRequest), logged after its reply, and then the
  // lookup of "marker", which ends the wait if the first was lost (the
  // logger's queue is far larger than these lines: see BindLogger's caller).
  ASSERT_THAT(syscalls::stat(Mnt("dir/old")), IsOk());
  EXPECT_EQ(StatusToErrno(syscalls::stat(Mnt("dir/marker")).status()), ENOENT);
  ASSERT_OK_AND_ASSIGN(std::vector<std::string> first,
                       ReceiveUpTo(logger, "name=\"marker\")"));
  EXPECT_EQ(Holding(first, "name=\"old\") -> OK"), 1)
      << absl::StrJoin(first, "\n");
  ASSERT_OK_AND_ASSIGN(FileDescriptor standard_error,
                       StandardErrorOfSender(startup.front()));
  ASSERT_THAT(Drain(logger), IsOk());
  ASSERT_THAT(WriteOnce(standard_error, "to descriptor 2"), IsOk());
  EXPECT_THAT(Drain(logger),
              absl_testing::IsOkAndHolds(testing::Contains("to descriptor 2")));
  // The logger goes away; the lines of the requests after it are lost.
  logger = FileDescriptor();
  ASSERT_THAT(syscalls::unlink(kLogSocket), IsOk());
  EXPECT_EQ(StatusToErrno(syscalls::stat(Mnt("dir/none")).status()), ENOENT);
  // It is back, with a new socket.
  ASSERT_OK_AND_ASSIGN(logger, BindLogger());
  EXPECT_EQ(StatusToErrno(syscalls::stat(Mnt("dir/back")).status()), ENOENT);
  EXPECT_EQ(StatusToErrno(syscalls::stat(Mnt("dir/marker2")).status()), ENOENT);
  ASSERT_OK_AND_ASSIGN(std::vector<std::string> back,
                       ReceiveUpTo(logger, "name=\"marker2\")"));
  EXPECT_EQ(Holding(back, "name=\"back\") -> OK"), 1)
      << absl::StrJoin(back, "\n");
  ASSERT_THAT(Drain(logger), IsOk());
  ASSERT_THAT(WriteOnce(standard_error, "to descriptor 2 again"), IsOk());
  EXPECT_THAT(Drain(logger), absl_testing::IsOkAndHolds(
                                 testing::Contains("to descriptor 2 again")));
  ASSERT_THAT(mount->Unmount(), IsOk());
  ExpectNoPathUses(log, /*every_row=*/false);
  ASSERT_OK_AND_ASSIGN(std::string trace, ReadFileToString(log));
  EXPECT_THAT(trace, HasSubstr("ECONNREFUSED"))
      << "no send failed after the logger went away";
}

// A daemon started (not in the foreground) with no logger at /dev/log, as
// before syslogd or in a container without one, loses its whole log: it
// says so on the waiting wrapper's stderr, mount(8)'s, where its own
// stderr, already /dev/null, cannot. The mount still succeeds.
TEST(FdsNeverPathsTest, ADaemonWithNoLoggerSaysSoThroughTheWrapper) {
  absl::Status removed = syscalls::unlink(kLogSocket);
  ASSERT_TRUE(removed.ok() || StatusToErrno(removed) == ENOENT) << removed;
  std::string src = absl::StrCat(TestTmp(), "/no_logger_src");
  ASSERT_THAT(Mkdir(src), IsOk());
  // To the wrapper's exit, as mount(8) waits for it: it attaches the mount
  // before it exits, and until then its descriptor of the mount keeps
  // umount(2) from it (EBUSY).
  std::vector<std::string> mount = {"mount.dcfs", "-o",
                                    "cache_db=/cache/no_logger.db", src,
                                    std::string(kMnt)};
  ASSERT_OK_AND_ASSIGN(ProgramRun wrapper,
                       RunProgram(kDcfsBinary, mount, Capture::kOutput));
  EXPECT_EQ(wrapper.wait_status, 0) << wrapper.output;
  EXPECT_THAT(wrapper.output, HasSubstr("the daemon's log is lost: "));
  EXPECT_THAT(wrapper.output,
              HasSubstr("connecting to the syslog socket /dev/log"));
  // The helper of umount(8) waits for the daemon's exit too.
  std::vector<std::string> unmount = {"umount.fuse.dcfs", std::string(kMnt)};
  ASSERT_OK_AND_ASSIGN(ProgramRun helper,
                       RunProgram(kDcfsBinary, unmount, Capture::kOutput));
  EXPECT_EQ(helper.wait_status, 0) << helper.output;
}

// The type of the topmost mount at `path`, or "" if none.
absl::StatusOr<std::string> TopmostType(std::string_view path) {
  ASSIGN_OR_RETURN(std::string mountinfo, ReadMountinfo());
  std::optional<MountEntry> entry = TopmostMountEntry(mountinfo, path);
  return entry.has_value() ? entry->fstype : "";
}

// Stops the daemon of `mount` as a service manager does, with SIGTERM to
// `pid`, and waits for it to exit 0.
absl::Status Terminate(DaemonMount &mount, pid_t pid) {
  RETURN_IF_ERROR(syscalls::kill(pid, SIGTERM));
  ASSIGN_OR_RETURN(int wait_status, mount.Reap());
  if (!WIFEXITED(wait_status) || WEXITSTATUS(wait_status) != 0) {
    absl::StatusOr<std::string> log = mount.Log();
    return InternalErrorBuilder()
           << "the daemon ended with wait status " << wait_status << ": "
           << (log.ok() ? *log
                        : absl::StrCat("(unreadable: ", log.status(), ")"));
  }
  return absl::OkStatus();
}

// A daemon (not traced) of `name` at `mountpoint`, with a source of its own
// and the dcfs flags `flags` (MountSpec::flags).
absl::StatusOr<std::unique_ptr<DaemonMount>> StartAt(
    std::string_view name, std::string mountpoint,
    std::vector<std::string> flags = {}) {
  std::string src = absl::StrCat(TestTmp(), "/", name, "_src");
  RETURN_IF_ERROR(Mkdir(src));
  return StartDcfsMount({.source = src,
                         .mountpoint = std::move(mountpoint),
                         .cache_db = absl::StrCat("/cache/", name, ".db"),
                         .flags = std::move(flags)});
}

// A daemon stopped by a signal resolves no path, and does not unmount
// (russ, 2026-12-11: "Yes, on a signal just leave a dead mount."): its mount
// stays, dead, until an unmount from outside, after which a new mount there
// works. It leaves its lock file in /run/dcfs too, as a killed daemon does:
// an unmount of the dead mount while it was still exiting would otherwise
// find none and not wait for it (formal/instance.tla, known bug
// instance_dead_mount_removes_files); the next daemon of the device number
// replaces it.
TEST(FdsNeverPathsTest, TheDaemonStoppedBySignalLeavesADeadMount) {
  std::string log = absl::StrCat(TestTmp(), "/strace_signal.log");
  ASSERT_OK_AND_ASSIGN(std::unique_ptr<DaemonMount> mount,
                       StartTraced("signal", log));
  ASSERT_THAT(syscalls::stat(Mnt("dir/old")), IsOk());
  // The daemon is strace's child (foreground: it does not fork).
  ASSERT_OK_AND_ASSIGN(pid_t strace, mount->Running());
  ASSERT_OK_AND_ASSIGN(std::string children,
                       ReadFileToString(absl::StrCat("/proc/", strace, "/task/",
                                                     strace, "/children")));
  pid_t daemon = 0;
  ASSERT_TRUE(absl::SimpleAtoi(absl::StripAsciiWhitespace(children), &daemon))
      << children;
  ASSERT_OK_AND_ASSIGN(std::string mountinfo, ReadMountinfo());
  std::optional<std::string> device = MountDeviceOfFuseDcfs(mountinfo, kMnt);
  if (!device.has_value()) FAIL() << mountinfo;
  ASSERT_THAT(Terminate(*mount, daemon), IsOk());
  ExpectNoPathUses(log, /*every_row=*/false);
  EXPECT_THAT(TopmostType(kMnt), IsOkAndHolds("fuse.dcfs"));
  EXPECT_THAT(syscalls::stat(DaemonLockPath(*device)), IsOk());
  // A listing asks the daemon (a stat of the root may be answered from the
  // kernel's cache).
  EXPECT_EQ(StatusToErrno(Open(kMnt, O_RDONLY | O_DIRECTORY).status()),
            ENOTCONN);
  ASSERT_THAT(BackingUmount2(kMnt, 0), IsOk());
  EXPECT_THAT(TopmostType(kMnt), IsOkAndHolds(testing::Ne("fuse.dcfs")));
  ASSERT_OK_AND_ASSIGN(std::unique_ptr<DaemonMount> again,
                       StartAt("signal_again", std::string(kMnt)));
  EXPECT_THAT(again->Unmount(), IsOk());
}

// A restore of root's credentials that fails while the daemon runs ends it at
// once (as_caller.cc, ExitAfterFailedCredentialRestore), and it leaves its
// mount for umount (russ, 2026-12-11: "On a backing failure do not unmount.
// We can be a dead mount until the administrator intervenes.") and says why
// first, in its flushed log. The restore fails as in a real failure, because
// strace makes every setgroups(2) fail with ENOMEM, and a request from a
// caller other than root switches to that caller's groups and back.
TEST(FdsNeverPathsTest, AFailedCredentialRestoreEndsTheDaemonAndSaysSo) {
  std::string log = absl::StrCat(TestTmp(), "/strace_failed_restore.log");
  ASSERT_OK_AND_ASSIGN(
      std::unique_ptr<DaemonMount> mount,
      StartTraced("failed_restore", log,
                  {.trace = {"-e", "trace=setgroups", "-e",
                             "inject=setgroups:error=ENOMEM"}}));
  // An open for reading makes no switch: the daemon serves on.
  ASSERT_THAT(ReadFileToString(Mnt("dir/old")), IsOkAndHolds("old"));
  ASSERT_THAT(mount->Alive(), IsOk());
  // A create as nobody is made as nobody on the backing filesystem.
  constexpr uid_t kNobody = 65534;
  EXPECT_THAT(InChild(
                  []() -> absl::StatusOr<std::string> {
                    RETURN_IF_ERROR(WriteFile(Mnt("dir/new")));
                    return "";
                  },
                  Identity{.uid = kNobody, .gid = kNobody, .groups = {}}),
              testing::Not(IsOk()));
  ASSERT_OK_AND_ASSIGN(int wait_status, mount->Reap());
  ASSERT_TRUE(WIFEXITED(wait_status)) << wait_status;
  EXPECT_EQ(WEXITSTATUS(wait_status), kMountExitFailure);
  ASSERT_OK_AND_ASSIGN(std::string said, mount->Log());
  EXPECT_THAT(said, HasSubstr("cannot restore root's filesystem credentials "
                              "after a request, exiting at once"));
  EXPECT_THAT(TopmostType(kMnt), IsOkAndHolds("fuse.dcfs"));
  ASSERT_THAT(BackingUmount2(kMnt, 0), IsOk());
}

// In a child, in a mount namespace of its own: a dcfs mounted on its root,
// "/", then stopped by SIGTERM: a root needs nothing special. The daemon
// leaves its mount, as every mount, and says so: at INFO, as a daemon that
// served (dcfs/main.cc:SayHowTheMountIsLeft), so stderr is given INFO.
absl::Status MountOnRootThenTerminate() {
  RETURN_IF_ERROR(syscalls::unshare(CLONE_NEWNS));
  // Nothing done here reaches the test's namespace.
  RETURN_IF_ERROR(
      BackingMount("none", "/", nullptr, MS_REC | MS_PRIVATE, nullptr));
  ASSIGN_OR_RETURN(std::unique_ptr<DaemonMount> mount,
                   StartAt("root", "/", {"stderrthreshold=0"}));
  ASSIGN_OR_RETURN(pid_t daemon, mount->Running());
  RETURN_IF_ERROR(Terminate(*mount, daemon));
  ASSIGN_OR_RETURN(std::string type, TopmostType("/"));
  ASSIGN_OR_RETURN(std::string log, mount->Log());
  if (type != "fuse.dcfs" || !absl::StrContains(log, "left for umount")) {
    return InternalErrorBuilder() << "the topmost mount on / is " << type
                                  << "; the daemon's log: " << log;
  }
  return absl::OkStatus();
}

TEST(FdsNeverPathsTest, ADaemonOnRootMountsAndLeavesItsMount) {
  ASSERT_OK_AND_ASSIGN(pid_t child, syscalls::fork());
  if (child == 0) {
    absl::Status done = MountOnRootThenTerminate();
    if (!done.ok()) LOG(ERROR) << done;
    syscalls::_exit(done.ok() ? 0 : 1);
  }
  int wait_status = -1;
  ASSERT_THAT(syscalls::waitpid(child, &wait_status, 0), IsOk());
  EXPECT_EQ(wait_status, 0);
  // The test's own namespace never saw it.
  EXPECT_THAT(TopmostType("/"), IsOkAndHolds(testing::Ne("fuse.dcfs")));
}

// The startup's own errors, in its by-path part (PrepareDaemon), mount
// nothing and say why: no cache_db, and a cache database directory that
// cannot be made.
TEST(FdsNeverPathsTest, StartupErrorsMountNothing) {
  std::string src = absl::StrCat(TestTmp(), "/errors_src");
  ASSERT_THAT(Mkdir(src), IsOk());
  // mount.dcfs by its name (argv[0] dispatch), run by a shell that leaves
  // cache_db out; DaemonMount's own arguments become the shell's unused
  // positional parameters.
  std::string bin = absl::StrCat(TestTmp(), "/errors_bin");
  ASSERT_THAT(Mkdir(bin), IsOk());
  std::string helper = absl::StrCat(bin, "/mount.dcfs");
  ASSERT_THAT(syscalls::symlink(kDcfsBinary, helper), IsOk());
  absl::StatusOr<std::unique_ptr<DaemonMount>> no_cache = StartDcfsMount(
      {.source = src,
       .mountpoint = std::string(kMnt),
       .cache_db = "/cache/unused.db",
       .run_under = {
           "/bin/sh", "-c",
           absl::StrCat("exec ", helper, " -o foreground ", src, " ", kMnt),
           "sh"}});
  EXPECT_THAT(no_cache, absl_testing::StatusIs(
                            testing::_, HasSubstr("cache_db is required")));
  absl::StatusOr<std::unique_ptr<DaemonMount>> no_dir =
      StartDcfsMount({.source = src,
                      .mountpoint = std::string(kMnt),
                      .cache_db = "/tmp/no/such/dir/x.db"});
  EXPECT_THAT(no_dir,
              absl_testing::StatusIs(
                  testing::_, HasSubstr("creating cache database directory")));
}

// A MOUNTPOINT that is a file or is not there is refused before the daemon
// starts: the helper names it and says why, and nothing is mounted.
TEST(FdsNeverPathsTest, AMountPointThatIsNoDirectoryIsRefused) {
  std::string src = absl::StrCat(TestTmp(), "/mountpoint_src");
  ASSERT_THAT(Mkdir(src), IsOk());
  std::string file = absl::StrCat(TestTmp(), "/mountpoint_file");
  ASSERT_THAT(WriteFile(file), IsOk());
  ASSERT_OK_AND_ASSIGN(std::string before, ReadMountinfo());
  struct Case {
    std::string mountpoint;
    std::string_view why;
  };
  for (const Case &c :
       {Case{.mountpoint = file,
             .why = "is not a directory: a file cannot be a dcfs mount point"},
        Case{.mountpoint = absl::StrCat(file, "_missing"),
             .why = "No such file or directory"}}) {
    std::vector<std::string> argv = {
        "mount.dcfs", "-o", "cache_db=/cache/mountpoint.db", src, c.mountpoint};
    ASSERT_OK_AND_ASSIGN(ProgramRun run,
                         RunProgram(kDcfsBinary, argv, Capture::kOutput));
    EXPECT_NE(run.wait_status, 0) << c.mountpoint;
    EXPECT_THAT(run.output,
                AllOf(HasSubstr(absl::StrCat("MOUNTPOINT ", c.mountpoint)),
                      HasSubstr(c.why)));
    EXPECT_THAT(ReadMountinfo(), IsOkAndHolds(before));
  }
}

// The names in the lock directory /run/dcfs that a start leaves: its pending
// files (pending-PID.*) and its device's (<major>_<minor>.*). None when the
// directory is not there.
absl::StatusOr<std::vector<std::string>> DaemonFilesLeft() {
  absl::StatusOr<std::vector<std::string>> names =
      ListDirectory(kDaemonLockDir);
  if (!names.ok() && StatusToErrno(names.status()) == ENOENT) {
    names = std::vector<std::string>();
  }
  return names;
}

// In a child, in a mount namespace of its own whose /run is a tmpfs: the
// mount helper, detached as mount(8) runs it, fails to start dcfs when the
// lock directory /run/dcfs is a file (its open fails: OpenDaemonDirs) or a
// read-only filesystem (the lock file cannot be made: PrepareDaemonFiles).
// Both are before the mount (russ, 2026-12-11, "Option 1"): the helper's
// output, mount(8)'s stderr, says `says` and `why`, and the namespace's
// mount table has no fuse.dcfs mount, nor /run/dcfs any file.
absl::Status StartFailsWithLockDir(bool as_file, std::string_view says,
                                   std::string_view why) {
  RETURN_IF_ERROR(syscalls::unshare(CLONE_NEWNS));
  RETURN_IF_ERROR(
      BackingMount("none", "/", nullptr, MS_REC | MS_PRIVATE, nullptr));
  RETURN_IF_ERROR(BackingMount("tmpfs", "/run", "tmpfs", 0, nullptr));
  if (as_file) {
    RETURN_IF_ERROR(WriteFile("/run/dcfs"));
  } else {
    RETURN_IF_ERROR(Mkdir("/run/dcfs"));
    RETURN_IF_ERROR(
        BackingMount("tmpfs", "/run/dcfs", "tmpfs", MS_RDONLY, nullptr));
  }
  std::string src =
      absl::StrCat(TestTmp(), as_file ? "/lock_file_src" : "/lock_ro_src");
  RETURN_IF_ERROR(Mkdir(src));
  std::vector<std::string> argv = {
      "mount.dcfs", "-o",
      absl::StrCat("cache_db=/cache/", as_file ? "lf" : "lr", ".db"), src,
      std::string(kMnt)};
  ASSIGN_OR_RETURN(ProgramRun run,
                   RunProgram(kDcfsBinary, argv, Capture::kOutput));
  ASSIGN_OR_RETURN(std::string type, TopmostType(kMnt));
  std::vector<std::string> left;
  if (!as_file) {
    ASSIGN_OR_RETURN(left, DaemonFilesLeft());
  }
  if (run.wait_status == 0 || !absl::StrContains(run.output, says) ||
      !absl::StrContains(run.output, why) || type == "fuse.dcfs" ||
      !left.empty()) {
    return InternalErrorBuilder()
           << "mount.dcfs ended with wait status " << run.wait_status
           << ", the topmost mount at " << kMnt << " is " << type
           << ", /run/dcfs has " << absl::StrJoin(left, " ") << ": "
           << run.output;
  }
  return absl::OkStatus();
}

TEST(FdsNeverPathsTest, ALockDirectoryThatCannotBeUsedStopsTheStart) {
  struct Case {
    bool as_file;
    std::string_view says;
    std::string_view why;
  };
  for (const Case &c :
       {Case{.as_file = true, .says = "/run/dcfs", .why = "Not a directory"},
        Case{.as_file = false,
             .says = "making the lock file /run/dcfs/pending-",
             .why = "Read-only file system"}}) {
    ASSERT_OK_AND_ASSIGN(pid_t child, syscalls::fork());
    if (child == 0) {
      absl::Status done = StartFailsWithLockDir(c.as_file, c.says, c.why);
      if (!done.ok()) LOG(ERROR) << done;
      syscalls::_exit(done.ok() ? 0 : 1);
    }
    int wait_status = -1;
    ASSERT_THAT(syscalls::waitpid(child, &wait_status, 0), IsOk());
    EXPECT_EQ(wait_status, 0) << (c.as_file ? "a file" : "read-only");
  }
}

// Each step of the daemon's files that can fail, made to fail by strace's
// fault injection, fails the start before the mount (russ, 2026-12-11,
// "Option 1"): the start says why, the mount table has no fuse.dcfs mount at
// the mount point, and /run/dcfs keeps no file of it (what is there is what
// earlier tests' daemons left, a dead mount's). The lock file's flock, the
// second of the start (the first is the instance lock's).
TEST(FdsNeverPathsTest, AFailureOfTheDaemonsFilesMountsNothing) {
  struct Fault {
    std::string_view name;
    std::string_view trace;
    std::string_view inject;
    std::string_view says;
    std::string_view why;
  };
  ASSERT_OK_AND_ASSIGN(std::vector<std::string> before, DaemonFilesLeft());
  for (const Fault &fault : {Fault{.name = "lock",
                                   .trace = "trace=flock",
                                   .inject = "inject=flock:error=ENOLCK:when=2",
                                   .says = "locking /run/dcfs/pending-",
                                   .why = "No locks available"}}) {
    std::string log =
        absl::StrCat(TestTmp(), "/strace_fault_", fault.name, ".log");
    absl::StatusOr<std::unique_ptr<DaemonMount>> mount =
        StartTraced(absl::StrCat("fault_", fault.name), log,
                    {.trace = {"-e", std::string(fault.trace), "-e",
                               std::string(fault.inject)}});
    EXPECT_THAT(mount, StatusIs(testing::_, AllOf(HasSubstr(fault.says),
                                                  HasSubstr(fault.why))))
        << fault.name;
    EXPECT_THAT(TopmostType(kMnt), IsOkAndHolds(testing::Ne("fuse.dcfs")))
        << fault.name;
    EXPECT_THAT(DaemonFilesLeft(), IsOkAndHolds(ElementsAreArray(before)))
        << fault.name;
  }
}

// The lock file's rename, the start's one, made to fail with ENOMEM by strace
// (a renameat: glibc's renameat2 makes that call when it has no flags). What
// earlier tests' daemons, all exited, left in /run/dcfs is removed first. The
// start fails and says so, and nothing is left: no mount (row
// F1453: the mount is attached last), no pending file, and nothing at the
// device's name, which it never had.
TEST(FdsNeverPathsTest, ALockFileRenameThatFailsLeavesNoMountAndNoFile) {
  ASSERT_OK_AND_ASSIGN(std::vector<std::string> before, DaemonFilesLeft());
  for (const std::string &name : before) {
    ASSERT_THAT(syscalls::unlink(absl::StrCat(kDaemonLockDir, "/", name)),
                IsOk());
  }
  // Run to its end (not DaemonMount, which cleans a failed start's mount up):
  // the foreground daemon under strace, which injects the failure.
  std::string src = absl::StrCat(TestTmp(), "/lock_rename_src");
  ASSERT_THAT(Mkdir(src), IsOk());
  std::string bin = absl::StrCat(TestTmp(), "/lock_rename_bin");
  ASSERT_THAT(Mkdir(bin), IsOk());
  std::string helper = absl::StrCat(bin, "/mount.dcfs");
  ASSERT_THAT(syscalls::symlink(kDcfsBinary, helper), IsOk());
  std::vector<std::string> argv = {
      "strace",
      "-f",
      "-qq",
      "-e",
      "trace=renameat",
      "-e",
      "inject=renameat:error=ENOMEM:when=1",
      "-o",
      absl::StrCat(TestTmp(), "/strace_lock_rename.log"),
      "--",
      helper,
      "-o",
      "foreground,cache_db=/cache/lock_rename.db",
      src,
      std::string(kMnt)};
  ASSERT_OK_AND_ASSIGN(ProgramRun run,
                       RunProgram("/usr/bin/strace", argv, Capture::kOutput));
  EXPECT_NE(run.wait_status, 0);
  EXPECT_THAT(run.output, HasSubstr("putting the lock file in place as "));
  EXPECT_THAT(run.output, HasSubstr("Cannot allocate memory"));
  EXPECT_THAT(run.output, testing::Not(HasSubstr("is left, dead")));
  EXPECT_THAT(TopmostType(kMnt), IsOkAndHolds(testing::Ne("fuse.dcfs")));
  EXPECT_THAT(DaemonFilesLeft(), IsOkAndHolds(IsEmpty()));
}

// strace's options that fail the `when`th `call` (1-based) touching `path`
// with `error` (-P: only the calls on that path, or on a descriptor opened
// on it, are traced, counted and failed).
Traced FailOn(std::string_view path, std::string_view call,
              std::string_view error, int when) {
  return {.trace = {
              "-P", std::string(path), "-e", absl::StrCat("trace=", call), "-e",
              absl::StrCat("inject=", call, ":error=", error, ":when=", when)}};
}

// The name the daemon opens its mount table by, beneath procfs's root. Given
// to -P, it selects exactly those openats: strace matches a path argument
// against -P's paths as written, and the descriptor argument (procfs's root,
// also beneath which a caller's credentials are read on each request) against
// their resolved paths, which this relative name has none of.
constexpr std::string_view kMountinfoBeneathProc = "self/mountinfo";

// Each read of procfs and each open by path that can fail before the mount,
// made to fail by strace: the start says why and mounts nothing. procfs's
// root, opened at startup (the first openat on /proc), and the cache
// database's directory, opened again for SQLite (the first openat of
// /cache itself: the database's own open names the file), and the mount point,
// opened again to be held once the request is found good (its second openat).
TEST(FdsNeverPathsTest, AStartupOpenThatFailsMountsNothing) {
  struct Fault {
    std::string_view name;
    std::string_view path;
    std::string_view says;
    int when = 1;
  };
  for (const Fault &fault :
       {Fault{.name = "proc", .path = "/proc", .says = "/proc"},
        Fault{.name = "cache_dir",
              .path = "/cache",
              .says = "cache_db=/cache/fault_open_cache_dir.db"},
        Fault{.name = "mount_point",
              .path = kMnt,
              .says = "MOUNTPOINT /mnt",
              .when = 2}}) {
    std::string log =
        absl::StrCat(TestTmp(), "/strace_open_", fault.name, ".log");
    absl::StatusOr<std::unique_ptr<DaemonMount>> mount =
        StartTraced(absl::StrCat("fault_open_", fault.name), log,
                    FailOn(fault.path, "openat", "EACCES", fault.when));
    EXPECT_THAT(mount, StatusIs(testing::_, AllOf(HasSubstr(fault.says),
                                                  HasSubstr("Permission "
                                                            "denied"))))
        << fault.name;
    EXPECT_THAT(TopmostType(kMnt), IsOkAndHolds(testing::Ne("fuse.dcfs")))
        << fault.name;
  }
}

// The 1-based ordinal, among the lines of `call` in the strace log `trace`,
// of the first whose arguments start with `prefix`; 0 if none.
int OrdinalOfCall(std::string_view trace, std::string_view call,
                  std::string_view prefix) {
  int ordinal = 0;
  std::string start = absl::StrCat(" ", call, "(");
  for (std::string_view line : absl::StrSplit(trace, '\n')) {
    size_t at = line.find(start);
    if (at == std::string_view::npos) continue;
    ++ordinal;
    if (absl::StartsWith(line.substr(at + start.size()), prefix)) {
      return ordinal;
    }
  }
  return 0;
}

// The cache database's directory is named for SQLite as the kernel names
// its descriptor (readlink of /proc/self/fd/N); a readlink that fails stops
// the start. Which readlink(2) of the start that is, a first start under
// strace counts.
TEST(FdsNeverPathsTest, ACacheDirectoryThatCannotBeNamedMountsNothing) {
  std::string counted = absl::StrCat(TestTmp(), "/strace_readlink_count.log");
  {
    ASSERT_OK_AND_ASSIGN(std::unique_ptr<DaemonMount> mount,
                         StartTraced("readlink_count", counted,
                                     {.trace = {"-e", "trace=readlink"}}));
    ASSERT_THAT(mount->Unmount(), IsOk());
  }
  ASSERT_OK_AND_ASSIGN(std::string trace, ReadFileToString(counted));
  int when = OrdinalOfCall(trace, "readlink", "\"/proc/self/fd/");
  ASSERT_GT(when, 0) << trace;
  std::string log = absl::StrCat(TestTmp(), "/strace_readlink.log");
  absl::StatusOr<std::unique_ptr<DaemonMount>> mount = StartTraced(
      "readlink_fails", log,
      {.trace = {"-e", "trace=readlink", "-e",
                 absl::StrCat("inject=readlink:error=ENOMEM:when=", when)}});
  EXPECT_THAT(mount, StatusIs(testing::_, AllOf(HasSubstr("/proc/self/fd/"),
                                                HasSubstr("Cannot allocate "
                                                          "memory"))));
  EXPECT_THAT(TopmostType(kMnt), IsOkAndHolds(testing::Ne("fuse.dcfs")));
}

// At shutdown, once the session has ended, two steps that can fail only
// warn: the mount table read to say how the mount is left (the daemon's one
// openat of "self/mountinfo" beneath procfs's root), and the dup2(2) of
// /dev/null onto /dev/fuse that ends the connection first (fuse_session_destroy
// closes /dev/fuse after it in any case). The daemon still exits 0 at the
// unmount.
TEST(FdsNeverPathsTest, AShutdownStepThatFailsOnlyWarns) {
  struct Fault {
    std::string_view name;
    Traced how;
    std::string says;
  };
  for (const Fault &fault :
       {Fault{.name = "mountinfo",
              .how = FailOn(kMountinfoBeneathProc, "openat", "ENOMEM", 1),
              .says = absl::StrCat("cannot tell whether the mount at ", kMnt,
                                   " is left for umount")},
        Fault{.name = "dup2",
              .how = FailOn("/dev/null", "dup2", "EBUSY", 1),
              .says = "could not close /dev/fuse before the session's end"}}) {
    std::string log =
        absl::StrCat(TestTmp(), "/strace_shutdown_", fault.name, ".log");
    ASSERT_OK_AND_ASSIGN(
        std::unique_ptr<DaemonMount> mount,
        StartTraced(absl::StrCat("shutdown_", fault.name), log, fault.how));
    EXPECT_THAT(mount->Unmount(), IsOk()) << fault.name;
    ASSERT_OK_AND_ASSIGN(std::string said, mount->Log());
    EXPECT_THAT(said, HasSubstr(fault.says)) << fault.name;
  }
}

// In a child, in a mount namespace of its own whose /dev is an empty
// tmpfs: a foreground mount helper (no detaching, which opens /dev/null
// first) fails at the daemon's startup, which opens /dev/null to take
// /dev/fuse's place at its end (OpenDaemonDirs).
absl::Status StartFailsWithoutDevNull() {
  RETURN_IF_ERROR(syscalls::unshare(CLONE_NEWNS));
  RETURN_IF_ERROR(
      BackingMount("none", "/", nullptr, MS_REC | MS_PRIVATE, nullptr));
  std::string src = absl::StrCat(TestTmp(), "/no_dev_null_src");
  RETURN_IF_ERROR(Mkdir(src));
  RETURN_IF_ERROR(BackingMount("tmpfs", "/dev", "tmpfs", 0, nullptr));
  std::vector<std::string> argv = {"mount.dcfs", "-o",
                                   "foreground,cache_db=/cache/nodev.db", src,
                                   std::string(kMnt)};
  ASSIGN_OR_RETURN(ProgramRun run,
                   RunProgram(kDcfsBinary, argv, Capture::kOutput));
  if (run.wait_status == 0 || !absl::StrContains(run.output, "/dev/null")) {
    return InternalErrorBuilder() << "mount.dcfs ended with wait status "
                                  << run.wait_status << ": " << run.output;
  }
  return absl::OkStatus();
}

TEST(FdsNeverPathsTest, NoDevNullStopsTheStart) {
  ASSERT_OK_AND_ASSIGN(pid_t child, syscalls::fork());
  if (child == 0) {
    absl::Status done = StartFailsWithoutDevNull();
    if (!done.ok()) LOG(ERROR) << done;
    syscalls::_exit(done.ok() ? 0 : 1);
  }
  int wait_status = -1;
  ASSERT_THAT(syscalls::waitpid(child, &wait_status, 0), IsOk());
  EXPECT_EQ(wait_status, 0);
}

}  // namespace
}  // namespace dcfs
