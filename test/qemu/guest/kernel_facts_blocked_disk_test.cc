// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
// What a signal does to a call that waits for a local disk (F3068). The wait
// is a buffer read, an uninterruptible sleep (fs/buffer.c:__wait_on_buffer):
// no signal ends it, a deadly one included; it acts once the disk answers. A
// getdents64 stops after its first entry then (fs/readdir.c:filldir64), never
// with EINTR, and a trim for a SIGKILL alone (F1485). The disks are under a
// device-mapper device the test suspends (bedrock/testonly/dm_device.h), the
// caches dropped first. The caller is SCHED_FIFO on the test's one CPU, so it
// has blocked in the read before the test runs on. Linux v7.3-rc7 and v6.18.
#include <fcntl.h>
#include <linux/falloc.h>
#include <linux/fs.h>
#include <linux/stat.h>
#include <sched.h>
// include-cleaner looks for the SIG* macros in <signal.h>, not <csignal>.
// NOLINTNEXTLINE(modernize-deprecated-headers): the macros' header
#include <signal.h>
#include <sys/poll.h>
#include <sys/socket.h>
#include <sys/wait.h>

#include <array>
#include <bit>
#include <cerrno>
#include <csignal>
#include <cstddef>
#include <cstdint>
#include <memory>
#include <span>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

#include "absl/base/nullability.h"
#include "absl/container/btree_set.h"
#include "absl/functional/any_invocable.h"
#include "absl/functional/function_ref.h"
#include "absl/status/status.h"
#include "absl/status/status_macros.h"
#include "absl/status/status_matchers.h"
#include "absl/status/statusor.h"
#include "absl/strings/numbers.h"
#include "absl/strings/str_cat.h"
#include "absl/strings/str_split.h"
#include "absl/strings/strip.h"
#include "bedrock/backing_syscalls.h"
#include "bedrock/dirents.h"
#include "bedrock/fd.h"
#include "bedrock/span_of.h"
#include "bedrock/status.h"
#include "bedrock/syscalls.h"
#include "bedrock/syscalls_process.h"
#include "bedrock/testonly/assert_ok_and_assign.h"
#include "bedrock/testonly/case_name.h"
#include "bedrock/testonly/dm_device.h"
#include "bedrock/testonly/files.h"
#include "bedrock/testonly/process.h"
#include "dcfs/file_handle.h"
#include "gmock/gmock.h"
#include "gtest/gtest.h"
#include "test/qemu/guest/guest.h"
#include "test/qemu/guest/trim_label_probes.h"

namespace dcfs {
namespace {

using ::absl_testing::IsOk;
using ::absl_testing::IsOkAndHolds;
using ::testing::Lt;
using ::testing::SizeIs;

// The caller's exit status.
constexpr int kCallWorked = 20;
constexpr int kCallWorkedAfterTheHandler = 25;
constexpr int kCallInterrupted = 21;
constexpr int kCallFailed = 22;
constexpr int kSetupFailed = 23;
constexpr int kFifoPriority = 1;

volatile sig_atomic_t g_handler_ran = 0;

void CatchOne(int) { g_handler_ran = 1; }

// Pins the calling thread, and so every process it forks, to the first CPU: so
// that a FIFO process the test starts has run, up to its first sleep, before
// the test runs on. The mask is the array of 64-bit words sched_setaffinity(2)
// documents (CPU_SET indexes by a variable, which -Wunsafe-buffer-usage
// refuses).
absl::Status PinToFirstCpu() {
  std::array<uint64_t, sizeof(cpu_set_t) / sizeof(uint64_t)> words = {};
  words.front() = 1;
  return syscalls::sched_setaffinity(0, std::bit_cast<cpu_set_t>(words));
}

// Ends the process with the setup's failure code unless `status` is OK.
void ExitUnlessOk(const absl::Status &status) {
  if (status.ok()) return;
  syscalls::_exit(kSetupFailed);
}

// What the directory caller reports.
struct Listing {
  int64_t first_call_entries = 0;  // dirents of its first getdents64
  int64_t first_call_error = 0;    // its errno, if the call failed
  int64_t entries = 0;             // dirents of all its calls
  int64_t names_twice = 0;         // names it was given more than once
  int64_t handler_ran = 0;
};

constexpr int kFilesInTheDirectory = 200;
// chosen: more than the directory's dirents (about 5 KB) hold.
constexpr size_t kDirentBufferBytes = size_t{64} * 1024;

// The dirents, dots included, in what getdents64 wrote.
int64_t CountDirents(std::span<const char> records) {
  constexpr size_t kReclenAt = offsetof(syscalls::linux_dirent64, d_reclen);
  int64_t count = 0;
  while (records.size() > kReclenAt + sizeof(uint16_t)) {
    uint16_t reclen = Load<uint16_t>(records.subspan(kReclenAt));
    if (reclen == 0 || reclen > records.size()) break;
    ++count;
    records = records.subspan(reclen);
  }
  return count;
}

// The child that lists the directory: it opens it, waits for `go`, lists it
// with getdents64 and reports. FIFO, so that it is blocked in the first call
// when the test runs on. Never returns.
[[noreturn]] void ListingCallerMain(const std::string &dir,
                                    const FileDescriptor &ready,
                                    const FileDescriptor &go,
                                    const FileDescriptor &report) {
  ExitUnlessOk(syscalls::sched_setscheduler(0, SCHED_FIFO, kFifoPriority));
  ExitUnlessOk(syscalls::sigaction(SIGUSR1, CatchOne));
  absl::StatusOr<FileDescriptor> fd =
      BackingOpenat(DirFd::kCwd, dir, O_RDONLY | O_DIRECTORY);
  ExitUnlessOk(fd.status());
  constexpr char kByte = 'o';
  ExitUnlessOk(BackingWrite(ready, &kByte, sizeof(kByte)).status());
  char cue = 0;
  ExitUnlessOk(BackingRead(go, &cue, sizeof(cue)).status());
  Listing listing;
  absl::btree_set<std::string> names;
  std::array<char, kDirentBufferBytes> buffer = {};
  bool first = true;
  while (true) {
    auto got = BackingGetdents64(*fd, buffer.data(), buffer.size());
    if (!got.ok()) {
      if (first) listing.first_call_error = StatusToErrno(got.status());
      break;
    }
    if (*got == 0) break;
    std::span<const char> records =
        std::span<const char>(buffer).first(static_cast<size_t>(*got));
    int64_t count = CountDirents(records);
    if (first) listing.first_call_entries = count;
    first = false;
    listing.entries += count;
    ExitUnlessOk(ForEachDirentName(records, [&](std::string_view name) {
      if (!names.insert(std::string(name)).second) {
        ++listing.names_twice;
      }
    }));
  }
  listing.handler_ran = g_handler_ran;
  ExitUnlessOk(BackingWrite(report, &listing, sizeof(listing)).status());
  syscalls::_exit(0);
}

absl::StatusOr<char> StateOf(pid_t pid) {
  ASSIGN_OR_RETURN(std::string text,
                   ReadFileToString(absl::StrCat("/proc/", pid, "/stat")));
  size_t close = text.rfind(") ");
  if (close == std::string::npos || close + 2 >= text.size()) {
    return InternalErrorBuilder() << "a stat line with no state: " << text;
  }
  return text[close + 2];
}

class BlockedDiskTest : public ::testing::Test {
 protected:
  void SetUp() override { UseDisk("sda", "ext4"); }

