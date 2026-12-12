// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
// After startup the daemon holds no path
// (docs/rules/design/fds-never-paths.md). The shipped daemon runs under
// strace from its start, a workload goes through the mount, and no syscall
// after its mount(2) may resolve a path from the current directory or from /
// (PathUsesAfterMount). strace sees what SQLite, libfuse and glibc do too;
// seccomp in log mode cannot read a path argument (seccomp(2): a filter sees
// registers, not the memory they point to). The canned-log tests check the
// verdict: each wrong reading of a line must come out the other way.
#include <fcntl.h>
#include <linux/fs.h>  // FS_IOC_*
#include <sched.h>     // CLONE_NEWNS
// include-cleaner looks for RENAME_* in <stdio.h>, not <cstdio>.
// NOLINTNEXTLINE(modernize-deprecated-headers): the macros' header
#include <stdio.h>
#include <sys/mount.h>  // IWYU pragma: keep (MS_*)
#include <sys/stat.h>

#include <cstdint>
#include <ctime>
#include <memory>
#include <span>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

#include "absl/log/log.h"
#include "absl/status/status.h"
#include "absl/status/status_macros.h"
#include "absl/status/status_matchers.h"
#include "absl/strings/match.h"
#include "absl/strings/str_cat.h"
#include "absl/strings/str_join.h"
#include "dcfs/backing_syscalls.h"
#include "dcfs/fd.h"
#include "dcfs/status.h"
#include "dcfs/subprocess.h"
#include "dcfs/syscalls.h"
#include "dcfs/syscalls_process.h"
#include "dcfs/testonly/assert_ok_and_assign.h"
#include "dcfs/testonly/files.h"
#include "gmock/gmock.h"
#include "gtest/gtest.h"
#include "test/qemu/guest/guest.h"
#include "test/qemu/guest/path_syscalls.h"

namespace dcfs {
namespace {

using ::absl_testing::IsOk;
using ::absl_testing::IsOkAndHolds;
using ::absl_testing::StatusIs;
using ::testing::ElementsAre;
using ::testing::ElementsAreArray;
using ::testing::HasSubstr;
using ::testing::IsEmpty;

// The successful mount(2) that the log's verdict starts after, as strace -f
// -o prints a FUSE mount by libfuse (fuse_kern_mount).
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
           "[pid 8] openat(AT_FDCWD, \"/x\", O_RDONLY <unfinished ...>",
       }) {
    EXPECT_THAT(Uses({line}), IsOkAndHolds(ElementsAre(line)));
  }
}

// A socket address that is an AF_UNIX path is resolved as a file name is
// (unix(7)), whichever call takes it; an abstract or unnamed one, another
// family's, and a call on a connected socket, which takes none, are not.
TEST(PathUsesAfterMountTest, AUnixSocketPathIsAUse) {
  std::vector<std::string_view> paths = {
      R"x(8 connect(3, {sa_family=AF_UNIX, sun_path="/dev/log"}, 110) = 0)x",
      R"x(8 bind(3, {sa_family=AF_UNIX, sun_path="sock"}, 110) = 0)x",
      R"x(8 sendto(3, "x", 1, MSG_NOSIGNAL, {sa_family=AF_UNIX, sun_path="/run/x"}, 110) = 1)x",
      R"x(8 sendmsg(3, {msg_name={sa_family=AF_UNIX, sun_path="/run/n"}, msg_namelen=110, msg_iov=[{iov_base="x", iov_len=1}], msg_iovlen=1, msg_controllen=0, msg_flags=0}, 0) = 1)x",
      R"x(8 sendmmsg(3, [{msg_hdr={msg_name={sa_family=AF_UNIX, sun_path="/run/m"}, msg_namelen=110}, msg_len=1}], 1, 0) = 1)x",
  };
  std::vector<std::string_view> none = {
      R"x(8 bind(3, {sa_family=AF_UNIX, sun_path=@"abstract"}, 11) = 0)x",
      R"x(8 bind(3, {sa_family=AF_UNIX}, 2) = 0)x",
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
      {.syscall = "openat",
       .path = "/proc/#/task/#/status",
       .owner = FindingOwner::kProduct},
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
      {.syscall = "mkdir",
       .path = "/run/dcfs",
       .owner = FindingOwner::kMechanization},
      {.syscall = "openat",
       .path = "/proc/#/stat",
       .owner = FindingOwner::kMechanization},
  };
  Explained explained = ExplainUses(
      {"8 openat(AT_FDCWD, \"/proc/12/stat\", O_RDONLY) = 4"}, kKnown);
  EXPECT_THAT(explained.unexplained, IsEmpty());
  EXPECT_THAT(explained.unseen, ElementsAre("mkdir /run/dcfs"));
}

