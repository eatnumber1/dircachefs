// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
// DESTROY with files open (DirCacheFS::Destroy). A SIGTERM ends the
// daemon's loop while a reader and a writer still hold files open: the kernel
// sends no RELEASE, so DESTROY finds the files in the daemon's open files. It
// keeps the attributes of both unknown and keeps the writer's mutation row,
// so the shutdown is not recorded clean (formal/dcfs_steps.tla, StopKeepsF:
// the dead mount may still write). A close just before an
// unmount cannot make this happen on every run (its
// RELEASE may or may not be read before the connection is aborted:
// fs/fuse/file.c fuse_file_put, fs/fuse/inode.c fuse_conn_destroy, Linux v6.12
// and v6.18), so the files stay open here.
#include <fcntl.h>
#include <linux/capability.h>
// include-cleaner looks for the SIG* macros in <signal.h>, not <csignal>.
// NOLINTNEXTLINE(modernize-deprecated-headers): the macros' header
#include <signal.h>
#include <sys/mman.h>
#include <sys/mount.h>  // IWYU pragma: keep (MNT_DETACH)
#include <sys/statfs.h>
#include <sys/wait.h>
#include <unistd.h>

#include <array>
#include <bit>
#include <cerrno>
#include <csignal>
#include <cstddef>
#include <cstdint>
#include <ctime>
#include <memory>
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
#include "absl/status/statusor.h"
#include "absl/strings/ascii.h"
#include "absl/strings/match.h"
#include "absl/strings/numbers.h"
#include "absl/strings/str_cat.h"
#include "absl/strings/str_split.h"
#include "absl/strings/strip.h"
#include "bedrock/backing_syscalls.h"
#include "bedrock/fd.h"
#include "bedrock/fusectl.h"
#include "bedrock/status.h"
#include "bedrock/syscalls.h"
#include "bedrock/syscalls_process.h"
#include "bedrock/testonly/assert_ok_and_assign.h"
#include "bedrock/testonly/case_name.h"
#include "bedrock/testonly/files.h"
#include "bedrock/testonly/process.h"
#include "dcfs/dcfs_ioctl.h"
#include "dcfs/dcfs_ioctl_request.h"  // IWYU pragma: keep
#include "gmock/gmock.h"
#include "gtest/gtest.h"
#include "test/qemu/guest/backing_probes.h"
#include "test/qemu/guest/daemon_costs.h"
#include "test/qemu/guest/dcfs_mount.h"
#include "test/qemu/guest/guest.h"

namespace dcfs {
namespace {

using ::absl_testing::IsOk;
using ::absl_testing::IsOkAndHolds;
using ::absl_testing::StatusIs;
using ::testing::Pair;
using ::testing::UnorderedElementsAre;

TEST(DestroyWithOpenFileTest, TheShutdownWithAWriterLeftIsNotClean) {
  std::string src = absl::StrCat(TestTmp(), "/destroy_open_src");
  std::string mnt = "/mnt";
  std::string cache = "/cache/destroy_open.db";
  ASSERT_THAT(Mkdir(src), IsOk());
  ASSERT_THAT(WriteStringToFile(absl::StrCat(src, "/f"), "content"), IsOk());
  ASSERT_THAT(WriteStringToFile(absl::StrCat(src, "/w"), ""), IsOk());
  MountSpec spec = {.source = src, .mountpoint = mnt, .cache_db = cache};

  ASSERT_OK_AND_ASSIGN(std::unique_ptr<DaemonMount> daemon,
                       StartDcfsMount(spec));
  ASSERT_OK_AND_ASSIGN(pid_t pid, daemon->Running());
  // The OPEN has been replied to when open returns: the daemon holds the file.
  // One file is held for reading and one for writing: Destroy takes a
  // different branch for each.
  ASSERT_OK_AND_ASSIGN(FileDescriptor reader,
                       syscalls::open(absl::StrCat(mnt, "/f"), O_RDONLY));
  ASSERT_OK_AND_ASSIGN(FileDescriptor writer,
                       syscalls::open(absl::StrCat(mnt, "/w"), O_WRONLY));
  ASSERT_THAT(BackingWrite(writer, "written", 7), IsOk());
  ASSERT_THAT(syscalls::kill(pid, SIGTERM), IsOk());
  // The daemon leaves the mount, dead, as it does on any SIGTERM.
  ASSERT_OK_AND_ASSIGN(int wait_status, daemon->Reap());
  EXPECT_TRUE(WIFEXITED(wait_status) && WEXITSTATUS(wait_status) == 0)
      << "wait status " << wait_status;
  // A passthrough write needs no daemon: it reaches the backing file through
  // the dead mount (kernel_facts_dead_mount_test, DeadMountFactsTest).
  ASSERT_THAT(BackingWrite(writer, "+more", 5), IsOkAndHolds(5));
  // No close asks the dead daemon anything (FOPEN_NOFLUSH), so none fails.
  EXPECT_THAT(reader.Close(), IsOk());
  EXPECT_THAT(writer.Close(), IsOk());
  ASSERT_THAT(RunCommand({"/bin/umount", mnt}), IsOk());
  std::string w = absl::StrCat(src, "/w");
  EXPECT_THAT(ReadFileToString(w), IsOkAndHolds("written+more"));

  ASSERT_OK_AND_ASSIGN(std::unique_ptr<DaemonMount> again,
                       StartDcfsMount(spec));
  ASSERT_OK_AND_ASSIGN(std::string log, again->Log());
  EXPECT_TRUE(absl::StrContains(log, "did not shut down cleanly")) << log;
  // The written file's attributes are read again, not served from DESTROY's
  // moment: the write after it is in them.
  ASSERT_OK_AND_ASSIGN(struct stat served,
                       BackingFstatat(DirFd::kCwd, absl::StrCat(mnt, "/w")));
  ASSERT_OK_AND_ASSIGN(struct stat stored, BackingFstatat(DirFd::kCwd, w));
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
      BackingGetxattr(path, "security.capability", &got, sizeof(got));
  if (!n.ok()) return ErrnoToErrorName(StatusToErrno(n.status()));
  return "cap";
}

// fusectl at /sys/fs/fuse/connections, the administrator's; guest/init
// does not mount it, as a machine without systemd may not. dcfs's start
// does not read it: it mounts fusectl for itself (bedrock/fusectl.h).
constexpr std::string_view kFusectl = "/sys/fs/fuse/connections";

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
      BackingSetxattr(
          c, "security.capability",
          std::bit_cast<std::array<uint8_t, sizeof(capability)>>(capability),
          0),
      IsOk());
  MountSpec spec = {.source = src, .mountpoint = mnt, .cache_db = cache};

  ASSERT_OK_AND_ASSIGN(std::unique_ptr<DaemonMount> daemon,
                       StartDcfsMount(spec));
  ASSERT_OK_AND_ASSIGN(pid_t pid, daemon->Running());
  ASSERT_OK_AND_ASSIGN(FileDescriptor writer,
                       syscalls::open(absl::StrCat(mnt, "/c"), O_WRONLY));
  ASSERT_EQ(Capability(absl::StrCat(mnt, "/c")), "cap");
  ASSERT_THAT(syscalls::kill(pid, SIGTERM), IsOk());
  ASSERT_OK_AND_ASSIGN(int wait_status, daemon->Reap());
  ASSERT_TRUE(WIFEXITED(wait_status) && WEXITSTATUS(wait_status) == 0)
      << "wait status " << wait_status;
  ASSERT_THAT(BackingWrite(writer, "x", 1), IsOkAndHolds(1));
  EXPECT_THAT(writer.Close(), IsOk());
  ASSERT_THAT(RunCommand({"/bin/umount", mnt}), IsOk());
  ASSERT_EQ(Capability(c), "ENODATA");