  // The device-mapper device over `link`, a SCSI disk found by its LUN (the
  // kernel's own names of them differ from boot to boot), which holds a
  // `fstype`.
  void UseDisk(std::string_view link, std::string_view fstype) {
    fstype_ = fstype;
    ASSERT_OK_AND_ASSIGN(std::string node, syscalls::readlink(absl::StrCat(
                                               "/dev/dcfs-scsi/", link)));
    std::string_view disk = absl::StripPrefix(node, "/dev/");
    ASSERT_OK_AND_ASSIGN(uint64_t sectors, DiskSectors(disk));
    ASSERT_OK_AND_ASSIGN(DmDevice dm,
                         DmDevice::Create("blocked_disk", sectors, "linear",
                                          absl::StrCat("/dev/", disk, " 0")));
    dm_ = std::make_unique<DmDevice>(std::move(dm));
    ASSERT_OK_AND_ASSIGN(mount_point_, syscalls::mkdtemp(absl::StrCat(
                                           TestTmp(), "/blocked_XXXXXX")));
    ASSERT_THAT(PinToFirstCpu(), IsOk());
  }

  // The disk is let go and the caller reaped before anything is unmounted:
  // a test that failed with the disk held and its caller blocked in it would
  // otherwise hang here.
  void TearDown() override {
    if (dm_ != nullptr) EXPECT_THAT(dm_->Resume(), IsOk());
    if (caller_pid_ != 0) {
      // ESRCH if the caller was already reaped before TearDown.
      EXPECT_THAT(OkIfErrno(syscalls::kill(caller_pid_, SIGKILL), ESRCH),
                  IsOk());
      int status = 0;
      EXPECT_THAT(syscalls::waitpid(caller_pid_, &status, 0), IsOk());
      caller_pid_ = 0;
    }
    if (mounted_) EXPECT_THAT(BackingUmount2(mount_point_, 0), IsOk());
    if (dm_ != nullptr) EXPECT_THAT(dm_->Remove(), IsOk());
  }

  absl::Status Mount() {
    RETURN_IF_ERROR(BackingMount(dm_->path().c_str(), mount_point_,
                                 fstype_.c_str(), 0, options_.c_str()));
    mounted_ = true;
    return absl::OkStatus();
  }

  absl::Status Unmount() {
    mounted_ = false;
    return BackingUmount2(mount_point_, 0);
  }

  std::string File() const { return absl::StrCat(mount_point_, "/f"); }

  // The ext4 with its file made, nothing of it cached, and the disk held.
  absl::Status HoldTheDiskUncached() {
    RETURN_IF_ERROR(Mount());
    RETURN_IF_ERROR(WriteStringToFile(File(), "f"));
    RETURN_IF_ERROR(Unmount());
    RETURN_IF_ERROR(Mount());
    RETURN_IF_ERROR(WriteStringToFile("/proc/sys/vm/drop_caches", "3\n"));
    return dm_->Suspend();
  }

