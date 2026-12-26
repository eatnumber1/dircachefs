// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
// The helpers of guest.h, in a guest, against a real dcfs mount.
#include "test/qemu/guest/guest.h"

#include <fcntl.h>
#include <linux/fuse.h>
#include <sched.h>
// include-cleaner looks for SIGKILL in <signal.h>, not <csignal>.
// NOLINTNEXTLINE(modernize-deprecated-headers): the macro's header
#include <signal.h>
#include <sys/mount.h>  // IWYU pragma: keep (MS_* macros)
#include <sys/poll.h>
#include <sys/socket.h>
#include <sys/stat.h>
#include <sys/types.h>

// include-cleaner looks for WEXITED in <stdlib.h>, not <cstdlib>.
// NOLINTNEXTLINE(modernize-deprecated-headers): the macro's header
#include <stdlib.h>

#include <array>
#include <cerrno>
#include <cstddef>
#include <cstdint>
#include <memory>
#include <span>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

#include "absl/algorithm/container.h"
#include "absl/base/log_severity.h"
#include "absl/cleanup/cleanup.h"
#include "absl/log/scoped_mock_log.h"
#include "absl/status/status.h"
#include "absl/status/status_macros.h"
#include "absl/status/status_matchers.h"
#include "absl/status/statusor.h"
#include "absl/strings/match.h"
#include "absl/strings/numbers.h"
#include "absl/strings/str_cat.h"
#include "absl/time/time.h"
#include "bedrock/backing_syscalls.h"
#include "bedrock/fd.h"
#include "bedrock/ret_check.h"
#include "bedrock/span_of.h"
#include "bedrock/status.h"
#include "bedrock/syscalls.h"
#include "bedrock/syscalls_process.h"
#include "bedrock/testonly/assert_ok_and_assign.h"
#include "bedrock/testonly/files.h"
#include "bedrock/testonly/process.h"
#include "gmock/gmock.h"
#include "gtest/gtest-spi.h"
#include "gtest/gtest.h"
#include "test/qemu/guest/fuse_read_buffer.h"

