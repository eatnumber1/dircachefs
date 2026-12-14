// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
// The helpers of guest.h, in a guest, against a real dcfs mount.
#include "test/qemu/guest/guest.h"

#include <fcntl.h>
#include <sys/types.h>

// include-cleaner looks for WEXITED in <stdlib.h>, not <cstdlib>.
// NOLINTNEXTLINE(modernize-deprecated-headers): the macro's header
#include <stdlib.h>

#include <cerrno>
#include <cstdint>
#include <memory>
#include <string>
#include <string_view>
#include <vector>

#include "absl/algorithm/container.h"
#include "absl/base/log_severity.h"
#include "absl/log/scoped_mock_log.h"
#include "absl/status/status.h"
#include "absl/status/status_macros.h"
#include "absl/status/status_matchers.h"
#include "absl/status/statusor.h"
#include "absl/strings/match.h"
#include "absl/strings/numbers.h"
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
#include "gtest/gtest-spi.h"
#include "gtest/gtest.h"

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
        gid_t groups[kMaxGroups];
        ASSIGN_OR_RETURN(int n, syscalls::getgroups(kMaxGroups, groups));
        std::string grp_str;
        for (int i = 0; i < n; ++i) {
          absl::StrAppend(&grp_str, i == 0 ? "" : ",", groups[i]);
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
  ASSERT_THAT(backing::Symlinkat("d/f", DirFd::Cwd(), absl::StrCat(dir, "/l")),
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

TEST(DcfsMountTest, ServesTheBackingAndUnmountsCleanly) {
  ASSERT_OK_AND_ASSIGN(MountSpec spec, NewSpec("serve"));
  ASSERT_THAT(WriteFile(absl::StrCat(spec.source, "/f"), "data"), IsOk());
  absl::StatusOr<std::unique_ptr<DcfsMount>> mount = DcfsMount::Start(spec);
  ASSERT_THAT(mount, IsOk());
  EXPECT_THAT(testonly::ListDirectory(spec.mountpoint),
              IsOkAndHolds(ElementsAre("f")));
  ASSERT_THAT(WriteFile(absl::StrCat(spec.mountpoint, "/g"), "through"),
              IsOk());
  EXPECT_THAT(CompareTrees(spec.mountpoint, spec.source), IsOk());
  EXPECT_THAT((*mount)->Unmount(), IsOk());
  EXPECT_THAT(testonly::ListDirectory(spec.mountpoint),
              IsOkAndHolds(IsEmpty()));
}

// The checked daemon's cost counters: each daemon of the guest writes them to a
// file of its own in the directory guest/init exports as $DCFS_COUNTERS_DIR
// (/tmp/cost-counters), which cost_report sums into the COST-DAEMON line that
// every guest prints; a restart is a daemon with a file of its own.
TEST(DcfsMountTest, EachDaemonWritesItsCostCountersToAFileOfItsOwn) {
  constexpr std::string_view kDirectory = "/tmp/cost-counters";
  ASSERT_OK_AND_ASSIGN(MountSpec spec, NewSpec("counters"));
  ASSERT_OK_AND_ASSIGN(std::vector<std::string> before,
                       testonly::ListDirectory(kDirectory));
  for (int daemon = 0; daemon < 2; ++daemon) {
    absl::StatusOr<std::unique_ptr<DcfsMount>> mount = DcfsMount::Start(spec);
    ASSERT_THAT(mount, IsOk());
    ASSERT_THAT(WriteFile(absl::StrCat(spec.mountpoint, "/f"), "x"), IsOk());
    EXPECT_THAT((*mount)->Unmount(), IsOk());
  }
  ASSERT_OK_AND_ASSIGN(std::vector<std::string> after,
                       testonly::ListDirectory(kDirectory));
  ASSERT_EQ(after.size(), before.size() + 2);
  for (const std::string &name : after) {
    if (absl::c_linear_search(before, name)) continue;
    // Every opcode has its line from the start: it is its value, above 0, that
    // says the daemon counted (a daemon that counts nothing fails here).
    ASSERT_OK_AND_ASSIGN(
        std::string text,
        testonly::ReadFileToString(absl::StrCat(kDirectory, "/", name)));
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
  EXPECT_THAT(testonly::ListDirectory(spec.mountpoint),
              IsOkAndHolds(IsEmpty()));
  absl::StatusOr<std::unique_ptr<DcfsMount>> again = DcfsMount::Start(spec);
  ASSERT_THAT(again, IsOk());
  EXPECT_THAT(testonly::ListDirectory(spec.mountpoint),
              IsOkAndHolds(ElementsAre("f")));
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
  ASSERT_THAT(testonly::RunCommand({"/bin/busybox", "killall", "-9", "dcfs"}),
              IsOk());
  EXPECT_THAT((*mount)->Unmount(),
              StatusIs(absl::StatusCode::kInternal,
                       HasSubstr("was killed by signal 9 at unmount")));
}

TEST(DcfsMountTest, ALogThatCannotBeReadIsSaidSoInTheError) {
  ASSERT_OK_AND_ASSIGN(MountSpec spec, NewSpec("nolog"));
  absl::StatusOr<std::unique_ptr<DcfsMount>> mount = DcfsMount::Start(spec);
  ASSERT_THAT(mount, IsOk());
  // The only log in /tmp is this mount's: the others are gone with theirs.
  ASSERT_OK_AND_ASSIGN(std::vector<std::string> names,
                       testonly::ListDirectory("/tmp"));
  for (const std::string &name : names) {
    if (absl::StartsWith(name, "dcfs-")) {
      ASSERT_THAT(syscalls::unlink(absl::StrCat("/tmp/", name)), IsOk());
    }
  }
  ASSERT_THAT(testonly::RunCommand({"/bin/busybox", "killall", "-9", "dcfs"}),
              IsOk());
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
  ASSERT_THAT(testonly::RunCommand({"/bin/umount", spec.mountpoint}), IsOk());
  absl::ScopedMockLog log(absl::MockLogDefault::kIgnoreUnexpected);
  EXPECT_CALL(log, Log(absl::LogSeverity::kError, testing::_,
                       AllOf(HasSubstr("Cleaning up the dcfs mount on"),
                             HasSubstr("/bin/umount -l"))));
  log.StartCapturingLogs();
  mount->reset();
}

}  // namespace
}  // namespace dcfs