  ASSERT_OK_AND_ASSIGN(std::unique_ptr<DaemonMount> again,
                       StartDcfsMount(spec));
  EXPECT_EQ(Capability(absl::StrCat(mnt, "/c")), "ENODATA");
  EXPECT_THAT(again->Unmount(), IsOk());
}

// A read through a file still open at DESTROY moved the backing file's
// access time; DESTROY leaves the held file's attributes unknown, so the
// clean start that follows reads and serves it, not the one from before
// the read.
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
  ASSERT_THAT(BackingUtimensat(DirFd::kCwd, f, times, 0), IsOk());
  MountSpec spec = {.source = src, .mountpoint = mnt, .cache_db = cache};

  ASSERT_OK_AND_ASSIGN(std::unique_ptr<DaemonMount> daemon,
                       StartDcfsMount(spec));
  ASSERT_OK_AND_ASSIGN(pid_t pid, daemon->Running());
  ASSERT_OK_AND_ASSIGN(FileDescriptor reader,
                       syscalls::open(absl::StrCat(mnt, "/f"), O_RDONLY));
  char byte = 0;
  ASSERT_THAT(BackingRead(reader, &byte, 1), IsOkAndHolds(1));
  ASSERT_OK_AND_ASSIGN(struct stat after_read, BackingFstatat(DirFd::kCwd, f));
  ASSERT_GT(after_read.st_atim.tv_sec, 1) << "the read moved no access time";
  ASSERT_THAT(syscalls::kill(pid, SIGTERM), IsOk());
  ASSERT_OK_AND_ASSIGN(int wait_status, daemon->Reap());
  ASSERT_TRUE(WIFEXITED(wait_status) && WEXITSTATUS(wait_status) == 0)
      << "wait status " << wait_status;
  EXPECT_THAT(reader.Close(), IsOk());
  ASSERT_THAT(RunCommand({"/bin/umount", mnt}), IsOk());

  ASSERT_OK_AND_ASSIGN(std::unique_ptr<DaemonMount> again,
                       StartDcfsMount(spec));
  ASSERT_OK_AND_ASSIGN(struct stat served,
                       BackingFstatat(DirFd::kCwd, absl::StrCat(mnt, "/f")));
  ASSERT_OK_AND_ASSIGN(struct stat stored, BackingFstatat(DirFd::kCwd, f));
  EXPECT_EQ(served.st_atim.tv_sec, stored.st_atim.tv_sec);
  EXPECT_EQ(served.st_atim.tv_nsec, stored.st_atim.tv_nsec);
  EXPECT_THAT(again->Unmount(), IsOk());
}

constexpr std::string_view kTestutil = "/test/data/testutil";

// Waits, with no timer, until the daemon `daemon` counting into `counters`
// (CountInto) has seen every dead connection gone (the counters' line
// "dead_connections_gone", dcfs/testonly/cost_counter.h). It looks at the
// session loop's wake-ups (DirCacheFS::CheckDeadConnections): after a
// request's reply, or an IN_DELETE of its fusectl mount (Linux 6.17 on;
// kernel_facts_fusectl_test), so the caller makes a request first.
absl::Status WaitForDeadConnectionsGone(const std::string &counters,
                                        const DaemonMount &daemon) {
  ASSIGN_OR_RETURN(pid_t pid, daemon.Running());
  return RunCommand({std::string(kTestutil), "waitcount", counters,
                     "dead_connections_gone>=1", "--", absl::StrCat(pid)});
}

// What the start logs when it finds a connection of an earlier run alive
// (DirCacheFS::KeepForDeadConnections).
constexpr std::string_view kKept =
    "FUSE connection(s) of earlier runs of this cache live on";

// A writer still holding a file open on the dead mount of a run goes on
// writing it (a passthrough write needs no daemon). The next start finds
// the run's FUSE connection alive in its fusectl mount and keeps the file
// unknown (row F1630, option 1; formal/dcfs_steps.tla, DeadOpenRow): what
// it serves of the file is the backing's, not a record taken before a
// write; the open's last close takes the connection away, which the next
// wake-up sees (DeadGone); and a clean stop then leaves the start after it
// nothing to keep.
enum class Stop { kDestroy, kCrash };

void ExpectTheDeadWriterKept(Stop stop) {
  ASSERT_THAT(MountFusectlAtSys(), IsOk());
  std::string tag = stop == Stop::kDestroy ? "destroy" : "crash";
  std::string src = absl::StrCat(TestTmp(), "/kept_src_", tag);
  std::string mnt = "/mnt";
  std::string cache = absl::StrCat("/cache/kept_", tag, ".db");
  std::string w = absl::StrCat(src, "/w");
  ASSERT_THAT(Mkdir(src), IsOk());
  ASSERT_THAT(WriteStringToFile(w, "ab"), IsOk());
  // stderrthreshold=0: the INFO lines the checks read.
  MountSpec spec = {.source = src,
                    .mountpoint = mnt,
                    .cache_db = cache,
                    .flags = {"stderrthreshold=0"}};

  ASSERT_OK_AND_ASSIGN(std::unique_ptr<DaemonMount> daemon,
                       StartDcfsMount(spec));
  ASSERT_OK_AND_ASSIGN(FileDescriptor writer,
                       syscalls::open(absl::StrCat(mnt, "/w"), O_WRONLY));
  if (stop == Stop::kDestroy) {
    ASSERT_OK_AND_ASSIGN(pid_t pid, daemon->Running());
    ASSERT_THAT(syscalls::kill(pid, SIGTERM), IsOk());
  } else {
    ASSERT_THAT(daemon->Kill(), IsOk());
  }
  ASSERT_THAT(daemon->Reap(), IsOk());
  // The writer keeps the dead mount busy: the administrator's `umount -l`.
  ASSERT_THAT(BackingUmount2(mnt, MNT_DETACH), IsOk());

  std::string counters = absl::StrCat("/tmp/kept_", tag, "-counters");
  ASSERT_THAT(CountInto(counters), IsOk());
  ASSERT_OK_AND_ASSIGN(std::unique_ptr<DaemonMount> again,
                       StartDcfsMount(spec));
  ASSERT_OK_AND_ASSIGN(std::string log, again->Log());
  EXPECT_TRUE(absl::StrContains(log, absl::StrCat("1 ", kKept))) << log;
  std::string served_w = absl::StrCat(mnt, "/w");
  ASSERT_OK_AND_ASSIGN(struct stat before,
                       BackingFstatat(DirFd::kCwd, served_w));
  EXPECT_EQ(before.st_size, 2);
  // The write the dead mount still passes through, then what dcfs serves.
  ASSERT_THAT(BackingPwrite(writer, "cdef", 4, 2), IsOkAndHolds(4));
  ASSERT_OK_AND_ASSIGN(struct stat after,
                       BackingFstatat(DirFd::kCwd, served_w));
  EXPECT_EQ(after.st_size, 6);
  // The last close takes the dead connection away (its superblock dies
  // with the detached mount's last hold: kernel_facts_fusectl_test); the
  // stat after it is a wake-up that sees it.
  EXPECT_THAT(writer.Close(), IsOk());
  ASSERT_OK_AND_ASSIGN(struct stat closed,
                       BackingFstatat(DirFd::kCwd, served_w));
  EXPECT_EQ(closed.st_size, 6);
  ASSERT_THAT(WaitForDeadConnectionsGone(counters, *again), IsOk());
  ASSERT_OK_AND_ASSIGN(log, again->Log());
  EXPECT_TRUE(absl::StrContains(log,
                                "every dead connection of this cache is "
                                "gone"))
      << log;
  ASSERT_THAT(again->Unmount(), IsOk());

  // A clean stop with nothing open: the next start keeps nothing.
  ASSERT_OK_AND_ASSIGN(std::unique_ptr<DaemonMount> third,
                       StartDcfsMount(spec));
  ASSERT_OK_AND_ASSIGN(log, third->Log());
  EXPECT_FALSE(absl::StrContains(log, kKept)) << log;
  EXPECT_FALSE(absl::StrContains(log, "did not shut down cleanly")) << log;
  ASSERT_OK_AND_ASSIGN(struct stat third_stat,
                       BackingFstatat(DirFd::kCwd, served_w));
  EXPECT_EQ(third_stat.st_size, 6);
  EXPECT_THAT(third->Unmount(), IsOk());
}