// libfuse's own mtab calls are exempt, exactly: the same syscall on another
// path, with other flags or another mode, or on the mount point itself or
// beside it, is still a use.
TEST(WithoutLibfuseMtabTest, OnlyLibfusesOwnCallsAreExempt) {
  std::vector<std::string> exempt = {
      R"x(9 newfstatat(AT_FDCWD, "/etc/mtab", 0x7ffc, AT_SYMLINK_NOFOLLOW) = -1 ENOENT)x",
      R"x(9 access("/etc/mtab", W_OK) = 0)x",
      R"x(9 access("/run/mount/utab", F_OK) = 0)x",
      R"x(9 faccessat2(AT_FDCWD, "/run/mount/utab", F_OK, 0) = 0)x",
      R"x(9 readlink("/srv", 0x7ffc, 4095) = -1 EINVAL)x",
      R"x(9 readlink("/srv/data", 0x7ffc, 4095) = -1 EINVAL)x",
      // add_mount (lib/mount_util.c), as libfuse execs it; strace cuts a long
      // string with "...".
      R"x(10 execve("/bin/mount", ["/bin/mount", "--no-canonicalize", "-i", "-f", "-t", "fuse.dcfs", "-o", "rw,nosuid,nodev,relatime,user_id"..., "/src", "/srv/data/mnt"], 0x7ffc /* 0 vars */) = 0)x",
  };
  EXPECT_THAT(WithoutLibfuseMtab(exempt, "/srv/data/mnt"), IsEmpty());
  std::vector<std::string> uses = {
      R"x(9 newfstatat(AT_FDCWD, "/etc/mtab", {st_mode=0}, 0) = 0)x",
      R"x(9 newfstatat(5, "/etc/mtab", 0x7ffc, AT_SYMLINK_NOFOLLOW) = 0)x",
      R"x(9 openat(AT_FDCWD, "/etc/mtab", O_RDONLY) = 4)x",
      R"x(9 access("/etc/mtab", F_OK) = 0)x",
      R"x(9 access("/run/mount/utab", W_OK) = 0)x",
      R"x(9 faccessat2(AT_FDCWD, "/etc/mtab", W_OK, AT_EACCESS) = 0)x",
      R"x(9 readlink("/srv/data/mnt", 0x7ffc, 4095) = -1 EINVAL)x",
      R"x(9 readlink("/srv/dat", 0x7ffc, 4095) = -1 EINVAL)x",
      R"x(9 readlink("/", 0x7ffc, 4095) = -1 EINVAL)x",
      R"x(10 execve("/bin/sh", ["/bin/sh"], 0x7ffc /* 0 vars */) = 0)x",
      // A real unmount by path, exec_umount's or anyone's, and libfuse's
      // forms of another mount point or type, or with another argument.
      R"x(10 execve("/bin/umount", ["/bin/umount", "-l"], 0x7ffc /* 0 vars */) = 0)x",
      // remove_mount's form too: dcfs never calls what runs it.
      R"x(10 execve("/bin/umount", ["/bin/umount", "--no-canonicalize", "-i", "--fake", "/srv/data/mnt"], 0x7ffc /* 0 vars */) = 0)x",
      R"x(10 execve("/bin/umount", ["/bin/umount", "-i", "/srv/data/mnt", "-l"], 0x7ffc /* 0 vars */) = 0)x",
      R"x(10 execve("/bin/umount", ["/bin/umount", "--no-canonicalize", "-i", "--fake", "/srv/other"], 0x7ffc /* 0 vars */) = 0)x",
      R"x(10 execve("/bin/umount", ["/bin/umount", "--no-canonicalize", "-i", "/srv/data/mnt"], 0x7ffc /* 0 vars */) = 0)x",
      R"x(10 execve("/bin/mount", ["/bin/mount", "--no-canonicalize", "-i", "-f", "-t", "ext4", "-o", "rw", "/dev/vdb", "/srv/data/mnt"], 0x7ffc /* 0 vars */) = 0)x",
      R"x(10 execve("/bin/mount", ["/bin/mount", "--no-canonicalize", "-i", "-t", "fuse.dcfs", "-o", "rw", "/src", "/srv/data/mnt"], 0x7ffc /* 0 vars */) = 0)x",
      R"x(10 execve("/bin/mount", ["/bin/mount", "-f"], 0x7ffc /* 0 vars */) = 0)x",
      R"x(10 execve("/usr/bin/mount", ["mount"], 0x7ffc /* 0 vars */) = 0)x",
  };
  EXPECT_EQ(WithoutLibfuseMtab(uses, "/srv/data/mnt"), uses);
}