namespace dcfs {
namespace {

using ::absl_testing::IsOk;
using ::absl_testing::IsOkAndHolds;
using ::absl_testing::StatusIs;
using ::testing::AllOf;
using ::testing::ElementsAre;
using ::testing::HasSubstr;
using ::testing::IsEmpty;
using ::testing::StartsWith;

// chosen: a supplementary group of the test identity.
constexpr gid_t kSupplementary = 3000;
// chosen: another user the caller cannot become. The expected message below
// names it (setresgid(2000)), so it is 2000 in both uid and gid.
constexpr uid_t kOtherUser = 2000;
// chosen: room for the groups of the test identity, which has one
// (getgroups(2) fails with EINVAL when the array is smaller).
constexpr int kMaxGroups = 16;

// A source directory on the guest's disk, a cache database and a mount point
// (/mnt is guest/init's).
absl::StatusOr<MountSpec> NewSpec(std::string_view name) {
  MountSpec spec = {.source = absl::StrCat(TestTmp(), "/", name, "-src"),
                    .mountpoint = absl::StrCat("/mnt/", name),
                    .cache_db = absl::StrCat("/tmp/", name, "-cache/db")};
  RETURN_IF_ERROR(Mkdir(spec.source));
  RETURN_IF_ERROR(Mkdir(spec.mountpoint));
  RETURN_IF_ERROR(Mkdir(absl::StrCat("/tmp/", name, "-cache")));
  return spec;
}

TEST(InChildTest, ReturnsWhatTheFunctionReturned) {
  absl::StatusOr<std::string> got =
      InChild([]() -> absl::StatusOr<std::string> { return "hello"; });
  ASSERT_THAT(got, IsOk());
  EXPECT_EQ(*got, "hello");
}

TEST(InChildTest, WhatTheChildDoesStaysInTheChild) {
  ASSERT_OK_AND_ASSIGN(std::string child_cwd,
                       InChild([]() -> absl::StatusOr<std::string> {
                         RETURN_IF_ERROR(syscalls::chdir("/proc"));
                         return syscalls::getcwd();
                       }));
  EXPECT_EQ(child_cwd, "/proc");
  ASSERT_OK_AND_ASSIGN(std::string parent_cwd, syscalls::getcwd());
  EXPECT_NE(parent_cwd, "/proc");
}

TEST(InChildTest, RunsAsTheGivenUserAndGroups) {
  absl::StatusOr<std::string> got = InChild(
      []() -> absl::StatusOr<std::string> {
        std::array<gid_t, kMaxGroups> groups = {};
        ASSIGN_OR_RETURN(int n, syscalls::getgroups(kMaxGroups, groups.data()));
        std::string grp_str;
        for (int i = 0; i < n; ++i) {
          absl::StrAppend(&grp_str, i == 0 ? "" : ",",
                          groups[static_cast<size_t>(i)]);
        }
        return absl::StrCat(syscalls::getuid(), ":", syscalls::geteuid(), ":",
                            syscalls::getgid(), ":", syscalls::getegid(), ":",
                            grp_str);
      },
      Identity{
          .uid = kAliceUid, .gid = kSharedGroup, .groups = {kSupplementary}});
  ASSERT_THAT(got, IsOk());
  EXPECT_EQ(*got, "1000:1000:2000:2000:3000");
}

TEST(InChildTest, PropagatesCallbackError) {
  EXPECT_THAT(
      InChild([]() -> absl::StatusOr<std::string> {
        return absl::PermissionDeniedError("denied");
      }),
      StatusIs(absl::StatusCode::kPermissionDenied, HasSubstr("denied")));
}

TEST(InChildTest, AnErrnoStatusArrivesWithItsMessageAndItsErrno) {
  absl::StatusOr<std::string> got =
      InChild([]() -> absl::StatusOr<std::string> {
        return ErrnoToStatus(ENOENT, "open x");
      });
  EXPECT_THAT(got, StatusIs(absl::StatusCode::kNotFound,
                            "open x: No such file or directory"));
  EXPECT_EQ(StatusToErrno(got.status()), ENOENT);
}

TEST(InChildTest, ACallerThatCannotTakeRootBackCannotChangeUser) {
  absl::StatusOr<std::string> got = InChild(
      []() -> absl::StatusOr<std::string> {
        return InChild(
            []() -> absl::StatusOr<std::string> { return "x"; },
            Identity{.uid = kOtherUser, .gid = kOtherUser, .groups = {}});
      },
      Identity{.uid = kAliceUid, .gid = kAliceGid, .groups = {}});
  EXPECT_THAT(got, StatusIs(absl::StatusCode::kPermissionDenied,
                            AllOf(HasSubstr("could not become the user"),
                                  HasSubstr("setresgid(2000"))));
  EXPECT_EQ(StatusToErrno(got.status()), EPERM);
}

TEST(InChildTest, AChildThatExitsWithoutAnAnswerIsAnError) {
  EXPECT_THAT(
      InChild([]() -> absl::StatusOr<std::string> { syscalls::_exit(0); }),
      StatusIs(absl::StatusCode::kInternal,
               HasSubstr("without producing an answer")));
}

TEST(InChildTest, AChildThatDiesBeforeReturningIsAnError) {
  EXPECT_THAT(
      InChild([]() -> absl::StatusOr<std::string> { syscalls::_exit(7); }),
      StatusIs(absl::StatusCode::kInternal,
               HasSubstr("exited with status 7 before")));
}

// What a child of a fork reads into the buffer is in the parent's: the fork
// made no copy of it.
TEST(FuseReadBufferTest, AForkDoesNotCopyIt) {
  ASSERT_OK_AND_ASSIGN(FuseReadBuffer buffer, FuseReadBuffer::OfSize(1));
  ASSERT_OK_AND_ASSIGN(auto ends,
                       syscalls::socketpair(AF_UNIX, SOCK_STREAM, 0));
  auto &[device, kernel] = ends;
  ASSERT_THAT(BackingWrite(kernel, "ab", 2), IsOkAndHolds(2));
  ASSERT_OK_AND_ASSIGN(std::span<const char> read, buffer.Read(device));
  EXPECT_THAT(read, ElementsAre('a'));
  ASSERT_THAT(InChild([&]() -> absl::StatusOr<std::string> {
                RETURN_IF_ERROR(buffer.Read(device).status());
                return "read";
              }),
              IsOkAndHolds("read"));
  EXPECT_THAT(read, ElementsAre('b'));
}

TEST(WriteFileTest, CreatesAndTruncates) {
  std::string path = absl::StrCat(TestTmp(), "/written");
  ASSERT_THAT(WriteFile(path, "a longer text"), IsOk());
  ASSERT_THAT(WriteFile(path, "short"), IsOk());
  absl::StatusOr<struct stat> st = syscalls::stat(path);
  ASSERT_THAT(st, IsOk());
  EXPECT_EQ(st->st_size, 5);
}

TEST(SnapshotTest, OneLinePerEntryWithTheContentsOfFiles) {
  std::string dir = absl::StrCat(TestTmp(), "/snap");
  ASSERT_THAT(Mkdir(dir), IsOk());
  ASSERT_THAT(syscalls::mkdir(absl::StrCat(dir, "/d"), 0700), IsOk());
  ASSERT_THAT(WriteFile(absl::StrCat(dir, "/d/f"), "abc"), IsOk());
  ASSERT_THAT(BackingSymlinkat("d/f", DirFd::kCwd, absl::StrCat(dir, "/l")),
              IsOk());
  EXPECT_THAT(Snapshot(dir),
              IsOkAndHolds(ElementsAre("./d d 4096 700 2",
                                       StartsWith("./d/f f 3 644 1 "),
                                       StartsWith("./l l"))));
}

class CompareTreesTest : public ::testing::Test {
 protected:
  void SetUp() override {
    std::string test =
        ::testing::UnitTest::GetInstance()->current_test_info()->name();
    a_ = absl::StrCat(TestTmp(), "/", test, "-a");
    b_ = absl::StrCat(TestTmp(), "/", test, "-b");
    ASSERT_THAT(Mkdir(a_), IsOk());
    ASSERT_THAT(Mkdir(b_), IsOk());
    ASSERT_THAT(WriteFile(absl::StrCat(a_, "/f"), "one"), IsOk());
  }
  std::string a_, b_;
};

TEST_F(CompareTreesTest, EqualTreesAreOk) {
  ASSERT_THAT(WriteFile(absl::StrCat(b_, "/f"), "one"), IsOk());
  EXPECT_THAT(CompareTrees(a_, b_), IsOk());
}

TEST_F(CompareTreesTest, ADifferentByteFailsAndNamesTheSide) {
  ASSERT_THAT(WriteFile(absl::StrCat(b_, "/f"), "two"), IsOk());
  EXPECT_THAT(CompareTrees(a_, b_),
              StatusIs(absl::StatusCode::kInternal,
                       AllOf(HasSubstr("< ./f f 3"), HasSubstr("> ./f f 3"))));
}

TEST_F(CompareTreesTest, AMissingFileFails) {
  EXPECT_THAT(CompareTrees(a_, b_),
              StatusIs(absl::StatusCode::kInternal, HasSubstr("< ./f f 3")));
}

constexpr std::string_view kIoStat =
    "8:0 rbytes=4096 wbytes=0 rios=1 wios=0 dbytes=0 dios=0\n"
    "8:16 rbytes=20480 wbytes=8192 rios=5 wios=2 dbytes=0 dios=0\n"
    "254:0 rbytes=1 wbytes=1 rios=9 wios=9 dbytes=0 dios=0\n";

TEST(CgroupReadRequestsTest, ReadsTheRiosOfTheDevicesLine) {
  EXPECT_THAT(CgroupReadRequests(kIoStat, 8, 16), IsOkAndHolds(5));
  EXPECT_THAT(CgroupReadRequests(kIoStat, 8, 0), IsOkAndHolds(1));
  EXPECT_THAT(CgroupReadRequests(kIoStat, 254, 0), IsOkAndHolds(9));
}

TEST(CgroupReadRequestsTest, ADeviceWithNoLineHasIssuedNone) {
  EXPECT_THAT(CgroupReadRequests(kIoStat, 8, 32), IsOkAndHolds(0));
  EXPECT_THAT(CgroupReadRequests("", 8, 16), IsOkAndHolds(0));
}

TEST(CgroupReadRequestsTest, TheMinorNumberIsNotAPrefixMatch) {
  EXPECT_THAT(
      CgroupReadRequests("8:160 rbytes=0 wbytes=0 rios=7 wios=0\n", 8, 16),
      IsOkAndHolds(0));
}

TEST(CgroupReadRequestsTest, ALineWithoutRiosIsAnError) {
  EXPECT_THAT(CgroupReadRequests("8:16 rbytes=0 wbytes=0\n", 8, 16),
              StatusIs(absl::StatusCode::kInternal, HasSubstr("rios")));
}

TEST(ExpectSameAsBackingTest, EqualAnswersPass) {
  ExpectSameAsBacking("nlink=0", "nlink=0");
}

TEST(ExpectSameAsBackingTest, DifferentAnswersFailAndShowBoth) {
  EXPECT_NONFATAL_FAILURE(ExpectSameAsBacking("nlink=0", "ESTALE"),
                          "backing filesystem: 'nlink=0'; dcfs: 'ESTALE'");
}

// The request of `opcode` on the node `nodeid` read from the FUSE device
// `device`; an error if the next request is another.
absl::StatusOr<fuse_in_header> ReadRequest(const FileDescriptor &device,
                                           uint32_t opcode, uint64_t nodeid) {
  // fs/fuse/dev.c:fuse_dev_do_read refuses a buffer smaller than this, and a
  // server that grants a max_write of 4096 needs no larger one (Linux
  // v7.3-rc7).
  std::array<char, FUSE_MIN_READ_BUFFER> buffer{};
  ASSIGN_OR_RETURN(size_t n, BackingRead(device, buffer.data(), buffer.size()));
  fuse_in_header header = {};
  RET_CHECK_GE(n, sizeof(header)) << "a FUSE request has its header";
  header = Load<fuse_in_header>(std::span<const char>(buffer));
  if (header.opcode != opcode || header.nodeid != nodeid) {
    return FailedPreconditionErrorBuilder()
           << "the server read opcode " << header.opcode << " on node "
           << header.nodeid << ", not " << opcode << " on " << nodeid;
  }
  return header;
}

// Writes the reply `out` of `size` bytes to the request `header`.
absl::Status Reply(const FileDescriptor &device, const fuse_in_header &header,
                   const void *out, size_t size) {
  fuse_out_header reply = {};
  reply.len = static_cast<uint32_t>(sizeof(reply) + size);
  reply.unique = header.unique;
  std::string bytes(reinterpret_cast<const char *>(&reply), sizeof(reply));
  bytes.append(static_cast<const char *>(out), size);
  ASSIGN_OR_RETURN(size_t n, BackingWrite(device, bytes.data(), bytes.size()));
  RET_CHECK_EQ(n, bytes.size()) << "a FUSE reply is written whole";
  return absl::OkStatus();
}

// In a mount namespace of its own, a FUSE server of this function's own at
// `mountpoint`, and StatTopmostRoot of it in a child: OK if that stat asked
// the server, which it can only after the server answered FUSE_INIT
// (fs/fuse/dev.c:fuse_get_req, Linux v7.3-rc7). An error if the child ended
// first: the filesystem under the mount answered. The server fails, after
// reading it, on a stat request of another opcode than `stat_opcode`.
absl::Status StatTopmostRootAsksTheServer(std::string_view mountpoint,
                                          uint32_t stat_opcode) {
  RETURN_IF_ERROR(syscalls::unshare(CLONE_NEWNS));
  RETURN_IF_ERROR(
      BackingMount("none", "/", nullptr, MS_REC | MS_PRIVATE, nullptr));
  ASSIGN_OR_RETURN(FileDescriptor device,
                   BackingOpenat(DirFd::kCwd, "/dev/fuse", O_RDWR));
  std::string data = FuseMountData(device);
  RETURN_IF_ERROR(
      BackingMount("stat-root", mountpoint, "fuse", 0, data.c_str()));
  // A request the server has read waits for its answer even through SIGKILL
  // (fs/fuse/dev.c:request_wait_answer); the device's last release aborts
  // the connection, which ends it (fuse_dev_release). So the waiter holds no
  // reference to the device, and the cleanup closes the server's first.
  ASSIGN_OR_RETURN(pid_t waiter, syscalls::fork());
  if (waiter == 0) {
    bool stated = device.Close().ok() && StatTopmostRoot(mountpoint).ok();
    syscalls::_exit(stated ? 0 : 1);
  }
  absl::Cleanup reap = [waiter, &device] {
    device.Close().IgnoreError();
    syscalls::kill(waiter, SIGKILL).IgnoreError();
    syscalls::waitpid(waiter, nullptr, 0).IgnoreError();
  };
  ASSIGN_OR_RETURN(FileDescriptor waiter_done, syscalls::pidfd_open(waiter));

  // The mount queued FUSE_INIT (fs/fuse/inode.c:fuse_fill_super), which
  // names no node.
  ASSIGN_OR_RETURN(fuse_in_header init, ReadRequest(device, FUSE_INIT, 0));
  fuse_init_out init_out = {};
  init_out.major = FUSE_KERNEL_VERSION;
  init_out.minor = FUSE_KERNEL_MINOR_VERSION;
  // The smallest the kernel takes (fs/fuse/inode.c:process_init_reply).
  constexpr uint32_t kMaxWrite = 4096;
  init_out.max_write = kMaxWrite;
  RETURN_IF_ERROR(Reply(device, init, &init_out, sizeof(init_out)));

  // The waiter's stat reaches the server, or the waiter ends without it.
  std::array<syscalls::PollEntry, 2> wait = {
      syscalls::PollEntry{.fd = device, .events = POLLIN},
      syscalls::PollEntry{.fd = waiter_done, .events = POLLIN}};
  RETURN_IF_ERROR(syscalls::poll(wait, absl::InfiniteDuration()).status());
  if ((wait[0].revents & POLLIN) == 0) {
    return FailedPreconditionErrorBuilder()
           << "StatTopmostRoot(" << mountpoint
           << ") returned without asking the server";
  }
  ASSIGN_OR_RETURN(fuse_in_header getattr,
                   ReadRequest(device, stat_opcode, FUSE_ROOT_ID));
  // chosen: an empty directory's mode and link count, which no check reads.
  constexpr mode_t kRootMode = S_IFDIR | 0755;
  constexpr uint32_t kRootLinks = 2;
  fuse_attr_out attr_out = {};
  attr_out.attr.ino = FUSE_ROOT_ID;
  attr_out.attr.mode = kRootMode;
  attr_out.attr.nlink = kRootLinks;
  RETURN_IF_ERROR(Reply(device, getattr, &attr_out, sizeof(attr_out)));
  int wait_status = -1;
  RETURN_IF_ERROR(syscalls::waitpid(waiter, &wait_status, 0).status());
  std::move(reap).Cancel();
  RET_CHECK_EQ(wait_status, 0) << "the stat of the served root succeeds";
  return absl::OkStatus();
}

// StatTopmostRootAsksTheServer(`mountpoint`, `stat_opcode`) in a child, whose
// mount namespace ends with it.
absl::Status InChildStatTopmostRootAsksTheServer(std::string_view mountpoint,
                                                 uint32_t stat_opcode) {
  return InChild([&]() -> absl::StatusOr<std::string> {
           RETURN_IF_ERROR(
               StatTopmostRootAsksTheServer(mountpoint, stat_opcode));
           return "";
         })
      .status();
}

TEST(StatTopmostRootTest, AsksTheServerOfAMountOnADirectory) {
  std::string dir = absl::StrCat(TestTmp(), "/stat_topmost");
  ASSERT_THAT(Mkdir(dir), IsOk());
  EXPECT_THAT(InChildStatTopmostRootAsksTheServer(dir, FUSE_GETATTR), IsOk());
}

// The check's own failure after the server has read the waiter's request
// is reported, not a hang: here the server expects a FUSE_LOOKUP.
TEST(StatTopmostRootTest, AServerThatFailsAfterReadingTheRequestEnds) {
  std::string dir = absl::StrCat(TestTmp(), "/stat_topmost_fails");
  ASSERT_THAT(Mkdir(dir), IsOk());
  EXPECT_THAT(InChildStatTopmostRootAsksTheServer(dir, FUSE_LOOKUP),
              StatusIs(absl::StatusCode::kFailedPrecondition,
                       absl::StrCat("the server read opcode ", FUSE_GETATTR,
                                    " on node ", FUSE_ROOT_ID, ", not ",
                                    FUSE_LOOKUP, " on ", FUSE_ROOT_ID)));
}

// A walk of "/" starts at the process's root and stays there
// (fs/namei.c:path_init and nd_jump_root; link_path_walk returns at once when
// nothing follows the slashes), so a stat of "/" is answered by the
// filesystem under a mount stacked on it (Linux v7.3-rc7).
TEST(StatTopmostRootTest, AsksTheServerOfAMountOnTheProcessRoot) {
  EXPECT_THAT(InChildStatTopmostRootAsksTheServer("/", FUSE_GETATTR), IsOk());
}

TEST(DcfsMountTest, ServesTheBackingAndUnmountsCleanly) {
  ASSERT_OK_AND_ASSIGN(MountSpec spec, NewSpec("serve"));
  ASSERT_THAT(WriteFile(absl::StrCat(spec.source, "/f"), "data"), IsOk());
  absl::StatusOr<std::unique_ptr<DcfsMount>> mount = DcfsMount::Start(spec);
  ASSERT_THAT(mount, IsOk());
  EXPECT_THAT(ListDirectory(spec.mountpoint), IsOkAndHolds(ElementsAre("f")));
  ASSERT_THAT(WriteFile(absl::StrCat(spec.mountpoint, "/g"), "through"),
              IsOk());
  EXPECT_THAT(CompareTrees(spec.mountpoint, spec.source), IsOk());
  EXPECT_THAT((*mount)->Unmount(), IsOk());
  EXPECT_THAT(ListDirectory(spec.mountpoint), IsOkAndHolds(IsEmpty()));
}

// The checked daemon's cost counters: each daemon of the guest writes them to a
// file of its own in the directory guest/init exports as $DCFS_COUNTERS_DIR
// (/tmp/cost-counters), which cost_report sums into the COST-DAEMON line that
// every guest prints; a restart is a daemon with a file of its own.
TEST(DcfsMountTest, EachDaemonWritesItsCostCountersToAFileOfItsOwn) {
  constexpr std::string_view kDirectory = "/tmp/cost-counters";
  ASSERT_OK_AND_ASSIGN(MountSpec spec, NewSpec("counters"));
  ASSERT_OK_AND_ASSIGN(std::vector<std::string> before,
                       ListDirectory(kDirectory));
  for (int daemon = 0; daemon < 2; ++daemon) {
    absl::StatusOr<std::unique_ptr<DcfsMount>> mount = DcfsMount::Start(spec);
    ASSERT_THAT(mount, IsOk());
    ASSERT_THAT(WriteFile(absl::StrCat(spec.mountpoint, "/f"), "x"), IsOk());
    EXPECT_THAT((*mount)->Unmount(), IsOk());
  }
  ASSERT_OK_AND_ASSIGN(std::vector<std::string> after,
                       ListDirectory(kDirectory));
  ASSERT_EQ(after.size(), before.size() + 2);
  for (const std::string &name : after) {
    if (absl::c_linear_search(before, name)) continue;
    // Every opcode has its line from the start: it is its value, above 0, that
    // says the daemon counted (a daemon that counts nothing fails here).
    ASSERT_OK_AND_ASSIGN(std::string text,
                         ReadFileToString(absl::StrCat(kDirectory, "/", name)));
    constexpr std::string_view kLine = "request.LOOKUP ";
    size_t at = text.find(kLine);
    ASSERT_NE(at, std::string::npos) << name;
    std::string_view value = std::string_view(text).substr(at + kLine.size());
    value = value.substr(0, value.find('\n'));
    uint64_t looked_up = 0;
    ASSERT_TRUE(absl::SimpleAtoi(value, &looked_up)) << name << ": " << value;
    EXPECT_GT(looked_up, 0u) << name;
  }
}

TEST(DcfsMountTest, ACrashedDaemonLeavesTheBackingAndItCanBeMountedAgain) {
  ASSERT_OK_AND_ASSIGN(MountSpec spec, NewSpec("crash"));
  absl::StatusOr<std::unique_ptr<DcfsMount>> mount = DcfsMount::Start(spec);
  ASSERT_THAT(mount, IsOk());
  ASSERT_THAT(WriteFile(absl::StrCat(spec.mountpoint, "/f"), "x"), IsOk());
  ASSERT_THAT((*mount)->Crash(), IsOk());
  EXPECT_THAT(ListDirectory(spec.mountpoint), IsOkAndHolds(IsEmpty()));
  absl::StatusOr<std::unique_ptr<DcfsMount>> again = DcfsMount::Start(spec);
  ASSERT_THAT(again, IsOk());
  EXPECT_THAT(ListDirectory(spec.mountpoint), IsOkAndHolds(ElementsAre("f")));
  EXPECT_THAT((*again)->Unmount(), IsOk());
}

// Running() says whether the daemon was reaped, not whether it is alive:
// Alive() is the check that a daemon has not died unnoticed.
TEST(DcfsMountTest, AnExitedButUnreapedDaemonIsNotAlive) {
  ASSERT_OK_AND_ASSIGN(MountSpec spec, NewSpec("alive"));
  absl::StatusOr<std::unique_ptr<DcfsMount>> mount = DcfsMount::Start(spec);
  ASSERT_THAT(mount, IsOk());
  EXPECT_THAT((*mount)->Alive(), IsOk());
  ASSERT_OK_AND_ASSIGN(pid_t pid, (*mount)->Running());
  ASSERT_THAT((*mount)->Kill(), IsOk());
  // Wait for the exit without reaping: the daemon is a zombie, so Running()
  // still answers.
  ASSERT_OK_AND_ASSIGN(syscalls::WaitIdResult ended,
                       syscalls::waitid(pid, WEXITED | WNOWAIT));
  ASSERT_EQ(ended.pid, pid);
  EXPECT_THAT((*mount)->Running(), IsOk());
  EXPECT_THAT((*mount)->Alive(), StatusIs(absl::StatusCode::kInternal,
                                          HasSubstr("was killed by signal 9")));
  EXPECT_THAT((*mount)->Crash(), IsOk());
}

TEST(DcfsMountTest, ADaemonThatExitsWithoutMountingIsReported) {
  ASSERT_OK_AND_ASSIGN(MountSpec spec, NewSpec("bad"));
  absl::StrAppend(&spec.source, "-missing");
  EXPECT_THAT(DcfsMount::Start(spec), StatusIs(absl::StatusCode::kInternal,
                                               HasSubstr("without mounting")));
}

// The helper looks at the mount point before anything is made
// (MountHelperMain).
TEST(DcfsMountTest, AMountPointThatDoesNotExistIsNamed) {
  ASSERT_OK_AND_ASSIGN(MountSpec spec, NewSpec("nowhere"));
  absl::StrAppend(&spec.mountpoint, "-missing");
  EXPECT_THAT(
      DcfsMount::Start(spec),
      StatusIs(absl::StatusCode::kInternal,
               AllOf(HasSubstr(absl::StrCat("MOUNTPOINT ", spec.mountpoint)),
                     HasSubstr("No such file or directory"))));
}

TEST(DcfsMountTest, TheErrorCarriesWhatTheDaemonWrote) {
  ASSERT_OK_AND_ASSIGN(MountSpec spec, NewSpec("log"));
  spec.flags = {"no_such_option"};
  EXPECT_THAT(DcfsMount::Start(spec), StatusIs(absl::StatusCode::kInternal,
                                               HasSubstr("no_such_option")));
}

TEST(DcfsMountTest, AMountThatIsGoneCannotBeUnmountedOrCrashedAgain) {
  ASSERT_OK_AND_ASSIGN(MountSpec spec, NewSpec("twice"));
  absl::StatusOr<std::unique_ptr<DcfsMount>> mount = DcfsMount::Start(spec);
  ASSERT_THAT(mount, IsOk());
  ASSERT_THAT((*mount)->Unmount(), IsOk());
  EXPECT_THAT((*mount)->Unmount(),
              StatusIs(absl::StatusCode::kFailedPrecondition,
                       HasSubstr("already unmounted or crashed")));
  EXPECT_THAT((*mount)->Crash(),
              StatusIs(absl::StatusCode::kFailedPrecondition,
                       HasSubstr("already unmounted or crashed")));
}

TEST(DcfsMountTest, ADaemonKilledAtUnmountIsReported) {
  ASSERT_OK_AND_ASSIGN(MountSpec spec, NewSpec("killed"));
  absl::StatusOr<std::unique_ptr<DcfsMount>> mount = DcfsMount::Start(spec);
  ASSERT_THAT(mount, IsOk());
  ASSERT_THAT(RunCommand({"/bin/busybox", "killall", "-9", "dcfs"}), IsOk());
  EXPECT_THAT((*mount)->Unmount(),
              StatusIs(absl::StatusCode::kInternal,
                       HasSubstr("was killed by signal 9 at unmount")));
}

TEST(DcfsMountTest, ALogThatCannotBeReadIsSaidSoInTheError) {
  ASSERT_OK_AND_ASSIGN(MountSpec spec, NewSpec("nolog"));
  absl::StatusOr<std::unique_ptr<DcfsMount>> mount = DcfsMount::Start(spec);
  ASSERT_THAT(mount, IsOk());
  // The only log in /tmp is this mount's: the others are gone with theirs.
  ASSERT_OK_AND_ASSIGN(std::vector<std::string> names, ListDirectory("/tmp"));
  for (const std::string &name : names) {
    if (absl::StartsWith(name, "dcfs-")) {
      ASSERT_THAT(syscalls::unlink(absl::StrCat("/tmp/", name)), IsOk());
    }
  }
  ASSERT_THAT(RunCommand({"/bin/busybox", "killall", "-9", "dcfs"}), IsOk());
  EXPECT_THAT((*mount)->Unmount(),
              StatusIs(absl::StatusCode::kInternal,
                       AllOf(HasSubstr("was killed by signal 9 at unmount"),
                             HasSubstr("its stderr: unreadable ("))));
}

TEST(DcfsMountTest, ADestroyedMountThatCannotBeCleanedUpSaysSo) {
  ASSERT_OK_AND_ASSIGN(MountSpec spec, NewSpec("leftover"));
  absl::StatusOr<std::unique_ptr<DcfsMount>> mount = DcfsMount::Start(spec);
  ASSERT_THAT(mount, IsOk());
  // The daemon exits by itself; the destructor's lazy umount then finds
  // nothing mounted.
  ASSERT_THAT(RunCommand({"/bin/umount", spec.mountpoint}), IsOk());
  absl::ScopedMockLog log(absl::MockLogDefault::kIgnoreUnexpected);
  EXPECT_CALL(log, Log(absl::LogSeverity::kError, testing::_,
                       AllOf(HasSubstr("Cleaning up the dcfs mount on"),
                             HasSubstr("/bin/umount -l"))));
  log.StartCapturingLogs();
  mount->reset();
}

}  // namespace
}  // namespace dcfs