class DeadWriterStopTest
    : public testing::TestWithParam<bedrock::NamedInput<Stop>> {};

// NOLINTNEXTLINE(misc-override-with-different-visibility): gtest macro code
TEST_P(DeadWriterStopTest, TheWriterIsKept) {
  ExpectTheDeadWriterKept(GetParam().input);
}

// NOLINTNEXTLINE(modernize-type-traits): gtest macro expansion.
INSTANTIATE_TEST_SUITE_P(
    Cases, DeadWriterStopTest,
    testing::Values(
        bedrock::NamedInput<Stop>{"IsKeptAfterADestroy", Stop::kDestroy},
        bedrock::NamedInput<Stop>{"IsKeptAfterACrash", Stop::kCrash}),
    bedrock::CaseName());

// A crash with a reader of a file: the next start keeps it unknown while
// the connection lives, so what it serves is the backing's after a read
// through the dead mount (the access time); the reader's close takes the
// connection away, and the late close follows at the next wake-up.
TEST(DeadWriterTest, AReaderIsKeptUntilItGoes) {
  ASSERT_THAT(MountFusectlAtSys(), IsOk());
  MountSpec spec = {.source = absl::StrCat(TestTmp(), "/kept_read_src"),
                    .mountpoint = "/mnt",
                    .cache_db = "/cache/kept_read.db",
                    .flags = {"stderrthreshold=0"}};
  std::string r = absl::StrCat(spec.source, "/r");
  ASSERT_THAT(Mkdir(spec.source), IsOk());
  ASSERT_THAT(WriteStringToFile(r, "read me"), IsOk());
  // chosen: one second after the epoch, older than the modification time,
  // so that relatime moves it at the read (fs/inode.c:relatime_need_update).
  struct timespec times[2] = {{.tv_sec = 1, .tv_nsec = 0},
                              {.tv_sec = 0, .tv_nsec = UTIME_OMIT}};
  ASSERT_THAT(BackingUtimensat(DirFd::kCwd, r, times, 0), IsOk());
  ASSERT_OK_AND_ASSIGN(std::unique_ptr<DaemonMount> daemon,
                       StartDcfsMount(spec));
  ASSERT_OK_AND_ASSIGN(
      FileDescriptor reader,
      syscalls::open(absl::StrCat(spec.mountpoint, "/r"), O_RDONLY));
  ASSERT_THAT(daemon->Kill(), IsOk());
  ASSERT_THAT(daemon->Reap(), IsOk());
  ASSERT_THAT(BackingUmount2(spec.mountpoint, MNT_DETACH), IsOk());

  std::string counters = "/tmp/kept_read-counters";
  ASSERT_THAT(CountInto(counters), IsOk());
  ASSERT_OK_AND_ASSIGN(std::unique_ptr<DaemonMount> again,
                       StartDcfsMount(spec));
  ASSERT_OK_AND_ASSIGN(std::string log, again->Log());
  EXPECT_TRUE(absl::StrContains(log, absl::StrCat("1 ", kKept))) << log;
  std::string served_r = absl::StrCat(spec.mountpoint, "/r");
  ASSERT_THAT(BackingFstatat(DirFd::kCwd, served_r), IsOk());
  // Through the dead mount: a read.
  char byte = 0;
  ASSERT_THAT(BackingPread(reader, &byte, 1, 0), IsOkAndHolds(1));
  ASSERT_OK_AND_ASSIGN(struct stat backing_r, BackingFstatat(DirFd::kCwd, r));
  ASSERT_GT(backing_r.st_atim.tv_sec, 1) << "the read moved no access time";
  ASSERT_OK_AND_ASSIGN(struct stat served,
                       BackingFstatat(DirFd::kCwd, served_r));
  EXPECT_EQ(served.st_atim.tv_sec, backing_r.st_atim.tv_sec);
  EXPECT_EQ(served.st_atim.tv_nsec, backing_r.st_atim.tv_nsec);

  // The dead mount's last hold goes; the stat after it is a wake-up.
  EXPECT_THAT(reader.Close(), IsOk());
  ASSERT_THAT(BackingFstatat(DirFd::kCwd, served_r), IsOk());
  ASSERT_THAT(WaitForDeadConnectionsGone(counters, *again), IsOk());
  EXPECT_THAT(again->Unmount(), IsOk());
}

// The capability across the restart: a writer of a file with a capability
// holds it open on the dead mount; the next start keeps it for the dead
// connection, and a getxattr then is answered from the backing and not
// recorded (formal/dcfs_atime.tla, CapFillable), so after a write
// through the dead mount removes the capability on the backing alone, the
// next getxattr says it is gone.
TEST(DeadWriterTest, TheCapabilityItsWriteRemovesIsNotServed) {
  ASSERT_THAT(MountFusectlAtSys(), IsOk());
  std::string src = absl::StrCat(TestTmp(), "/kept_cap_src");
  std::string mnt = "/mnt";
  std::string cache = "/cache/kept_cap.db";
  std::string c = absl::StrCat(src, "/c");
  ASSERT_THAT(Mkdir(src), IsOk());
  ASSERT_THAT(WriteStringToFile(c, "content"), IsOk());
  vfs_cap_data capability = FileCapability();
  ASSERT_THAT(
      BackingSetxattr(
          c, "security.capability",
          std::bit_cast<std::array<uint8_t, sizeof(capability)>>(capability),
          0),
      IsOk());
  MountSpec spec = {.source = src, .mountpoint = mnt, .cache_db = cache};

  ASSERT_OK_AND_ASSIGN(std::unique_ptr<DaemonMount> daemon,
                       StartDcfsMount(spec));
  ASSERT_OK_AND_ASSIGN(pid_t pid, daemon->Running());
  ASSERT_OK_AND_ASSIGN(FileDescriptor writer,
                       syscalls::open(absl::StrCat(mnt, "/c"), O_WRONLY));
  ASSERT_THAT(syscalls::kill(pid, SIGTERM), IsOk());
  ASSERT_THAT(daemon->Reap(), IsOk());
  ASSERT_THAT(BackingUmount2(mnt, MNT_DETACH), IsOk());

  ASSERT_OK_AND_ASSIGN(std::unique_ptr<DaemonMount> again,
                       StartDcfsMount(spec));
  std::string served_c = absl::StrCat(mnt, "/c");
  ASSERT_EQ(Capability(served_c), "cap");
  ASSERT_THAT(BackingPwrite(writer, "x", 1, 0), IsOkAndHolds(1));
  ASSERT_EQ(Capability(c), "ENODATA");
  EXPECT_EQ(Capability(served_c), "ENODATA");
  EXPECT_THAT(writer.Close(), IsOk());
  EXPECT_THAT(again->Unmount(), IsOk());
}

// The fusectl descriptors process `pid` holds: those of its open files whose
// filesystem is fusectl, by descriptor number.
absl::StatusOr<std::vector<std::string>> FusectlDescriptors(pid_t pid) {
  std::string fds = absl::StrCat("/proc/", pid, "/fd");
  ASSIGN_OR_RETURN(std::vector<std::string> names, ListDirectory(fds));
  std::vector<std::string> fusectl;
  for (const std::string &name : names) {
    absl::StatusOr<struct statfs> fs =
        syscalls::statfs(absl::StrCat(fds, "/", name));
    if (fs.ok() && fs->f_type == kFusectlSuperMagic) fusectl.push_back(name);
  }
  return fusectl;
}