  // The ext4 with a directory of files made, the caches dropped, and a caller
  // that has the directory open and lists it with the disk held: it is
  // blocked in its first getdents64 once it is told to. `signal` (0: none) is
  // sent to it there; the disk is then released, and what it reports returned.
  absl::StatusOr<Listing> ListWithTheDiskHeld(int signal) {
    RETURN_IF_ERROR(Mount());
    std::string dir = absl::StrCat(mount_point_, "/d", signal);
    RETURN_IF_ERROR(MakeDirectory(dir));
    for (int i = 0; i < kFilesInTheDirectory; ++i) {
      RETURN_IF_ERROR(WriteStringToFile(absl::StrCat(dir, "/f", i), "f"));
    }
    RETURN_IF_ERROR(Unmount());
    RETURN_IF_ERROR(Mount());
    ASSIGN_OR_RETURN(auto ready, syscalls::socketpair(AF_UNIX, SOCK_STREAM, 0));
    ASSIGN_OR_RETURN(auto go, syscalls::socketpair(AF_UNIX, SOCK_STREAM, 0));
    ASSIGN_OR_RETURN(auto report,
                     syscalls::socketpair(AF_UNIX, SOCK_STREAM, 0));
    ASSIGN_OR_RETURN(pid_t pid, syscalls::fork());
    if (pid == 0) ListingCallerMain(dir, ready.second, go.first, report.second);
    caller_pid_ = pid;
    // The ends that are the child's: a child that dies in its setup then ends
    // the parent's reads, which would otherwise hang.
    RETURN_IF_ERROR(ready.second.Close());
    RETURN_IF_ERROR(go.first.Close());
    RETURN_IF_ERROR(report.second.Close());
    char byte = 0;
    ASSIGN_OR_RETURN(size_t said,
                     BackingRead(ready.first, &byte, sizeof(byte)));
    if (said != sizeof(byte)) return InternalErrorBuilder() << "no caller";
    RETURN_IF_ERROR(WriteStringToFile("/proc/sys/vm/drop_caches", "3\n"));
    RETURN_IF_ERROR(dm_->Suspend());
    constexpr char kGo = 'g';
    RETURN_IF_ERROR(BackingWrite(go.second, &kGo, sizeof(kGo)).status());
    ASSIGN_OR_RETURN(char state, StateOf(pid));
    if (state != 'D') {
      return InternalErrorBuilder() << "the caller is in state " << state;
    }
    if (signal != 0) {
      ASSIGN_OR_RETURN(FileDescriptor pidfd, syscalls::pidfd_open(pid));
      RETURN_IF_ERROR(syscalls::pidfd_send_signal(pidfd, signal));
      ASSIGN_OR_RETURN(char still, StateOf(pid));
      if (still != 'D') {
        return InternalErrorBuilder()
               << "the signal woke the caller: " << still;
      }
    }
    RETURN_IF_ERROR(dm_->Resume());
    Listing listing;
    ASSIGN_OR_RETURN(size_t read,
                     BackingRead(report.first, &listing, sizeof(listing)));
    if (read != sizeof(listing)) return InternalErrorBuilder() << "no report";
    int status = 0;
    RETURN_IF_ERROR(syscalls::waitpid(pid, &status, 0).status());
    caller_pid_ = 0;
    RETURN_IF_ERROR(Unmount());
    return listing;
  }