// The post-mount path uses of today's daemon that the rule does not allow
// (russ, 2026-12-11: "Agreed. FDs only."): interim rows, each removed by
// the commit that fixes it; the test fails on any other use and on a row
// no use needs. tools/repo_shape_fds_never_paths.txt lists the functions.
// None today: the last, Product's reads of a caller's /proc by path, went
// when they moved to the /proc of startup (backing::ProcDir).
constexpr std::span<const KnownFinding> kKnownFindings;

// The syscalls the daemon is traced for: those PathUsesAfterMount reads.
constexpr std::string_view kTracedCalls =
    "trace=%file,connect,bind,sendto,sendmsg,sendmmsg";

// guest/init made /mnt and /cache; the backing tree is on the test's disk.
constexpr std::string_view kMnt = "/mnt";

std::string Mnt(std::string_view name) { return absl::StrCat(kMnt, "/", name); }

absl::StatusOr<FileDescriptor> Open(std::string_view path, int flags,
                                    mode_t mode = 0) {
  return backing::Openat(DirFd::Cwd(), path, flags, mode);
}

// Drives every operation of the daemon's fuse_lowlevel_ops (MakeFuseOps,
// dcfs/fuse_ops.cc) through the mount, so that a path use in any of them
// is seen. Not driven: access, which the kernel never sends under
// default_permissions (which dcfs requires); init and destroy are the
// mount and the unmount; readdir and readdirplus are the kernel's choice
// for each listing (the large directory takes several of either).
absl::Status Workload() {
  // Lookups and reads of what was there before the mount, then a directory
  // listing of everything.
  RETURN_IF_ERROR(syscalls::stat(Mnt("dir/old")).status());
  RETURN_IF_ERROR(testonly::ReadFileToString(Mnt("dir/old")).status());
  RETURN_IF_ERROR(Snapshot(kMnt).status());
  // Creates, writes and reads.
  RETURN_IF_ERROR(Mkdir(Mnt("new")));
  RETURN_IF_ERROR(WriteFile(Mnt("new/f"), "written"));
  RETURN_IF_ERROR(testonly::ReadFileToString(Mnt("new/f")).status());
  RETURN_IF_ERROR(syscalls::chmod(Mnt("new/f"), 0600));
  RETURN_IF_ERROR(backing::Fchownat(DirFd::Cwd(), Mnt("new/f"), 1, 1, 0));
  RETURN_IF_ERROR(backing::Truncate(Mnt("new/f"), 1));
  constexpr struct timespec kTimes[2] = {{.tv_sec = 1, .tv_nsec = 0},
                                         {.tv_sec = 2, .tv_nsec = 0}};
  RETURN_IF_ERROR(backing::Utimensat(DirFd::Cwd(), Mnt("new/f"), kTimes, 0));
  {
    // An open that truncates, then the operations on an open file.
    ASSIGN_OR_RETURN(FileDescriptor fd, Open(Mnt("new/f"), O_RDWR | O_TRUNC));
    RETURN_IF_ERROR(backing::Write(fd, "abc", 3).status());
    RETURN_IF_ERROR(backing::Futimens(fd, kTimes));
    RETURN_IF_ERROR(backing::Fallocate(fd, 0, 0, 4096));
    RETURN_IF_ERROR(backing::Fsync(fd));
    int flags = 0;
    RETURN_IF_ERROR(backing::Ioctl(fd, FS_IOC_GETFLAGS, &flags).status());
    RETURN_IF_ERROR(backing::Ioctl(fd, FS_IOC_SETFLAGS, &flags).status());
    ASSIGN_OR_RETURN(FileDescriptor copy,
                     Open(Mnt("new/copy"), O_RDWR | O_CREAT, 0644));
    RETURN_IF_ERROR(backing::CopyFileRange(fd, 0, copy, 0, 3, 0).status());
  }
  RETURN_IF_ERROR(syscalls::statfs(kMnt).status());
  RETURN_IF_ERROR(
      backing::Mknodat(DirFd::Cwd(), Mnt("new/fifo"), S_IFIFO | 0644, 0));
  {
    // O_TMPFILE: the tmpfile operation.
    ASSIGN_OR_RETURN(FileDescriptor tmp,
                     Open(Mnt("new"), O_RDWR | O_TMPFILE, 0600));
  }
  {
    // fsync of a directory: fsyncdir.
    ASSIGN_OR_RETURN(FileDescriptor dir,
                     Open(Mnt("new"), O_RDONLY | O_DIRECTORY));
    RETURN_IF_ERROR(backing::Fsync(dir));
  }
  // xattrs, which dcfs makes on a /proc/self/fd magic link where the
  // backing object is held by an O_PATH descriptor (the rule's item 5).
  std::string value = "v";
  RETURN_IF_ERROR(backing::Setxattr(
      Mnt("new/f"), "user.dcfs",
      std::span(reinterpret_cast<const uint8_t *>(value.data()), value.size()),
      0));
  constexpr size_t kXattrBuffer = 64;  // "v" and the one name set
  char buf[kXattrBuffer];
  RETURN_IF_ERROR(
      backing::Getxattr(Mnt("new/f"), "user.dcfs", buf, sizeof(buf)).status());
  RETURN_IF_ERROR(backing::Listxattr(Mnt("new/f"), buf, sizeof(buf)).status());
  RETURN_IF_ERROR(backing::Removexattr(Mnt("new/f"), "user.dcfs"));
  // Links and renames, with each flag.
  RETURN_IF_ERROR(syscalls::symlink("f", Mnt("new/link")));
  RETURN_IF_ERROR(syscalls::readlink(Mnt("new/link")).status());
  RETURN_IF_ERROR(backing::Linkat(DirFd::Cwd(), Mnt("new/f"), DirFd::Cwd(),
                                  Mnt("new/hard"), 0));
  RETURN_IF_ERROR(syscalls::rename(Mnt("new/f"), Mnt("dir/moved")));
  RETURN_IF_ERROR(syscalls::rename(Mnt("dir/old"), Mnt("new/old")));
  RETURN_IF_ERROR(backing::Renameat2(DirFd::Cwd(), Mnt("new/old"), DirFd::Cwd(),
                                     Mnt("new/copy"), RENAME_EXCHANGE));
  RETURN_IF_ERROR(backing::Renameat2(DirFd::Cwd(), Mnt("new/copy"),
                                     DirFd::Cwd(), Mnt("new/kept"),
                                     RENAME_NOREPLACE));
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

TEST(FdsNeverPathsTest, TheMountedDaemonResolvesNoPathFromCwdOrRoot) {
  std::string src = absl::StrCat(TestTmp(), "/src");
  ASSERT_THAT(Mkdir(src), IsOk());
  ASSERT_THAT(Mkdir(absl::StrCat(src, "/dir")), IsOk());
  ASSERT_THAT(WriteFile(absl::StrCat(src, "/dir/old"), "old"), IsOk());
  // The program strace runs is a link named mount.dcfs, for the binary's
  // argv[0] dispatch.
  std::string bin = absl::StrCat(TestTmp(), "/bin");
  ASSERT_THAT(Mkdir(bin), IsOk());
  std::string helper = absl::StrCat(bin, "/mount.dcfs");
  ASSERT_THAT(syscalls::symlink(kDcfsBinary, helper), IsOk());
  std::string log = absl::StrCat(TestTmp(), "/strace.log");

  ASSERT_OK_AND_ASSIGN(
      std::unique_ptr<DcfsMount> mount,
      DcfsMount::Start(
          {.source = src,
           .mountpoint = std::string(kMnt),
           .cache_db = "/cache/dcfs.db",
           // strace(1): -f follows the daemon's threads, -qq
           // leaves out the attach and exit messages, %file is
           // every syscall that takes a file name, and the rest
           // are those that take a socket address.
           .run_under = {"/usr/bin/strace", "-f", "-qq", "-e",
                         std::string(kTracedCalls), "-o", log, "--", helper}}));
  EXPECT_THAT(Workload(), IsOk());
  ASSERT_THAT(mount->Unmount(), IsOk());

  ASSERT_OK_AND_ASSIGN(std::string trace, testonly::ReadFileToString(log));
  ASSERT_OK_AND_ASSIGN(std::vector<std::string> uses,
                       PathUsesAfterMount(trace));
  // libfuse's mtab handling, the rule's one exemption (russ, 2026-12-11:
  // "Let's not use IGNORE_MTAB, and instead permit that as the one path
  // exemption"): permanent, not a finding.
  Explained explained =
      ExplainUses(WithoutLibfuseMtab(uses, kMnt), kKnownFindings);
  EXPECT_THAT(explained.unexplained, IsEmpty())
      << "the daemon resolved these paths after its mount:\n"
      << absl::StrJoin(explained.unexplained, "\n");
  EXPECT_THAT(explained.unseen, IsEmpty())
      << "known findings no syscall made any more: remove their rows";
  if (HasFailure()) LOG(INFO) << "the daemon's strace log:\n" << trace;
}

// The startup's own errors, in its by-path part (PrepareDaemon), mount
// nothing and say why: no dcfs.cache_db, and a cache database directory that
// cannot be made.
TEST(FdsNeverPathsTest, StartupErrorsMountNothing) {
  std::string src = absl::StrCat(TestTmp(), "/errors_src");
  ASSERT_THAT(Mkdir(src), IsOk());
  // mount.dcfs by its name (argv[0] dispatch), run by a shell that leaves
  // dcfs.cache_db out; DcfsMount's own arguments become the shell's unused
  // positional parameters.
  std::string bin = absl::StrCat(TestTmp(), "/errors_bin");
  ASSERT_THAT(Mkdir(bin), IsOk());
  std::string helper = absl::StrCat(bin, "/mount.dcfs");
  ASSERT_THAT(syscalls::symlink(kDcfsBinary, helper), IsOk());
  absl::StatusOr<std::unique_ptr<DcfsMount>> no_cache = DcfsMount::Start(
      {.source = src,
       .mountpoint = std::string(kMnt),
       .cache_db = "/cache/unused.db",
       .run_under = {"/bin/sh", "-c",
                     absl::StrCat("exec ", helper, " -o dcfs.foreground ", src,
                                  " ", kMnt),
                     "sh"}});
  EXPECT_THAT(no_cache,
              absl_testing::StatusIs(testing::_,
                                     HasSubstr("dcfs.cache_db is required")));
  absl::StatusOr<std::unique_ptr<DcfsMount>> no_dir =
      DcfsMount::Start({.source = src,
                        .mountpoint = std::string(kMnt),
                        .cache_db = "/tmp/no/such/dir/x.db"});
  EXPECT_THAT(no_dir,
              absl_testing::StatusIs(
                  testing::_, HasSubstr("creating cache database directory")));
}

// In a child, in a mount namespace of its own whose /run is a tmpfs: the
// mount helper fails to start dcfs, saying `says`, when the lock directory
// /run/dcfs is a file (its open fails, before the mount: OpenDaemonDirs) or
// a read-only filesystem (the lock file cannot be made, after the mount:
// HoldDaemonLock). Any mount left behind goes with the namespace.
absl::Status StartFailsWithLockDir(bool as_file, std::string_view says) {
  RETURN_IF_ERROR(syscalls::unshare(CLONE_NEWNS));
  RETURN_IF_ERROR(
      backing::Mount("none", "/", nullptr, MS_REC | MS_PRIVATE, nullptr));
  RETURN_IF_ERROR(backing::Mount("tmpfs", "/run", "tmpfs", 0, nullptr));
  if (as_file) {
    RETURN_IF_ERROR(WriteFile("/run/dcfs"));
  } else {
    RETURN_IF_ERROR(Mkdir("/run/dcfs"));
    RETURN_IF_ERROR(
        backing::Mount("tmpfs", "/run/dcfs", "tmpfs", MS_RDONLY, nullptr));
  }
  std::string src =
      absl::StrCat(TestTmp(), as_file ? "/lock_file_src" : "/lock_ro_src");
  RETURN_IF_ERROR(Mkdir(src));
  std::vector<std::string> argv = {
      "mount.dcfs", "-o",
      absl::StrCat("dcfs.cache_db=/cache/", as_file ? "lf" : "lr", ".db"), src,
      std::string(kMnt)};
  ASSIGN_OR_RETURN(ProgramRun run,
                   RunProgram(kDcfsBinary, argv, Capture::kOutput));
  if (run.wait_status == 0 || !absl::StrContains(run.output, says)) {
    return InternalErrorBuilder() << "mount.dcfs ended with wait status "
                                  << run.wait_status << ": " << run.output;
  }
  return absl::OkStatus();
}

TEST(FdsNeverPathsTest, ALockDirectoryThatCannotBeUsedStopsTheStart) {
  for (auto [as_file, says] :
       {std::pair<bool, std::string_view>{true, "/run/dcfs"},
        std::pair<bool, std::string_view>{false, "lock"}}) {
    ASSERT_OK_AND_ASSIGN(pid_t child, syscalls::fork());
    if (child == 0) {
      absl::Status done = StartFailsWithLockDir(as_file, says);
      if (!done.ok()) LOG(ERROR) << done;
      syscalls::_exit(done.ok() ? 0 : 1);
    }
    int wait_status = -1;
    ASSERT_THAT(syscalls::waitpid(child, &wait_status, 0), IsOk());
    EXPECT_EQ(wait_status, 0) << (as_file ? "a file" : "read-only");
  }
}

}  // namespace
}  // namespace dcfs