// dcfs mounts fusectl for itself, detached (row F1630; russ, 2026-12-19:
// "We should fail to start if fusectl is not mounted"): with nothing at
// /sys/fs/fuse/connections the crashed daemon's mount was fusectl's last,
// so the new start's mount makes every directory again with a new inode
// number (kernel_facts_fusectl_test,
// ARemountedFusectlRenumbersALiveConnection), and the dead connection is
// still judged alive, by its number (bedrock/fusectl.h, ConnectionLives).
// The daemon's fusectl mount is in no mount table.
TEST(DeadWriterTest, WithoutFusectlAtSysTheStartStillKeeps) {
  ASSERT_THAT(UnmountFusectlAtSys(), IsOk());
  std::string src = absl::StrCat(TestTmp(), "/no_fusectl_src");
  std::string mnt = "/mnt";
  ASSERT_THAT(Mkdir(src), IsOk());
  ASSERT_THAT(WriteStringToFile(absl::StrCat(src, "/w"), "ab"), IsOk());
  MountSpec spec = {.source = src,
                    .mountpoint = mnt,
                    .cache_db = "/cache/no_fusectl.db",
                    .flags = {"stderrthreshold=0"}};
  ASSERT_OK_AND_ASSIGN(std::unique_ptr<DaemonMount> daemon,
                       StartDcfsMount(spec));
  ASSERT_OK_AND_ASSIGN(FileDescriptor writer,
                       syscalls::open(absl::StrCat(mnt, "/w"), O_WRONLY));
  ASSERT_THAT(daemon->Kill(), IsOk());
  ASSERT_THAT(daemon->Reap(), IsOk());
  ASSERT_THAT(BackingUmount2(mnt, MNT_DETACH), IsOk());

  ASSERT_OK_AND_ASSIGN(std::unique_ptr<DaemonMount> again,
                       StartDcfsMount(spec));
  ASSERT_OK_AND_ASSIGN(std::string log, again->Log());
  EXPECT_TRUE(absl::StrContains(log, absl::StrCat("1 ", kKept))) << log;
  ASSERT_OK_AND_ASSIGN(pid_t pid, again->Running());
  EXPECT_THAT(FusectlDescriptors(pid), IsOkAndHolds(::testing::SizeIs(1)));
  ASSERT_OK_AND_ASSIGN(
      std::string mountinfo,
      ReadFileToString(absl::StrCat("/proc/", pid, "/mountinfo")));
  EXPECT_FALSE(absl::StrContains(mountinfo, " - fusectl ")) << mountinfo;
  ASSERT_THAT(FusectlMountedAtSys(), IsOkAndHolds(false));
  EXPECT_THAT(writer.Close(), IsOk());
  EXPECT_THAT(again->Unmount(), IsOk());
}

// --- Review D1 to D5 of F1555 -----------------------------------------------

absl::Status SetCapability(std::string_view path) {
  vfs_cap_data capability = FileCapability();
  return BackingSetxattr(
      path, "security.capability",
      std::bit_cast<std::array<uint8_t, sizeof(capability)>>(capability), 0);
}

// A dcfs over `src` with a writer of `src`/`name` that its stop (a SIGTERM,
// or a SIGKILL for a crash) leaves on the dead mount, which is then
// detached: the writer, on the dead mount.
absl::StatusOr<FileDescriptor> LeaveAWriter(const MountSpec &spec,
                                            std::string_view name, int flags,
                                            Stop stop) {
  ASSIGN_OR_RETURN(std::unique_ptr<DaemonMount> daemon, StartDcfsMount(spec));
  ASSIGN_OR_RETURN(
      FileDescriptor writer,
      syscalls::open(absl::StrCat(spec.mountpoint, "/", name), flags));
  if (stop == Stop::kDestroy) {
    ASSIGN_OR_RETURN(pid_t pid, daemon->Running());
    RETURN_IF_ERROR(syscalls::kill(pid, SIGTERM));
  } else {
    RETURN_IF_ERROR(daemon->Kill());
  }
  RETURN_IF_ERROR(daemon->Reap().status());
  RETURN_IF_ERROR(BackingUmount2(spec.mountpoint, MNT_DETACH));
  return writer;
}

// The daemon's count of the RELEASEs it ended, from `counters`; an error when
// it is not there, as the daemon writes it from the start, 0 too.
absl::StatusOr<uint64_t> ReleasesEnded(const std::string &counters) {
  ASSIGN_OR_RETURN(std::string text, ReadFileToString(counters));
  for (std::string_view line : absl::StrSplit(text, '\n')) {
    std::pair<std::string_view, std::string_view> kv =
        absl::StrSplit(line, ' ');
    uint64_t value = 0;
    if (kv.first == "ended.RELEASE" && absl::SimpleAtoi(kv.second, &value)) {
      return value;
    }
  }
  return NotFoundErrorBuilder()
         << "no counter ended.RELEASE in " << counters << ": " << text;
}

// Closes `fd`, an open on the daemon's mount, and waits, with no timer,
// until the daemon has ended its RELEASE, which the kernel sends in the
// background (fs/fuse/file.c:fuse_file_put, sync false; Linux v6.18): a
// later synchronous request could overtake it.
absl::Status CloseAndWaitForRelease(FileDescriptor &fd,
                                    const std::string &counters,
                                    const DaemonMount &daemon) {
  ASSIGN_OR_RETURN(pid_t pid, daemon.Running());
  ASSIGN_OR_RETURN(uint64_t before, ReleasesEnded(counters));
  RETURN_IF_ERROR(fd.Close());
  return RunCommand({std::string(kTestutil), "waitcount", counters,
                     absl::StrCat("ended.RELEASE>=", before + 1), "--",
                     absl::StrCat(pid)});
}

// The descriptors the daemon `mount` has open on the backing file `path`:
// those whose /proc/PID/fd link reaches its inode (stat follows the link;
// its text names the daemon's clone of the source, not `path`). Its other
// descriptors come and go on their own (the counters file it rewrites).
absl::StatusOr<size_t> DaemonFdsOn(const DaemonMount &mount,
                                   const std::string &path) {
  ASSIGN_OR_RETURN(pid_t pid, mount.Running());
  ASSIGN_OR_RETURN(struct stat want, BackingFstatat(DirFd::kCwd, path));
  std::string fd_dir = absl::StrCat("/proc/", pid, "/fd");
  ASSIGN_OR_RETURN(std::vector<std::string> fds, ListDirectory(fd_dir));
  size_t on = 0;
  for (const std::string &fd : fds) {
    absl::StatusOr<struct stat> st =
        BackingFstatat(DirFd::kCwd, absl::StrCat(fd_dir, "/", fd));
    // Closed since the listing: none of `path`'s, which the daemon holds
    // still while the test waits.
    if (absl::IsNotFound(st.status())) continue;
    RETURN_IF_ERROR(st.status());
    if (st->st_dev == want.st_dev && st->st_ino == want.st_ino) ++on;
  }
  return on;
}

MountSpec DeadWriterSpec(std::string_view tag) {
  return {.source = absl::StrCat(TestTmp(), "/", tag, "_src"),
          .mountpoint = "/mnt",
          .cache_db = absl::StrCat("/cache/", tag, ".db"),
          .flags = {"stderrthreshold=0"}};
}

// A sync point now: DCFS_IOC_SYNC on `path`, a file of the dcfs mount
// `daemon` counting into `counters`, whose open's RELEASE is waited for
// (CloseAndWaitForRelease), so that no hold of it is left at a stop.
absl::Status IoctlSync(const std::string &path, const std::string &counters,
                       const DaemonMount &daemon) {
  ASSIGN_OR_RETURN(FileDescriptor fd,
                   BackingOpenat(DirFd::kCwd, path, O_RDONLY));
  RETURN_IF_ERROR(BackingIoctl<kDcfsIocSync>(fd).status());
  return CloseAndWaitForRelease(fd, counters, daemon);
}