  absl_nonnull std::unique_ptr<DmDevice> dm_;
  std::string fstype_;
  std::string options_;
  std::string mount_point_;
  bool mounted_ = false;
  pid_t caller_pid_ = 0;  // a caller still to be reaped
};

// The caller: a child that makes one call (and handles SIGUSR1 if told to).
// It is SCHED_FIFO, so that it has run on, into the call, before the test.
struct Caller {
  pid_t pid = 0;
  FileDescriptor pidfd;
};

absl::StatusOr<Caller> StartCaller(bool handles,
                                   absl::FunctionRef<absl::Status()> call) {
  ASSIGN_OR_RETURN(auto ready, syscalls::socketpair(AF_UNIX, SOCK_STREAM, 0));
  ASSIGN_OR_RETURN(pid_t pid, syscalls::fork());
  if (pid == 0) {
    if (!syscalls::sched_setscheduler(0, SCHED_FIFO, kFifoPriority).ok()) {
      syscalls::_exit(kSetupFailed);
    }
    if (handles && !syscalls::sigaction(SIGUSR1, CatchOne).ok()) {
      syscalls::_exit(kSetupFailed);
    }
    constexpr char kReady = 'r';
    ExitUnlessOk(BackingWrite(ready.second, &kReady, sizeof(kReady)).status());
    absl::Status status = call();
    if (status.ok()) {
      syscalls::_exit(g_handler_ran != 0 ? kCallWorkedAfterTheHandler
                                         : kCallWorked);
    }
    syscalls::_exit(StatusToErrno(status) == EINTR ? kCallInterrupted
                                                   : kCallFailed);
  }
  // The end that is the child's: a child that dies in its setup then ends
  // the parent's read, which would otherwise hang.
  RETURN_IF_ERROR(ready.second.Close());
  Caller caller;
  caller.pid = pid;
  ASSIGN_OR_RETURN(caller.pidfd, syscalls::pidfd_open(pid));
  char byte = 0;
  ASSIGN_OR_RETURN(size_t said, BackingRead(ready.first, &byte, sizeof(byte)));
  if (said != sizeof(byte)) return InternalErrorBuilder() << "no caller";
  return caller;
}

// A handled signal, SIGTERM with its default action and SIGKILL, sent to a
// caller blocked in the read of a held disk: none ends the wait, the caller
// stays in the uninterruptible sleep (D) and has not exited; once the disk is
// released the stat has worked (not failed with EINTR) and the signal has its
// effect on the way back: the handler ran (the program exits), or the program
// is killed by it.
TEST_F(BlockedDiskTest, NoSignalEndsAStatWaitingForTheDisk) {
  struct Case {
    std::string_view name;
    int signal;
    bool handles;
    bool killed;
  };
  Case cases[] = {
      {.name = "handled", .signal = SIGUSR1, .handles = true, .killed = false},
      {.name = "term", .signal = SIGTERM, .handles = false, .killed = true},
      {.name = "kill", .signal = SIGKILL, .handles = false, .killed = true},
  };
  for (const Case &c : cases) {
    SCOPED_TRACE(c.name);
    ASSERT_THAT(HoldTheDiskUncached(), IsOk());
    ASSERT_OK_AND_ASSIGN(Caller caller, StartCaller(c.handles, [&] {
                           return BackingStatx(DirFd::kCwd, File(), 0,
                                               STATX_BASIC_STATS)
                               .status();
                         }));
    caller_pid_ = caller.pid;
    EXPECT_THAT(StateOf(caller.pid), IsOkAndHolds('D'))
        << "blocked in the read";
    ASSERT_THAT(syscalls::pidfd_send_signal(caller.pidfd, c.signal), IsOk());
    EXPECT_THAT(StateOf(caller.pid), IsOkAndHolds('D')) << "still blocked";
    EXPECT_THAT(syscalls::poll(caller.pidfd, POLLIN, 0), IsOkAndHolds(0));
    ASSERT_THAT(dm_->Resume(), IsOk());
    int status = 0;
    ASSERT_THAT(syscalls::waitpid(caller.pid, &status, 0), IsOk());
    caller_pid_ = 0;
    if (c.killed) {
      ASSERT_TRUE(WIFSIGNALED(status)) << DescribeWaitStatus(status);
      EXPECT_EQ(WTERMSIG(status), c.signal);
    } else {
      ASSERT_TRUE(WIFEXITED(status)) << DescribeWaitStatus(status);
      EXPECT_EQ(WEXITSTATUS(status), kCallWorkedAfterTheHandler)
          << "the handler ran";
    }
    ASSERT_THAT(Unmount(), IsOk());
  }
}

// A getdents64 that waits for the directory's block, with a handled signal
// arriving while it waits and so pending when the block comes: it delivers its
// first entry whatever comes, never fails with EINTR, and stops after that
// entry (fs/readdir.c:filldir64 checks signal_pending only once it has one);
// the next call goes on from there, so every name comes once. With no signal
// the first call returns the whole directory.
TEST_F(BlockedDiskTest, AGetdentsWithASignalPendingEndsAfterItsFirstEntry) {
  ASSERT_OK_AND_ASSIGN(Listing quiet, ListWithTheDiskHeld(0));
  EXPECT_EQ(quiet.first_call_error, 0);
  EXPECT_EQ(quiet.first_call_entries, kFilesInTheDirectory + 2);
  EXPECT_EQ(quiet.handler_ran, 0);

  ASSERT_OK_AND_ASSIGN(Listing signalled, ListWithTheDiskHeld(SIGUSR1));
  EXPECT_EQ(signalled.first_call_error, 0) << "never EINTR";
  EXPECT_EQ(signalled.first_call_entries, 1) << "one entry, then it stops";
  EXPECT_EQ(signalled.entries, kFilesInTheDirectory + 2);
  EXPECT_EQ(signalled.names_twice, 0);
  EXPECT_EQ(signalled.handler_ran, 1);
}

// What a call below works on: its own directory with the file f (with an
// xattr) in it, f's handle, and a descriptor opened before the disk was held:
// the file system's root, or, for a call on a written file, f, written.
struct CallTarget {
  std::string dir;
  FileHandle handle;
  FileDescriptor opened;
};

struct BlockedCall {
  std::string_view name;
  absl::AnyInvocable<absl::Status(const CallTarget &target) const> make;
  bool on_written_file = false;
};

constexpr std::string_view kXattr = "user.a";
// chosen: room for the one short value and the one name.
constexpr size_t kXattrRoom = 256;

absl::Status OpenIt(const CallTarget &t) {
  return BackingOpenat(DirFd::kCwd, absl::StrCat(t.dir, "/f"), O_RDONLY)
      .status();
}
absl::Status OpenByHandle(const CallTarget &t) {
  return t.handle.OpenOn(t.opened, O_PATH).status();
}
absl::Status StatIt(const CallTarget &t) {
  return BackingStatx(DirFd::kCwd, absl::StrCat(t.dir, "/f"), 0,
                      STATX_BASIC_STATS)
      .status();
}
absl::Status UnlinkIt(const CallTarget &t) {
  return BackingUnlinkat(DirFd::kCwd, absl::StrCat(t.dir, "/f"), 0);
}
absl::Status RenameIt(const CallTarget &t) {
  return BackingRenameat2(DirFd::kCwd, absl::StrCat(t.dir, "/f"), DirFd::kCwd,
                          absl::StrCat(t.dir, "/g"), 0);
}
absl::Status MakeDirectoryThere(const CallTarget &t) {
  return MakeDirectory(absl::StrCat(t.dir, "/new"));
}
absl::Status GetXattrOfIt(const CallTarget &t) {
  std::array<char, kXattrRoom> value = {};
  return BackingGetxattr(absl::StrCat(t.dir, "/f"), kXattr, value.data(),
                         value.size())
      .status();
}
absl::Status ListXattrsOfIt(const CallTarget &t) {
  std::array<char, kXattrRoom> names = {};
  return BackingListxattr(absl::StrCat(t.dir, "/f"), names.data(), names.size())
      .status();
}
absl::Status SetXattrOfIt(const CallTarget &t) {
  uint8_t value[] = {'n', 'e', 'w'};
  return BackingSetxattr(absl::StrCat(t.dir, "/f"), kXattr, value, 0);
}
absl::Status RemoveXattrOfIt(const CallTarget &t) {
  return BackingRemovexattr(absl::StrCat(t.dir, "/f"), kXattr);
}
absl::Status FsyncIt(const CallTarget &t) { return BackingFsync(t.opened); }

class BlockedCallTest : public BlockedDiskTest {
 protected:
  void SetUp() override {}

