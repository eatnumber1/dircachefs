// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
// DESTROY with files open (DirCacheFS::Destroy). A SIGTERM ends the
// daemon's loop while a reader and a writer still hold files open: the kernel
// sends no RELEASE, so DESTROY finds the files in the daemon's open files. It
// takes its last look at the one open for reading (a held fill through the
// descriptor the daemon holds), ends the writes of the one open for writing
// (its attributes stay unknown), and the shutdown is still recorded clean. A
// close just before an unmount cannot make this happen on every run (its
// RELEASE may or may not be read before the connection is aborted:
// fs/fuse/file.c fuse_file_put, fs/fuse/inode.c fuse_conn_destroy, Linux v6.12
// and v6.18), so the files stay open here.
#include <fcntl.h>
#include <linux/capability.h>
#include <sys/wait.h>

#include <csignal>
#include <cstddef>
#include <cstdint>
#include <ctime>
#include <memory>
#include <span>
#include <string>
#include <string_view>

#include "absl/status/status.h"
#include "absl/status/status_matchers.h"
#include "absl/status/statusor.h"
#include "absl/strings/match.h"
#include "absl/strings/str_cat.h"
#include "dcfs/backing_syscalls.h"
#include "dcfs/fd.h"
#include "dcfs/status.h"
#include "dcfs/syscalls.h"
#include "dcfs/syscalls_process.h"
#include "dcfs/testonly/assert_ok_and_assign.h"
#include "dcfs/testonly/files.h"
#include "dcfs/testonly/process.h"
#include "gmock/gmock.h"
#include "gtest/gtest.h"
#include "test/qemu/guest/guest.h"