// A shared writable mapping left on the dead mount by the stop `stop`, its
// descriptor closed and that close's RELEASE ended before it: passthrough
// maps the backing file (fs/fuse/passthrough.c, fuse_passthrough_mmap's
// backing_file_mmap, Linux v6.12 and v6.18), so the FUSE file's last
// reference goes with the descriptor, and the mapping alone holds the dead
// mount (kernel_facts_fusectl_test's kMapping). The file's written hold
// (row F3014: its held_inodes row from the writable open to the kernel's
// last FORGET) stands through `sync` (a DCFS_IOC_SYNC after the close) and
// the stop, so the start keeps the file and a store through the mapping is
// served.
void ExpectTheMapping(Stop stop, bool sync, std::string_view tag) {
  ASSERT_THAT(MountFusectlAtSys(), IsOk());
  MountSpec spec = DeadWriterSpec(tag);
  std::string m = absl::StrCat(spec.source, "/m");
  ASSERT_THAT(Mkdir(spec.source), IsOk());
  ASSERT_THAT(WriteStringToFile(m, "mapped"), IsOk());
  // The file the sync's ioctl opens: another, so that its open leaves m be.
  ASSERT_THAT(WriteStringToFile(absl::StrCat(spec.source, "/s"), ""), IsOk());
  std::string counters = absl::StrCat("/tmp/", tag, "-counters");
  ASSERT_THAT(CountInto(counters), IsOk());
  ASSERT_OK_AND_ASSIGN(std::unique_ptr<DaemonMount> daemon,
                       StartDcfsMount(spec));
  int64_t vm_page = sysconf(_SC_PAGESIZE);
  ASSERT_NE(vm_page, -1);
  size_t length = static_cast<size_t>(vm_page);
  std::string served_m = absl::StrCat(spec.mountpoint, "/m");
  ASSERT_OK_AND_ASSIGN(FileDescriptor mapped, syscalls::open(served_m, O_RDWR));
  ASSERT_OK_AND_ASSIGN(void *mapping,
                       syscalls::mmap(nullptr, length, PROT_READ | PROT_WRITE,
                                      MAP_SHARED, mapped, 0));
  absl::Cleanup unmap = [mapping, length] {
    EXPECT_THAT(syscalls::munmap(mapping, length), IsOk());
  };
  ASSERT_THAT(CloseAndWaitForRelease(mapped, counters, *daemon), IsOk());
  if (sync) {
    ASSERT_THAT(
        IoctlSync(absl::StrCat(spec.mountpoint, "/s"), counters, *daemon),
        IsOk());
  }
  if (stop == Stop::kDestroy) {
    ASSERT_OK_AND_ASSIGN(pid_t pid, daemon->Running());
    ASSERT_THAT(syscalls::kill(pid, SIGTERM), IsOk());
  } else {
    ASSERT_THAT(daemon->Kill(), IsOk());
  }
  ASSERT_THAT(daemon->Reap(), IsOk());
  ASSERT_THAT(BackingUmount2(spec.mountpoint, MNT_DETACH), IsOk());

  ASSERT_OK_AND_ASSIGN(std::unique_ptr<DaemonMount> again,
                       StartDcfsMount(spec));
  ASSERT_OK_AND_ASSIGN(std::string log, again->Log());
  EXPECT_TRUE(absl::StrContains(log, absl::StrCat("1 ", kKept))) << log;
  ASSERT_THAT(BackingFstatat(DirFd::kCwd, served_m), IsOk());
  // Through the dead mount: a store with its msync.
  static_cast<char *>(mapping)[0] = 'M';
  ASSERT_THAT(syscalls::msync(mapping, length, MS_SYNC), IsOk());
  EXPECT_THAT(ReadFileToString(m), IsOkAndHolds("Mapped"));
  ASSERT_OK_AND_ASSIGN(struct stat backing, BackingFstatat(DirFd::kCwd, m));
  ASSERT_OK_AND_ASSIGN(struct stat served,
                       BackingFstatat(DirFd::kCwd, served_m));
  EXPECT_EQ(served.st_mtim.tv_sec, backing.st_mtim.tv_sec);
  EXPECT_EQ(served.st_mtim.tv_nsec, backing.st_mtim.tv_nsec);
  std::move(unmap).Invoke();
  EXPECT_THAT(again->Unmount(), IsOk());
}

struct MappingAtAStop {
  std::string_view name;
  Stop stop;
  bool sync;
  std::string_view tag;
};

class DeadMappingTest : public testing::TestWithParam<MappingAtAStop> {};

// NOLINTNEXTLINE(misc-override-with-different-visibility): gtest macro code
TEST_P(DeadMappingTest, IsKept) {
  ExpectTheMapping(GetParam().stop, /*sync=*/GetParam().sync, GetParam().tag);
}

// NOLINTNEXTLINE(modernize-type-traits): gtest macro expansion.
INSTANTIATE_TEST_SUITE_P(
    Cases, DeadMappingTest,
    testing::Values(
        // A crash with no sync point after the close.
        MappingAtAStop{"AMappingIsKeptAfterACrash", Stop::kCrash, false,
                       "map_crash"},
        // A sync point between the close and the crash
        // (known_bugs/mapping_only_unmarked).
        MappingAtAStop{"AMappingSyncedBeforeACrashIsKept", Stop::kCrash, true,
                       "map_sync_crash"},
        // The SIGTERM stop, which makes no sync point.
        MappingAtAStop{"AMappingIsKeptAfterADestroy", Stop::kDestroy, false,
                       "map_destroy"},
        // And a sync point before that stop.
        MappingAtAStop{"AMappingSyncedBeforeADestroyIsKept", Stop::kDestroy,
                       true, "map_sync_destroy"}),
    bedrock::CaseName());

// chosen: room for "user.a", "security.capability" and their values
constexpr size_t kXattrBuffer = 64;

// `file`'s listxattr and getxattrs of user.a, user.absent and
// security.capability (present if `capability`, else absent); with `stat`,
// its stat first.
absl::Status LookAt(const std::string &file, bool stat, bool capability) {
  if (stat) RETURN_IF_ERROR(BackingFstatat(DirFd::kCwd, file).status());
  std::array<char, kXattrBuffer> list{};
  RETURN_IF_ERROR(BackingListxattr(file, list.data(), list.size()).status());
  std::array<char, kXattrBuffer> value{};
  RETURN_IF_ERROR(
      BackingGetxattr(file, "user.a", value.data(), value.size()).status());
  if (capability) {
    RETURN_IF_ERROR(
        BackingGetxattr(file, "security.capability", value.data(), value.size())
            .status());
  }
  std::vector<std::string_view> absent = {"user.absent"};
  if (!capability) absent.emplace_back("security.capability");
  for (std::string_view name : absent) {
    absl::StatusOr<size_t> none =
        BackingGetxattr(file, name, value.data(), value.size());
    if (StatusToErrno(none.status()) != ENODATA) {
      return absl::InternalError(
          absl::StrCat("getxattr ", name, " of ", file, ": ", none.status()));
    }
  }
  return absl::OkStatus();
}

// LookAt of each of `files`, none with a capability.
absl::Status LookAtEach(const std::vector<std::string> &files, bool stat) {
  for (const std::string &file : files) {
    RETURN_IF_ERROR(LookAt(file, stat, /*capability=*/false));
  }
  return absl::OkStatus();
}

// A reader's open and close of each of `files`, its RELEASEs waited for.
absl::Status ReadOpenEach(const std::vector<std::string> &files,
                          const DaemonCounters &daemon) {
  for (const std::string &file : files) {
    ASSIGN_OR_RETURN(FileDescriptor reader, syscalls::open(file, O_RDONLY));
    RETURN_IF_ERROR(reader.Close());
  }
  return WaitForReleases(daemon);
}