  // On `disk`, a `fstype`, with a directory's blocks in memory and the disk
  // held: a listing of it is answered, while an open of a file in it by its
  // handle, which reads no name, waits for the file's inode.
  void ExpectAListingWaitsForNoInode(std::string_view disk,
                                     std::string_view fstype) {
    UseDisk(disk, fstype);
    if (HasFatalFailure()) return;
    std::string dir = absl::StrCat(mount_point_, "/listed");
    // Between the inodes of the directory and of its last file: more than
    // ext4 and btrfs read ahead. ext4 takes 32 blocks of 16 inodes
    // (fs/ext4/super.c, inode_readahead_blks). A listing on btrfs takes those
    // of the 33 leaves after each one it reads that lie within 64 KiB of it on
    // the disk (fs/btrfs/ctree.c:reada_for_search, Linux v6.18). A leaf is
    // 16 KiB and holds these files' contents (max_inline, 2048 bytes), so 8
    // files at most: 75 leaves lie between.
    constexpr int kFilesBetween = 600;
    constexpr size_t kFileBytes = 2000;
    std::string contents(kFileBytes, 'b');
    ASSERT_THAT(Mount(), IsOk());
    ASSERT_THAT(MakeDirectory(dir), IsOk());
    for (int i = 0; i < kFilesBetween; ++i) {
      ASSERT_THAT(WriteStringToFile(absl::StrCat(dir, "/", i), contents),
                  IsOk());
    }
    ASSERT_THAT(WriteStringToFile(absl::StrCat(dir, "/last"), "l"), IsOk());
    // As in MakeTargets. New files, whatever ran on the disk before: their
    // directory is.
    ASSERT_THAT(MakeDirectory(absl::StrCat(mount_point_, "/later")), IsOk());
    ASSERT_THAT(MakeOtherFiles("later/"), IsOk());
    ASSERT_OK_AND_ASSIGN(FileHandle handle, HandleOf(dir, "last"));
    ASSERT_THAT(Unmount(), IsOk());
    ASSERT_THAT(Mount(), IsOk());
    ASSERT_OK_AND_ASSIGN(
        FileDescriptor root,
        BackingOpenat(DirFd::kCwd, mount_point_, O_RDONLY | O_DIRECTORY));
    ASSERT_THAT(WriteStringToFile("/proc/sys/vm/drop_caches", "3\n"), IsOk());
    ASSERT_THAT(ListDirectory(dir), IsOkAndHolds(SizeIs(kFilesBetween + 1)));

    ASSERT_THAT(dm_->Suspend(), IsOk());
    ASSERT_OK_AND_ASSIGN(Caller lists, StartCaller(/*handles=*/false, [&] {
                           return ListDirectory(dir).status();
                         }));
    caller_pid_ = lists.pid;
    EXPECT_THAT(StateOf(lists.pid), IsOkAndHolds('Z')) << "it has its answer";
    ExpectCallerWorked(lists);
    ASSERT_THAT(dm_->Suspend(), IsOk());
    ASSERT_OK_AND_ASSIGN(Caller opens, StartCaller(/*handles=*/false, [&] {
                           return handle.OpenOn(root, O_PATH).status();
                         }));
    caller_pid_ = opens.pid;
    EXPECT_THAT(StateOf(opens.pid), IsOkAndHolds('D')) << "no inode in memory";
    ExpectCallerWorked(opens);
    ASSERT_THAT(root.Close(), IsOk());
    ASSERT_THAT(Unmount(), IsOk());
  }

  // Each call of blocked_calls_ on `disk`, a `fstype`, with everything but the
  // file system's root uncached and the disk held.
  void ExpectNoneInterrupted(std::string_view disk, std::string_view fstype) {
    UseDisk(disk, fstype);
    if (HasFatalFailure()) return;
    ASSERT_THAT(MakeTargets(), IsOk());
    for (const BlockedCall &call : blocked_calls_) {
      SCOPED_TRACE(absl::StrCat(fstype, " ", call.name));
      ExpectNotInterrupted(call);
      if (HasFatalFailure()) return;
    }
  }

 private:
  // Lets the disk go and waits for the end of `caller`, whose call worked.
  void ExpectCallerWorked(const Caller &caller) {
    ASSERT_THAT(dm_->Resume(), IsOk());
    int status = 0;
    ASSERT_THAT(syscalls::waitpid(caller.pid, &status, 0), IsOk());
    caller_pid_ = 0;
    ASSERT_TRUE(WIFEXITED(status)) << DescribeWaitStatus(status);
    EXPECT_EQ(WEXITSTATUS(status), kCallWorked);
  }