namespace dcfs {
namespace {

using ::absl_testing::IsOk;
using ::absl_testing::IsOkAndHolds;
using ::absl_testing::StatusIs;

TEST(DestroyWithOpenFileTest, TheShutdownIsCleanAndRecordedClean) {
  std::string src = absl::StrCat(TestTmp(), "/destroy_open_src");
  std::string mnt = "/mnt";
  std::string cache = "/cache/destroy_open.db";
  ASSERT_THAT(Mkdir(src), IsOk());
  ASSERT_THAT(WriteStringToFile(absl::StrCat(src, "/f"), "content"), IsOk());
  ASSERT_THAT(WriteStringToFile(absl::StrCat(src, "/w"), ""), IsOk());
  MountSpec spec = {.source = src, .mountpoint = mnt, .cache_db = cache};

  ASSERT_OK_AND_ASSIGN(std::unique_ptr<DcfsMount> daemon,
                       DcfsMount::Start(spec));
  ASSERT_OK_AND_ASSIGN(pid_t pid, daemon->Running());
  // The OPEN has been replied to when open returns: the daemon holds the file.
  // One file is held for reading and one for writing: Destroy takes a
  // different branch for each.
  ASSERT_OK_AND_ASSIGN(FileDescriptor reader,
                       syscalls::open(absl::StrCat(mnt, "/f"), O_RDONLY));
  ASSERT_OK_AND_ASSIGN(FileDescriptor writer,
                       syscalls::open(absl::StrCat(mnt, "/w"), O_WRONLY));
  ASSERT_THAT(Write(writer, "written", 7), IsOk());
  ASSERT_THAT(syscalls::kill(pid, SIGTERM), IsOk());
  // The daemon leaves the mount, dead, as it does on any SIGTERM.
  ASSERT_OK_AND_ASSIGN(int wait_status, daemon->Reap());
  EXPECT_TRUE(WIFEXITED(wait_status) && WEXITSTATUS(wait_status) == 0)
      << "wait status " << wait_status;
  // A passthrough write needs no daemon: it reaches the backing file through
  // the dead mount (kernel_facts_dead_mount_test, DeadMountFactsTest).
  ASSERT_THAT(Write(writer, "+more", 5), IsOkAndHolds(5));
  // The dead mount answers the close with ENOTCONN, which is its own answer.
  EXPECT_THAT(reader.Close(), StatusIs(absl::StatusCode::kFailedPrecondition));
  EXPECT_THAT(writer.Close(), StatusIs(absl::StatusCode::kFailedPrecondition));
  ASSERT_THAT(RunCommand({"/bin/umount", mnt}), IsOk());
  std::string w = absl::StrCat(src, "/w");
  EXPECT_THAT(ReadFileToString(w), IsOkAndHolds("written+more"));

  ASSERT_OK_AND_ASSIGN(std::unique_ptr<DcfsMount> again,
                       DcfsMount::Start(spec));
  ASSERT_OK_AND_ASSIGN(std::string log, again->Log());
  EXPECT_FALSE(absl::StrContains(log, "did not shut down cleanly")) << log;
  // The written file's attributes are read again, not served from DESTROY's
  // moment: the write after it is in them.
  ASSERT_OK_AND_ASSIGN(struct stat served,
                       Fstatat(DirFd::Cwd(), absl::StrCat(mnt, "/w")));
  ASSERT_OK_AND_ASSIGN(struct stat stored, Fstatat(DirFd::Cwd(), w));
  EXPECT_EQ(served.st_size, 12);
  EXPECT_EQ(served.st_mtim.tv_sec, stored.st_mtim.tv_sec);
  EXPECT_EQ(served.st_mtim.tv_nsec, stored.st_mtim.tv_nsec);
  EXPECT_THAT(again->Unmount(), IsOk());
}

// A version 2 file capability granting CAP_NET_RAW (struct vfs_cap_data,
// include/uapi/linux/capability.h (Linux v7.3-rc7)).
vfs_cap_data FileCapability() {
  vfs_cap_data capability{};
  capability.magic_etc = VFS_CAP_REVISION_2;
  capability.data[0].permitted = 1U << CAP_NET_RAW;
  return capability;
}

// The errno name of reading `path`'s security.capability, or "cap".
std::string Capability(std::string_view path) {
  vfs_cap_data got{};
  absl::StatusOr<size_t> n =
      Getxattr(path, "security.capability", &got, sizeof(got));
  if (!n.ok()) return ErrnoToErrorName(StatusToErrno(n.status()));
  return "cap";
}

// A file with a capability, open for writing at DESTROY, whose capability a
// getxattr through dcfs recorded during the open: a write through the dead
// mount removes it on the backing alone (the kernel's file_remove_privs of
// the FUSE file gets ENOTCONN, so the backing's own removes it:
// kernel_facts_dead_mount_test, DeadMountFactsTest), and the clean start that
// follows serves it as gone, not from the record.
TEST(DestroyWithOpenFileTest, ACapabilityAWriteAfterItRemovedIsNotServed) {
  std::string src = absl::StrCat(TestTmp(), "/destroy_cap_src");
  std::string mnt = "/mnt";
  std::string cache = "/cache/destroy_cap.db";
  std::string c = absl::StrCat(src, "/c");
  ASSERT_THAT(Mkdir(src), IsOk());
  ASSERT_THAT(WriteStringToFile(c, "content"), IsOk());
  vfs_cap_data capability = FileCapability();
  ASSERT_THAT(
      Setxattr(c, "security.capability",
                        std::span<const uint8_t>(
                            reinterpret_cast<const uint8_t *>(&capability),
                            sizeof(capability)),
                        0),
      IsOk());
  MountSpec spec = {.source = src, .mountpoint = mnt, .cache_db = cache};

  ASSERT_OK_AND_ASSIGN(std::unique_ptr<DcfsMount> daemon,
                       DcfsMount::Start(spec));
  ASSERT_OK_AND_ASSIGN(pid_t pid, daemon->Running());
  ASSERT_OK_AND_ASSIGN(FileDescriptor writer,
                       syscalls::open(absl::StrCat(mnt, "/c"), O_WRONLY));
  ASSERT_EQ(Capability(absl::StrCat(mnt, "/c")), "cap");
  ASSERT_THAT(syscalls::kill(pid, SIGTERM), IsOk());
  ASSERT_OK_AND_ASSIGN(int wait_status, daemon->Reap());
  ASSERT_TRUE(WIFEXITED(wait_status) && WEXITSTATUS(wait_status) == 0)
      << "wait status " << wait_status;
  ASSERT_THAT(Write(writer, "x", 1), IsOkAndHolds(1));
  EXPECT_THAT(writer.Close(), StatusIs(absl::StatusCode::kFailedPrecondition));
  ASSERT_THAT(RunCommand({"/bin/umount", mnt}), IsOk());
  ASSERT_EQ(Capability(c), "ENODATA");

  ASSERT_OK_AND_ASSIGN(std::unique_ptr<DcfsMount> again,
                       DcfsMount::Start(spec));
  EXPECT_EQ(Capability(absl::StrCat(mnt, "/c")), "ENODATA");
  EXPECT_THAT(again->Unmount(), IsOk());
}

// A read through a file still open at DESTROY moved the backing file's
// access time; DESTROY's last look at the file (its held fill) records it,
// so the clean start that follows serves it, not the one from before the
// read.
TEST(DestroyWithOpenFileTest, TheAccessTimeOfAReadBeforeItIsKept) {
  std::string src = absl::StrCat(TestTmp(), "/destroy_read_src");
  std::string mnt = "/mnt";
  std::string cache = "/cache/destroy_read.db";
  std::string f = absl::StrCat(src, "/f");
  ASSERT_THAT(Mkdir(src), IsOk());
  ASSERT_THAT(WriteStringToFile(f, "content"), IsOk());
  // chosen: one second after the epoch, older than the modification time,
  // so that relatime moves it at the read (fs/inode.c:relatime_need_update).
  struct timespec times[2] = {{.tv_sec = 1, .tv_nsec = 0},
                              {.tv_sec = 0, .tv_nsec = UTIME_OMIT}};
  ASSERT_THAT(Utimensat(DirFd::Cwd(), f, times, 0), IsOk());
  MountSpec spec = {.source = src, .mountpoint = mnt, .cache_db = cache};

  ASSERT_OK_AND_ASSIGN(std::unique_ptr<DcfsMount> daemon,
                       DcfsMount::Start(spec));
  ASSERT_OK_AND_ASSIGN(pid_t pid, daemon->Running());
  ASSERT_OK_AND_ASSIGN(FileDescriptor reader,
                       syscalls::open(absl::StrCat(mnt, "/f"), O_RDONLY));
  char byte = 0;
  ASSERT_THAT(Read(reader, &byte, 1), IsOkAndHolds(1));
  ASSERT_OK_AND_ASSIGN(struct stat after_read,
                       Fstatat(DirFd::Cwd(), f));
  ASSERT_GT(after_read.st_atim.tv_sec, 1) << "the read moved no access time";
  ASSERT_THAT(syscalls::kill(pid, SIGTERM), IsOk());
  ASSERT_OK_AND_ASSIGN(int wait_status, daemon->Reap());
  ASSERT_TRUE(WIFEXITED(wait_status) && WEXITSTATUS(wait_status) == 0)
      << "wait status " << wait_status;
  EXPECT_THAT(reader.Close(), StatusIs(absl::StatusCode::kFailedPrecondition));
  ASSERT_THAT(RunCommand({"/bin/umount", mnt}), IsOk());

  ASSERT_OK_AND_ASSIGN(std::unique_ptr<DcfsMount> again,
                       DcfsMount::Start(spec));
  ASSERT_OK_AND_ASSIGN(struct stat served,
                       Fstatat(DirFd::Cwd(), absl::StrCat(mnt, "/f")));
  ASSERT_OK_AND_ASSIGN(struct stat stored, Fstatat(DirFd::Cwd(), f));
  EXPECT_EQ(served.st_atim.tv_sec, stored.st_atim.tv_sec);
  EXPECT_EQ(served.st_atim.tv_nsec, stored.st_atim.tv_nsec);
  EXPECT_THAT(again->Unmount(), IsOk());
}

}  // namespace
}  // namespace dcfs