// Within one run (row F3014; russ, 2026-12-22: "we should be optimizing on
// minimizing spinups"): files written and closed. The first last release
// records each file's whole xattr set, read once, so its xattr requests
// read no xattr of the backing, before the kernel's last FORGET (a
// drop_caches; QueuedForgetsRead) and after; the FORGET records the
// attributes through the held descriptor, so a stat after it is served
// too. "c", whose capability is present at its last release (opened for
// writing, no write), keeps it unknown while a punch could remove it: its
// listxattr and getxattr of it go to the backing until the FORGET (review
// F1 and F3 of F3014; design.md, "mmap after close").
TEST(WrittenFileTest, AfterItsLastCloseNothingReadsTheBacking) {
  constexpr int kFiles = 4;  // chosen: a few files, each counted
  MountSpec spec = DeadWriterSpec("forgotten");
  ASSERT_THAT(Mkdir(spec.source), IsOk());
  constexpr uint8_t kValue[] = {'v'};
  for (int i = 0; i < kFiles; ++i) {
    std::string file = absl::StrCat(spec.source, "/w", i);
    ASSERT_THAT(WriteStringToFile(file, "old"), IsOk());
    ASSERT_THAT(BackingSetxattr(file, "user.a", kValue, 0), IsOk());
  }
  std::string c = absl::StrCat(spec.source, "/c");
  ASSERT_THAT(WriteStringToFile(c, "old"), IsOk());
  ASSERT_THAT(BackingSetxattr(c, "user.a", kValue, 0), IsOk());
  ASSERT_THAT(SetCapability(c), IsOk());
  std::string counters = "/tmp/forgotten-counters";
  ASSERT_THAT(CountInto(counters), IsOk());
  ASSERT_OK_AND_ASSIGN(std::unique_ptr<DaemonMount> daemon,
                       StartDcfsMount(spec));
  ASSERT_OK_AND_ASSIGN(pid_t pid, daemon->Running());
  DaemonCounters served{
      .counters = counters, .mount = spec.mountpoint, .pid = pid};
  std::vector<std::string> written;
  for (int i = 0; i < kFiles; ++i) {
    written.push_back(absl::StrCat(spec.mountpoint, "/w", i));
    ASSERT_THAT(WriteStringToFile(written.back(), "new"), IsOk());
  }
  std::string served_c = absl::StrCat(spec.mountpoint, "/c");
  {
    ASSERT_OK_AND_ASSIGN(FileDescriptor writer,
                         syscalls::open(served_c, O_RDWR));
    ASSERT_THAT(writer.Close(), IsOk());
  }
  ASSERT_THAT(WaitForReleases(served), IsOk());
  ASSERT_EQ(Capability(c), "cap") << "no write removed it";
  // A reader's open and close of each written file, c's included, while
  // the written hold stands: each last release finds the set recorded and
  // reads none of it. Each file's transactions are the open's and the
  // release's record (dcfs/transaction_counts.txt, open-for-reading and
  // release-after-reading: one each); without review F1's fix each release
  // read the set again (XattrsOf, one more backing call) and recorded it
  // in a transaction of its own.
  std::vector<std::string> all = written;
  all.push_back(served_c);
  int64_t opened = kFiles + 1;
  ASSERT_OK_AND_ASSIGN(int64_t transactions, Counter(served, "transactions"));
  absl::StatusOr<Costs> reread =
      CostsOf(served, [&] { return ReadOpenEach(all, served); });
  ASSERT_THAT(reread, IsOk());
  EXPECT_THAT(WithoutForgets(*reread),
              UnorderedElementsAre(
                  Pair("request.GETATTR", opened), Pair("request.OPEN", opened),
                  Pair("request.RELEASE", opened),
                  Pair(std::string(kBackingCalls), 6 * opened)))
      << "a reader's open and close";
  EXPECT_THAT(Counter(served, "transactions"),
              IsOkAndHolds(transactions + (2 * opened)));
  // Before the FORGET a written file's attributes have a zero timeout (a
  // mapping may store unseen: design.md, "mmap after close"), so the
  // kernel revalidates each path with a GETATTR, which dcfs answers with a
  // statx of the descriptor it holds (in memory: idle_short_test): one
  // backing call each, and nothing else.
  absl::StatusOr<Costs> held =
      CostsOf(served, [&] { return LookAtEach(written, /*stat=*/false); });
  ASSERT_THAT(held, IsOk());
  EXPECT_THAT(
      WithoutForgets(*held),
      UnorderedElementsAre(Pair("request.GETATTR", 2 * kFiles),
                           Pair("request.LISTXATTR", kFiles),
                           Pair("request.GETXATTR", 3 * kFiles),
                           Pair(std::string(kBackingCalls), 2 * kFiles)))
      << "before the last FORGET";
  // c's: its GETATTRs as the others' (a statx of the held descriptor
  // each); its listxattr refreshes the set by handle (open_by_handle_at,
  // the identity check's statx and generation read, then XattrsOf: four
  // backing calls), whose record keeps the capability unknown again; and
  // its getxattr of security.capability is two GETXATTRs, a sizing and a
  // read (the kernel's cap_inode_getsecurity reads it through
  // vfs_getxattr_alloc: security/commoncap.c, fs/xattr.c; Linux v7.3-rc7),
  // each resolved by handle (open_by_handle_at, statx, generation read,
  // XattrOf: four), since the capability stays unknown while a punch could
  // remove it; user.a and user.absent are served from the cache.
  absl::StatusOr<Costs> held_c = CostsOf(served, [&] {
    return LookAt(served_c, /*stat=*/false, /*capability=*/true);
  });
  ASSERT_THAT(held_c, IsOk());
  EXPECT_THAT(WithoutForgets(*held_c),
              UnorderedElementsAre(
                  Pair("request.GETATTR", 2), Pair("request.LISTXATTR", 1),
                  Pair("request.GETXATTR", 4),
                  Pair(std::string(kBackingCalls), 2 + 4 + (2 * 4))))
      << "c, before the last FORGET";
  ASSERT_OK_AND_ASSIGN(int64_t nodes, LookupNodes(served));
  ASSERT_THAT(DropCaches(spec.source), IsOk());
  ASSERT_THAT(QueuedForgetsRead(served), IsOk());
  ASSERT_THAT(LookupNodes(served), IsOkAndHolds(nodes - kFiles - 1))
      << "each file forgotten";
  absl::StatusOr<Costs> later =
      CostsOf(served, [&] { return LookAtEach(written, /*stat=*/true); });
  ASSERT_THAT(later, IsOk());
  EXPECT_THAT(WithoutForgets(*later),
              UnorderedElementsAre(Pair("request.LOOKUP", kFiles),
                                   Pair("request.LISTXATTR", kFiles),
                                   Pair("request.GETXATTR", 3 * kFiles)))
      << "after the last FORGET";
  // c's after its last FORGET: its stat's LOOKUP is served (the FORGET
  // recorded its attributes); its listxattr refreshes the set by handle
  // (four backing calls, as above) and records it whole, the capability
  // present with it, since no mapping can punch it now; its four GETXATTRs
  // are served.
  absl::StatusOr<Costs> later_c = CostsOf(served, [&] {
    return LookAt(served_c, /*stat=*/true, /*capability=*/true);
  });
  ASSERT_THAT(later_c, IsOk());
  EXPECT_THAT(WithoutForgets(*later_c),
              UnorderedElementsAre(Pair("request.LOOKUP", 1),
                                   Pair("request.LISTXATTR", 1),
                                   Pair("request.GETXATTR", 4),
                                   Pair(std::string(kBackingCalls), 4)))
      << "c, after the last FORGET";
  EXPECT_THAT(daemon->Unmount(), IsOk());
}