  std::string DirOf(const BlockedCall &call) const {
    return absl::StrCat(mount_point_, "/", call.name);
  }

  absl::Status MakeOtherFiles(std::string_view prefix) const {
    // chosen: a leaf of 16 KiB holds some 40 files, and an inode chunk of xfs
    // 64.
    constexpr int kFiles = 400;
    for (int i = 0; i < kFiles; ++i) {
      RETURN_IF_ERROR(
          WriteStringToFile(absl::StrCat(mount_point_, "/", prefix, i), "o"));
    }
    return absl::OkStatus();
  }

  static absl::StatusOr<FileHandle> HandleOf(const std::string &dir,
                                             std::string_view name) {
    ASSIGN_OR_RETURN(FileDescriptor fd,
                     BackingOpenat(DirFd::kCwd, dir, O_RDONLY | O_DIRECTORY));
    return FileHandle::FromDirEntry(fd, name);
  }

  // One directory for each call, far from both ends of btrfs's one tree of
  // names and inodes, whose blocks a mount reads: the root's at the start,
  // and the highest inode number's at the end
  // (fs/btrfs/disk-io.c:btrfs_init_root_free_objectid, Linux v7.3.9).
  absl::Status MakeTargets() {
    RETURN_IF_ERROR(Mount());
    RETURN_IF_ERROR(MakeOtherFiles("before"));
    for (const BlockedCall &call : blocked_calls_) {
      std::string file = absl::StrCat(DirOf(call), "/f");
      RETURN_IF_ERROR(MakeDirectory(DirOf(call)));
      RETURN_IF_ERROR(WriteStringToFile(file, "f"));
      uint8_t value[] = {'v'};
      RETURN_IF_ERROR(BackingSetxattr(file, kXattr, value, 0));
    }
    RETURN_IF_ERROR(MakeOtherFiles("after"));
    return Unmount();
  }

  // The file system mounted anew, nothing of the target cached but what a
  // call on a descriptor needs, and the disk held.
  absl::StatusOr<CallTarget> HoldTheDisk(const BlockedCall &call) {
    RETURN_IF_ERROR(Mount());
    ASSIGN_OR_RETURN(FileHandle handle, HandleOf(DirOf(call), "f"));
    RETURN_IF_ERROR(Unmount());
    RETURN_IF_ERROR(Mount());
    ASSIGN_OR_RETURN(
        FileDescriptor opened,
        BackingOpenat(DirFd::kCwd, mount_point_, O_RDONLY | O_DIRECTORY));
    if (call.on_written_file) {
      ASSIGN_OR_RETURN(
          opened,
          BackingOpenat(DirFd::kCwd, absl::StrCat(DirOf(call), "/f"), O_RDWR));
      constexpr char kByte = 'w';
      RETURN_IF_ERROR(BackingWrite(opened, &kByte, sizeof(kByte)).status());
    }
    RETURN_IF_ERROR(WriteStringToFile("/proc/sys/vm/drop_caches", "3\n"));
    RETURN_IF_ERROR(dm_->Suspend());
    return CallTarget{.dir = DirOf(call),
                      .handle = std::move(handle),
                      .opened = std::move(opened)};
  }

  void ExpectNotInterrupted(const BlockedCall &call) {
    ASSERT_OK_AND_ASSIGN(CallTarget target, HoldTheDisk(call));
    ASSERT_OK_AND_ASSIGN(Caller caller, StartCaller(/*handles=*/true, [&] {
                           return call.make(target);
                         }));
    caller_pid_ = caller.pid;
    ASSERT_THAT(StateOf(caller.pid), IsOkAndHolds('D'))
        << "blocked on the disk";
    ASSERT_THAT(syscalls::pidfd_send_signal(caller.pidfd, SIGUSR1), IsOk());
    EXPECT_THAT(StateOf(caller.pid), IsOkAndHolds('D')) << "still blocked";
    ASSERT_THAT(dm_->Resume(), IsOk());
    int status = 0;
    ASSERT_THAT(syscalls::waitpid(caller.pid, &status, 0), IsOk());
    caller_pid_ = 0;
    ASSERT_TRUE(WIFEXITED(status)) << DescribeWaitStatus(status);
    EXPECT_EQ(WEXITSTATUS(status), kCallWorkedAfterTheHandler);
    ASSERT_THAT(target.opened.Close(), IsOk());
    ASSERT_THAT(Unmount(), IsOk());
  }