// D1, the populate: after a crash the file's name is unknown (its row was
// a mutation's), so its lookup records its row again (RecordChild), but
// not its capability while it is kept for the dead connection.
TEST(DeadWriterTest, ALookupAfterACrashDoesNotRecordTheCapability) {
  ASSERT_THAT(MountFusectlAtSys(), IsOk());
  MountSpec spec = DeadWriterSpec("d1_lookup");
  std::string c = absl::StrCat(spec.source, "/c");
  ASSERT_THAT(Mkdir(spec.source), IsOk());
  ASSERT_THAT(WriteStringToFile(c, "content"), IsOk());
  ASSERT_THAT(SetCapability(c), IsOk());
  ASSERT_OK_AND_ASSIGN(FileDescriptor writer,
                       LeaveAWriter(spec, "c", O_WRONLY, Stop::kCrash));
  ASSERT_OK_AND_ASSIGN(std::unique_ptr<DaemonMount> again,
                       StartDcfsMount(spec));
  std::string served = absl::StrCat(spec.mountpoint, "/c");
  ASSERT_THAT(BackingFstatat(DirFd::kCwd, served), IsOk());
  ASSERT_THAT(BackingPwrite(writer, "x", 1, 0), IsOkAndHolds(1));
  ASSERT_EQ(Capability(c), "ENODATA");
  EXPECT_EQ(Capability(served), "ENODATA");
  EXPECT_THAT(writer.Close(), IsOk());
  EXPECT_THAT(again->Unmount(), IsOk());
}

// D1, phase 3: a setxattr of the capability through dcfs does not record
// it while the file is kept for the dead connection.
TEST(DeadWriterTest, ASetxattrDoesNotRecordTheCapability) {
  ASSERT_THAT(MountFusectlAtSys(), IsOk());
  MountSpec spec = DeadWriterSpec("d1_setxattr");
  std::string c = absl::StrCat(spec.source, "/c");
  ASSERT_THAT(Mkdir(spec.source), IsOk());
  ASSERT_THAT(WriteStringToFile(c, "content"), IsOk());
  ASSERT_OK_AND_ASSIGN(FileDescriptor writer,
                       LeaveAWriter(spec, "c", O_WRONLY, Stop::kDestroy));
  ASSERT_OK_AND_ASSIGN(std::unique_ptr<DaemonMount> again,
                       StartDcfsMount(spec));
  std::string served = absl::StrCat(spec.mountpoint, "/c");
  ASSERT_THAT(SetCapability(served), IsOk());
  ASSERT_THAT(BackingPwrite(writer, "x", 1, 0), IsOkAndHolds(1));
  ASSERT_EQ(Capability(c), "ENODATA");
  EXPECT_EQ(Capability(served), "ENODATA");
  EXPECT_THAT(writer.Close(), IsOk());
  EXPECT_THAT(again->Unmount(), IsOk());
}

// D5 (a): this run's own writable open of a kept file and its release
// leave the file kept (the dead mount's writer goes on), so a write through
// the dead mount after the release has ended is what a stat sees.
TEST(DeadWriterTest, AnOwnReleaseLeavesTheFileKept) {
  ASSERT_THAT(MountFusectlAtSys(), IsOk());
  MountSpec spec = DeadWriterSpec("d5a");
  std::string counters = "/tmp/d5a-counters";
  std::string w = absl::StrCat(spec.source, "/w");
  ASSERT_THAT(Mkdir(spec.source), IsOk());
  ASSERT_THAT(WriteStringToFile(w, "ab"), IsOk());
  ASSERT_OK_AND_ASSIGN(FileDescriptor writer,
                       LeaveAWriter(spec, "w", O_WRONLY, Stop::kDestroy));
  ASSERT_THAT(CountInto(counters), IsOk());
  ASSERT_OK_AND_ASSIGN(std::unique_ptr<DaemonMount> again,
                       StartDcfsMount(spec));
  std::string served = absl::StrCat(spec.mountpoint, "/w");
  ASSERT_OK_AND_ASSIGN(FileDescriptor own, syscalls::open(served, O_WRONLY));
  ASSERT_THAT(CloseAndWaitForRelease(own, counters, *again), IsOk());
  ASSERT_THAT(BackingPwrite(writer, "cdef", 4, 2), IsOkAndHolds(4));
  ASSERT_OK_AND_ASSIGN(struct stat st, BackingFstatat(DirFd::kCwd, served));
  EXPECT_EQ(st.st_size, 6);
  EXPECT_THAT(writer.Close(), IsOk());
  EXPECT_THAT(again->Unmount(), IsOk());
}

// D4: that release drops this run's writer state all the same. Without
// passthrough (an overlayfs over an overlayfs: backing_probes.h, Overlay) a
// writable open of this run has dcfs keep a descriptor that writes
// (BackingFile::write_fd) beside the shared read-only one. It goes when the
// file's last writable open is released, while a reader keeps the shared
// backing file.
TEST(DeadWriterTest, AnOwnReleaseClosesItsWriteDescriptor) {
  ASSERT_THAT(MountFusectlAtSys(), IsOk());
  MountSpec spec = DeadWriterSpec("d4");
  std::string counters = "/tmp/d4-counters";
  std::string root = absl::StrCat(TestTmp(), "/d4_overlays");
  std::string base = absl::StrCat(root, "/base");
  ASSERT_THAT(Mkdir(root), IsOk());
  ASSERT_THAT(Mkdir(base), IsOk());
  ASSERT_OK_AND_ASSIGN(std::string one, Overlay(root, "one", base));
  ASSERT_OK_AND_ASSIGN(spec.source, Overlay(root, "two", one));
  std::string w = absl::StrCat(spec.source, "/w");
  ASSERT_THAT(WriteStringToFile(w, "ab"), IsOk());
  ASSERT_OK_AND_ASSIGN(FileDescriptor writer,
                       LeaveAWriter(spec, "w", O_WRONLY, Stop::kDestroy));
  ASSERT_THAT(CountInto(counters), IsOk());
  ASSERT_OK_AND_ASSIGN(std::unique_ptr<DaemonMount> again,
                       StartDcfsMount(spec));
  std::string served = absl::StrCat(spec.mountpoint, "/w");
  ASSERT_OK_AND_ASSIGN(FileDescriptor reader, syscalls::open(served, O_RDONLY));
  ASSERT_OK_AND_ASSIGN(FileDescriptor own, syscalls::open(served, O_WRONLY));
  // The shared descriptor and this run's write descriptor.
  ASSERT_THAT(DaemonFdsOn(*again, w), IsOkAndHolds(2));
  ASSERT_THAT(CloseAndWaitForRelease(own, counters, *again), IsOk());
  EXPECT_THAT(DaemonFdsOn(*again, w), IsOkAndHolds(1));
  ASSERT_THAT(CloseAndWaitForRelease(reader, counters, *again), IsOk());
  // A declined open's close asks its daemon, which is dead (ENOTCONN).
  EXPECT_THAT(writer.Close(), StatusIs(absl::StatusCode::kFailedPrecondition));
  EXPECT_THAT(again->Unmount(), IsOk());
}

// D3: a file this run wrote and released while it was kept, stopped with
// the dead mount's writer still open: the stop keeps its row (a hold with a
// mutation's row: StopKeepsF). The writer writes once more and closes, so
// its dead connection is gone and the next start keeps nothing: what it
// serves must be what the backing filesystem holds after the dead mount's
// write.
TEST(DeadWriterTest, TheStopKeepsAKeptFilesRow) {
  MountSpec spec = DeadWriterSpec("d3");
  std::string counters = "/tmp/d3-counters";
  std::string w = absl::StrCat(spec.source, "/w");
  ASSERT_THAT(Mkdir(spec.source), IsOk());
  ASSERT_THAT(WriteStringToFile(w, "ab"), IsOk());
  ASSERT_OK_AND_ASSIGN(FileDescriptor writer,
                       LeaveAWriter(spec, "w", O_WRONLY, Stop::kDestroy));
  std::string served = absl::StrCat(spec.mountpoint, "/w");
  ASSERT_THAT(CountInto(counters), IsOk());
  {
    ASSERT_OK_AND_ASSIGN(std::unique_ptr<DaemonMount> again,
                         StartDcfsMount(spec));
    ASSERT_OK_AND_ASSIGN(FileDescriptor own, syscalls::open(served, O_WRONLY));
    ASSERT_THAT(BackingPwrite(own, "c", 1, 2), IsOkAndHolds(1));
    // Its RELEASE ended before the unmount: without a DESTROY (a fuse, not
    // fuseblk, mount) a background one may never be sent.
    ASSERT_THAT(CloseAndWaitForRelease(own, counters, *again), IsOk());
    ASSERT_THAT(again->Unmount(), IsOk());
  }
  ASSERT_THAT(BackingPwrite(writer, "def", 3, 3), IsOkAndHolds(3));
  // The dead mount's last hold: its connection goes with it
  // (kernel_facts_fusectl_test).
  EXPECT_THAT(writer.Close(), IsOk());
  ASSERT_OK_AND_ASSIGN(std::unique_ptr<DaemonMount> third,
                       StartDcfsMount(spec));
  ASSERT_OK_AND_ASSIGN(std::string log, third->Log());
  EXPECT_FALSE(absl::StrContains(log, kKept)) << log;
  ASSERT_OK_AND_ASSIGN(struct stat st, BackingFstatat(DirFd::kCwd, served));
  EXPECT_EQ(st.st_size, 6);
  EXPECT_THAT(third->Unmount(), IsOk());
}

// D5 (c): a kept file whose writer is still open at the stop is kept again
// by the next start: the dead connection still lives.
TEST(DeadWriterTest, AFileStillKeptAtTheStopIsKeptAgain) {
  ASSERT_THAT(MountFusectlAtSys(), IsOk());
  MountSpec spec = DeadWriterSpec("d5c");
  ASSERT_THAT(Mkdir(spec.source), IsOk());
  ASSERT_THAT(WriteStringToFile(absl::StrCat(spec.source, "/w"), "ab"), IsOk());
  ASSERT_OK_AND_ASSIGN(FileDescriptor writer,
                       LeaveAWriter(spec, "w", O_WRONLY, Stop::kDestroy));
  for (int start = 0; start < 2; ++start) {
    ASSERT_OK_AND_ASSIGN(std::unique_ptr<DaemonMount> again,
                         StartDcfsMount(spec));
    ASSERT_OK_AND_ASSIGN(std::string log, again->Log());
    EXPECT_TRUE(absl::StrContains(log, absl::StrCat("1 ", kKept)))
        << "start " << start << ": " << log;
    ASSERT_THAT(again->Unmount(), IsOk());
  }
  EXPECT_THAT(writer.Close(), IsOk());
}

// D5 (e): a crash, a start that keeps a file, a writer of another file left
// by a second crash: the third start finds both dead connections alive.
TEST(DeadWriterTest, TwoCrashesLeaveTwoConnectionsBothLookedAt) {
  ASSERT_THAT(MountFusectlAtSys(), IsOk());
  MountSpec spec = DeadWriterSpec("d5e");
  ASSERT_THAT(Mkdir(spec.source), IsOk());
  ASSERT_THAT(WriteStringToFile(absl::StrCat(spec.source, "/a"), "a"), IsOk());
  ASSERT_THAT(WriteStringToFile(absl::StrCat(spec.source, "/b"), "b"), IsOk());
  ASSERT_OK_AND_ASSIGN(FileDescriptor first,
                       LeaveAWriter(spec, "a", O_WRONLY, Stop::kCrash));
  ASSERT_OK_AND_ASSIGN(FileDescriptor second,
                       LeaveAWriter(spec, "b", O_WRONLY, Stop::kCrash));
  ASSERT_OK_AND_ASSIGN(std::unique_ptr<DaemonMount> third,
                       StartDcfsMount(spec));
  ASSERT_OK_AND_ASSIGN(std::string log, third->Log());
  EXPECT_TRUE(absl::StrContains(log, absl::StrCat("2 ", kKept))) << log;
  EXPECT_THAT(first.Close(), IsOk());
  EXPECT_THAT(second.Close(), IsOk());
  EXPECT_THAT(third->Unmount(), IsOk());
}

// The SigBlk mask of a /proc status file (proc(5): bit N-1 for signal N), and
// the thread's name from its comm file.
absl::StatusOr<uint64_t> BlockedMask(std::string_view status) {
  for (std::string_view line : absl::StrSplit(status, '\n')) {
    if (absl::ConsumePrefix(&line, "SigBlk:")) {
      uint64_t mask = 0;
      if (!absl::SimpleHexAtoi(absl::StripAsciiWhitespace(line), &mask)) {
        return absl::InternalError(absl::StrCat("SigBlk: ", line));
      }
      return mask;
    }
  }
  return absl::NotFoundError("no SigBlk line");
}

// F1642: a signal that ends the session (SIGHUP, SIGINT, SIGTERM: none is
// inherited as ignored here) is read from the loop's signalfd only if no
// thread of the daemon can take it instead: the thread that serves blocks
// them for the loop (SessionLoop::Run), and dcfs makes no other thread. A
// thread that did not block them could take the signal through the
// daemon's handler (bedrock/termination_signals.h) and the loop would never
// learn of it. Lists every task of the running daemon with its name, and
// requires `tasks` of them.
void ExpectTheTasksBlockTheSignals(pid_t pid, size_t tasks) {
  constexpr uint64_t kBits = (uint64_t{1} << (SIGHUP - 1)) |
                             (uint64_t{1} << (SIGINT - 1)) |
                             (uint64_t{1} << (SIGTERM - 1));
  std::string task_dir = absl::StrCat("/proc/", pid, "/task");
  ASSERT_OK_AND_ASSIGN(std::vector<std::string> tids, ListDirectory(task_dir));
  EXPECT_EQ(tids.size(), tasks);
  std::string listing;
  for (const std::string &tid : tids) {
    ASSERT_OK_AND_ASSIGN(
        std::string status,
        ReadFileToString(absl::StrCat(task_dir, "/", tid, "/status")));
    ASSERT_OK_AND_ASSIGN(std::string comm, ReadFileToString(absl::StrCat(
                                               task_dir, "/", tid, "/comm")));
    ASSERT_OK_AND_ASSIGN(uint64_t blocked, BlockedMask(status));
    absl::StrAppend(&listing, "tid ", tid, " comm ",
                    absl::StripAsciiWhitespace(comm), " SigBlk ",
                    absl::Hex(blocked), "\n");
    EXPECT_EQ(blocked & kBits, kBits)
        << "thread " << tid << " can take a termination signal";
  }
  LOG(INFO) << "the daemon's tasks:\n" << listing;
}

// A daemon has the serving thread only.
TEST(DestroyWithOpenFileTest, TheServingThreadOfADaemonBlocksTheSignals) {
  std::string src = absl::StrCat(TestTmp(), "/signal_mask_src");
  ASSERT_THAT(Mkdir(src), IsOk());
  MountSpec spec = {
      .source = src, .mountpoint = "/mnt", .cache_db = "/cache/mask.db"};
  ASSERT_OK_AND_ASSIGN(std::unique_ptr<DaemonMount> daemon,
                       StartDcfsMount(spec));
  ASSERT_OK_AND_ASSIGN(pid_t pid, daemon->Running());
  ExpectTheTasksBlockTheSignals(pid, 1);
  EXPECT_THAT(daemon->Unmount(), IsOk());
}

}  // namespace
}  // namespace dcfs