  const BlockedCall blocked_calls_[11] = {
      {.name = "open", .make = OpenIt},
      {.name = "open_by_handle_at", .make = OpenByHandle},
      {.name = "statx", .make = StatIt},
      {.name = "unlink", .make = UnlinkIt},
      {.name = "rename", .make = RenameIt},
      {.name = "mkdir", .make = MakeDirectoryThere},
      {.name = "getxattr", .make = GetXattrOfIt},
      {.name = "listxattr", .make = ListXattrsOfIt},
      {.name = "setxattr", .make = SetXattrOfIt},
      {.name = "removexattr", .make = RemoveXattrOfIt},
      {.name = "fsync", .make = FsyncIt, .on_written_file = true},
  };
};

struct HeldDisk {
  std::string_view name;
  std::string_view disk;
  std::string_view fstype;
};

class BlockedCallFilesystemTest : public BlockedCallTest,
                                  public testing::WithParamInterface<HeldDisk> {
};

// A signal with a handler that arrives in a call's first wait for the disk
// stays pending until the call is on its way back, whatever the call waits for
// meanwhile (its journal, a lock, more reads): a wait that a handled signal
// can end would end at once and the call fail with EINTR. So one signal here
// says what a timer that fires again and again does: more of the same signal
// change nothing while one is pending. Each call works, then the handler runs.
// NOLINTNEXTLINE(misc-override-with-different-visibility): gtest macro code
TEST_P(BlockedCallFilesystemTest, NoCallIsInterruptedByAHandledSignal) {
  ExpectNoneInterrupted(GetParam().disk, GetParam().fstype);
}

// getdents64 says a file's name, inode number and type from the directory
// alone, so a file whose inode cannot be read is listed like any other.
// NOLINTNEXTLINE(misc-override-with-different-visibility): gtest macro code
TEST_P(BlockedCallFilesystemTest, AListingWaitsForNoInode) {
  ExpectAListingWaitsForNoInode(GetParam().disk, GetParam().fstype);
}

// NOLINTNEXTLINE(modernize-type-traits): gtest macro expansion.
INSTANTIATE_TEST_SUITE_P(Cases, BlockedCallFilesystemTest,
                         testing::Values(HeldDisk{"Ext4", "sda", "ext4"},
                                         HeldDisk{"Xfs", "sdb", "xfs"},
                                         HeldDisk{"Btrfs", "sdc", "btrfs"}),
                         bedrock::CaseName());

// How many discards the device-mapper disk `path` has completed: the twelfth
// number of its stat (Documentation/block/stat.rst).
absl::StatusOr<uint64_t> DiscardsOf(std::string_view path) {
  constexpr size_t kDiscards = 11;
  ASSIGN_OR_RETURN(
      std::string stat,
      ReadFileToString(absl::StrCat(
          "/sys/block/", absl::StripPrefix(path, "/dev/"), "/stat")));
  std::vector<std::string_view> numbers =
      absl::StrSplit(stat, absl::ByAnyChar(" \n"), absl::SkipEmpty());
  uint64_t discards = 0;
  if (numbers.size() <= kDiscards ||
      !absl::SimpleAtoi(numbers[kDiscards], &discards)) {
    return InternalErrorBuilder() << "no count of discards: " << stat;
  }
  return discards;
}

class TrimTest : public BlockedDiskTest {
 protected:
  // The mount forgets what was trimmed before. nodiscard: btrfs discards in the
  // background otherwise.
  void SetUp() override { options_ = "nodiscard"; }

  absl::StatusOr<FileDescriptor> MountAndOpen() {
    RETURN_IF_ERROR(Mount());
    return BackingOpenat(DirFd::kCwd, mount_point_, O_RDONLY | O_DIRECTORY);
  }

  // How many discards a trim of the whole filesystem makes that gets `signal`
  // (0: none) in its first wait for the disk. How its program ended is in
  // `status`.
  absl::StatusOr<uint64_t> TrimWith(int signal, int &status) {
    ASSIGN_OR_RETURN(FileDescriptor root, MountAndOpen());
    RETURN_IF_ERROR(WriteStringToFile("/proc/sys/vm/drop_caches", "3\n"));
    ASSIGN_OR_RETURN(uint64_t before, DiscardsOf(dm_->path()));
    RETURN_IF_ERROR(dm_->Suspend());
    ASSIGN_OR_RETURN(Caller caller, StartCaller(/*handles=*/true, [&] {
                       return Fitrim(root, kWholeRange).status();
                     }));
    caller_pid_ = caller.pid;
    ASSIGN_OR_RETURN(char state, StateOf(caller.pid));
    if (state != 'D') {
      return InternalErrorBuilder() << "not blocked on the disk: " << state;
    }
    if (signal != 0) {
      RETURN_IF_ERROR(syscalls::pidfd_send_signal(caller.pidfd, signal));
    }
    RETURN_IF_ERROR(dm_->Resume());
    RETURN_IF_ERROR(syscalls::waitpid(caller.pid, &status, 0).status());
    caller_pid_ = 0;
    RETURN_IF_ERROR(root.Close());
    // xfs does not wait for its discards (fs/xfs/xfs_discard.c:
    // xfs_discard_extents), but its unmount does.
    RETURN_IF_ERROR(Unmount());
    ASSIGN_OR_RETURN(uint64_t after, DiscardsOf(dm_->path()));
    return after - before;
  }
};

class SignalledTrimTest : public TrimTest,
                          public testing::WithParamInterface<HeldDisk> {};

// A trim looks for a SIGKILL that is pending on its thread, and for no other
// signal, and ends there (fatal_signal_pending, in fs/ext4/mballoc.c:
// ext4_trim_interrupted, fs/xfs/xfs_discard.c:xfs_trim_should_stop and
// fs/btrfs/free-space-cache.h:btrfs_trim_interrupted). SIGQUIT ends the program
// too, but only after the whole trim: the kernel makes no SIGKILL of a signal
// that dumps core (kernel/signal.c:complete_signal).
// No proof, and none tried: it is the kernel's answer.
// NOLINTNEXTLINE(misc-override-with-different-visibility): gtest macro code
TEST_P(SignalledTrimTest, OnlyAPendingSigkillEndsATrim) {
  UseDisk(GetParam().disk, GetParam().fstype);
  ASSERT_FALSE(HasFatalFailure());
  int status = 0;
  ASSERT_OK_AND_ASSIGN(uint64_t whole, TrimWith(0, status));
  EXPECT_TRUE(WIFEXITED(status) && WEXITSTATUS(status) == kCallWorked)
      << DescribeWaitStatus(status);
  EXPECT_GT(whole, 1u);

  EXPECT_THAT(TrimWith(SIGUSR1, status), IsOkAndHolds(whole));
  EXPECT_TRUE(WIFEXITED(status) &&
              WEXITSTATUS(status) == kCallWorkedAfterTheHandler)
      << DescribeWaitStatus(status);

  EXPECT_THAT(TrimWith(SIGQUIT, status), IsOkAndHolds(whole));
  EXPECT_TRUE(WIFSIGNALED(status) && WTERMSIG(status) == SIGQUIT)
      << DescribeWaitStatus(status);

  EXPECT_THAT(TrimWith(SIGKILL, status), IsOkAndHolds(Lt(whole)));
  EXPECT_TRUE(WIFSIGNALED(status) && WTERMSIG(status) == SIGKILL)
      << DescribeWaitStatus(status);
}

// NOLINTNEXTLINE(modernize-type-traits): gtest macro expansion.
INSTANTIATE_TEST_SUITE_P(Cases, SignalledTrimTest,
                         testing::Values(HeldDisk{"Ext4", "sda", "ext4"},
                                         HeldDisk{"Xfs", "sdb", "xfs"},
                                         HeldDisk{"Btrfs", "sdc", "btrfs"}),
                         bedrock::CaseName());

// ext4 skips a group that it has trimmed, unless the trim's minlen is below
// that of the last trim, which each trim sets as it ends (fs/ext4/mballoc.c:
// ext4_trim_all_free, s_last_trim_minblks). So after a trim of the long extents
// alone, one call for all of them trims the short ones of every group, and of
// two calls for half of the disk each, the second skips its groups.
// No proof, and none tried: it is the kernel's answer.
TEST_F(TrimTest, Ext4TrimsLessInTwoHalvesThanInOneCall) {
  constexpr off_t kHole = off_t{64} << 10;
  constexpr off_t kFileBytes = off_t{20} << 20;
  constexpr uint64_t kLong = uint64_t{1} << 20;
  UseDisk("sda", "ext4");
  ASSERT_FALSE(HasFatalFailure());
  ASSERT_OK_AND_ASSIGN(FileDescriptor root, MountAndOpen());
  ASSERT_OK_AND_ASSIGN(
      FileDescriptor file,
      BackingOpenat(DirFd::kCwd, File(), O_RDWR | O_CREAT, 0600));
  ASSERT_THAT(BackingFallocate(file, 0, 0, kFileBytes), IsOk());
  for (off_t at = 0; at < kFileBytes; at += 2 * kHole) {
    ASSERT_THAT(
        BackingFallocate(file, FALLOC_FL_PUNCH_HOLE | FALLOC_FL_KEEP_SIZE, at,
                         kHole),
        IsOk());
  }
  // Blocks are free once the journal has their end.
  ASSERT_THAT(BackingSyncfs(root), IsOk());
  ASSERT_OK_AND_ASSIGN(uint64_t sectors,
                       DiskSectors(absl::StripPrefix(dm_->path(), "/dev/")));
  constexpr uint64_t kSectorBytes = 512;
  uint64_t half = sectors * kSectorBytes / 2;
  struct fstrim_range long_ones = kWholeRange;
  long_ones.minlen = kLong;

  ASSERT_THAT(Fitrim(root, long_ones), IsOk());
  ASSERT_OK_AND_ASSIGN(struct fstrim_range once, Fitrim(root, kWholeRange));
  ASSERT_THAT(Fitrim(root, long_ones), IsOk());
  ASSERT_OK_AND_ASSIGN(struct fstrim_range first,
                       Fitrim(root, {.start = 0, .len = half, .minlen = 0}));
  ASSERT_OK_AND_ASSIGN(struct fstrim_range second,
                       Fitrim(root, {.start = half, .len = half, .minlen = 0}));
  EXPECT_GT(first.len, 0u);
  EXPECT_LT(first.len + second.len, once.len);
}

// btrfs ends each trim with all the space that no block group has, whatever the
// range, and remembers till the unmount what it has discarded of it
// (fs/btrfs/extent-tree.c:btrfs_trim_free_extents, CHUNK_TRIMMED). So the first
// piece of a split trim would be about as long as the whole. Here the range
// has no block group: the first of them begins at 1 MB.
// No proof, and none tried: it is the kernel's answer.
TEST_F(TrimTest, BtrfsTrimsAllUnallocatedSpaceWhateverTheRange) {
  constexpr struct fstrim_range kShort = {.start = 0, .len = 4096, .minlen = 0};
  UseDisk("sdc", "btrfs");
  ASSERT_FALSE(HasFatalFailure());
  ASSERT_OK_AND_ASSIGN(FileDescriptor root, MountAndOpen());
  ASSERT_OK_AND_ASSIGN(struct fstrim_range first, Fitrim(root, kShort));
  ASSERT_OK_AND_ASSIGN(struct fstrim_range second, Fitrim(root, kShort));
  // chosen: more than half of the disk's 320 MB, of which a new filesystem has
  // given few to block groups.
  EXPECT_GT(first.len, uint64_t{160} << 20);
  EXPECT_EQ(second.len, 0u);
}

}  // namespace
}  // namespace dcfs
