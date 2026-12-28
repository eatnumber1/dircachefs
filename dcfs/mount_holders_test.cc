// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
// What the guest test of the refused start (test/qemu/guest/
// crashed_daemon_test.cc) cannot show: how a device is read, whole; how the
// search goes over a directory of the shape of /proc whose processes ended
// or whose files cannot be read; what it says when the listing fails (the
// getdents64 of BackingGetdents64 is wrapped by its mangled name, --wrap in
// dcfs/BUILD.bazel, as bedrock's fusectl_test does); and how the refusal
// lists the programs.
#include "dcfs/mount_holders.h"

#include <sys/stat.h>
#include <sys/sysmacros.h>
#include <sys/types.h>

#include <cerrno>
#include <cstddef>
#include <cstdint>
#include <string>
#include <string_view>
#include <vector>

#include "absl/base/nullability.h"
#include "absl/status/status.h"
#include "absl/status/status_matchers.h"
#include "absl/status/statusor.h"
#include "absl/strings/str_cat.h"
#include "bedrock/backing_syscalls.h"
#include "bedrock/fd.h"
#include "bedrock/status.h"
#include "bedrock/syscalls.h"
#include "bedrock/testonly/assert_ok_and_assign.h"
#include "bedrock/testonly/files.h"
#include "bedrock/testonly/wrapper_calls.h"
#include "gmock/gmock.h"
#include "gtest/gtest.h"

namespace {

// How the next calls of BackingGetdents64 go: the first `skip` as they are,
// then one fails with EIO or answers a record no kernel writes, once.
enum class Getdents { kReal, kFails, kAnswersJunk };
struct GetdentsFault {
  Getdents kind = Getdents::kReal;
  int skip = 0;
};
GetdentsFault g_getdents;

// Whether this call is the one the fault takes.
bool TakenNow() {
  return g_getdents.kind != Getdents::kReal && g_getdents.skip-- <= 0;
}

}  // namespace

namespace dcfs {

// NOLINTBEGIN(misc-use-internal-linkage): the linker resolves these names, so
// they must be external
absl::StatusOr<ssize_t>
RealGetdents64(const FileDescriptor &, void *absl_nonnull, size_t) asm(
    "__real__ZN7bedrock17BackingGetdents64ERKNS_14FileDescriptorEPvm");
absl::StatusOr<ssize_t>
WrapGetdents64(const FileDescriptor &fd, void *absl_nonnull dirp, size_t count) asm(
    "__wrap__ZN7bedrock17BackingGetdents64ERKNS_14FileDescriptorEPvm");
absl::StatusOr<ssize_t> WrapGetdents64(const FileDescriptor &fd,
                                       void *absl_nonnull dirp, size_t count) {
  if (TakenNow()) {
    [[gnu::section("dcfs_wrappers"), gnu::used]] static constinit WrapperCalls
        calls asm(
            "__dcfs_wrapper_calls_"
            "_ZN7bedrock17BackingGetdents64ERKNS_14FileDescriptorEPvm"){
            WrapperScope::kScenario, ""};
    calls.Fired();
    Getdents kind = g_getdents.kind;
    g_getdents = GetdentsFault{};
    if (kind == Getdents::kFails) {
      return ErrnoToStatus(EIO, "getdents64 (failed by the test)");
    }
    // One byte: too few for the head of a record.
    *static_cast<char *>(dirp) = '\1';
    return 1;
  }
  return RealGetdents64(fd, dirp, count);
}
// NOLINTEND(misc-use-internal-linkage)

namespace {

using ::absl_testing::IsOk;
using ::absl_testing::StatusIs;
using ::testing::AllOf;
using ::testing::ElementsAre;
using ::testing::EndsWith;
using ::testing::HasSubstr;
using ::testing::Not;
using ::testing::StartsWith;

// The connection of the mount in the lines below: its device is 0:20, and
// 14 is 20 in hex.
constexpr uint32_t kConnection = 20;
constexpr uint32_t kConnectionInHex = 14;

// The device of a mapping is hex: "00:14" is minor 20, not 14.
TEST(MountHoldersTest, AMapsDeviceIsHexAndWhole) {
  constexpr char kLine[] =
      "7fc4f8614000-7fc4f8615000 rw-s 00000000 00:14 14      /held";
  EXPECT_TRUE(MapsLineIsOn(kLine, kConnection));
  EXPECT_FALSE(MapsLineIsOn(kLine, kConnectionInHex));
  EXPECT_FALSE(MapsLineIsOn(
      "7fc4f8614000-7fc4f8615000 rw-s 00000000 08:14 14      /held",
      kConnection));
  EXPECT_FALSE(
      MapsLineIsOn("00200000-00370000 r--p 00000000 00:02 16", kConnection));
  EXPECT_FALSE(
      MapsLineIsOn("7fc4f8615000-7fc4f8619000 r--p 00000000", kConnection));
  EXPECT_FALSE(MapsLineIsOn("", kConnection));
  EXPECT_FALSE(MapsLineIsOn("a b c zz:14 5 /x", kConnection));
  EXPECT_FALSE(MapsLineIsOn("a b c 00:zz 5 /x", kConnection));
  EXPECT_FALSE(MapsLineIsOn("a b c 0014 5 /x", kConnection));
  EXPECT_FALSE(MapsLineIsOn("a b c 00:14:1 5 /x", kConnection));
}

// mountinfo's is decimal, and whole too.
TEST(MountHoldersTest, AMountinfoDeviceIsDecimalAndWhole) {
  constexpr char kLine[] =
      "36 27 0:20 / /mnt rw,relatime - fuse.dcfs /src rw,user_id=0";
  EXPECT_TRUE(MountinfoLineIs(kLine, kConnection));
  EXPECT_FALSE(MountinfoLineIs(kLine, kConnectionInHex));
  EXPECT_FALSE(MountinfoLineIs(kLine, kConnection - 1));
  EXPECT_FALSE(
      MountinfoLineIs("36 27 8:20 / /mnt rw - ext4 /dev/sda rw", kConnection));
  EXPECT_FALSE(MountinfoLineIs("36 27", kConnection));
  EXPECT_FALSE(MountinfoLineIs("", kConnection));
}

constexpr pid_t kCat = 7;
constexpr pid_t kMapper = 9;
constexpr pid_t kShell = 11;
constexpr pid_t kUnshare = 12;
// The limit the test gives: the first two of four.
constexpr size_t kNamed = 2;

TEST(MountHoldersTest, TheRefusalNamesOneLineAProgramUpToALimit) {
  HolderSearch found;
  found.holders = {
      {.pid = kCat,
       .name = "cat",
       .holds = {Holding::kOpenFile, Holding::kWorkingDirectory}},
      {.pid = kMapper, .name = "x\ny\"z", .holds = {Holding::kMapping}},
      {.pid = kShell, .name = "sh", .holds = {Holding::kRootDirectory}},
      {.pid = kUnshare, .name = "unshare", .holds = {Holding::kMountNamespace}},
  };
  std::string text = DescribeMountHolders(found, kNamed);
  EXPECT_THAT(text, StartsWith(absl::StrCat(
                        "Programs that keep it, as /proc shows:\n  PID ", kCat,
                        " (cat): an open file, its working directory\n")));
  // The name is chosen by the program: escaped, on the one line.
  EXPECT_THAT(text, HasSubstr(absl::StrCat("\n  PID ", kMapper,
                                           " (x\\ny\\\"z): a mapping\n")));
  EXPECT_THAT(text, HasSubstr(absl::StrCat(
                        "\n  and ", found.holders.size() - kNamed, " more\n")));
  EXPECT_THAT(text, Not(HasSubstr(absl::StrCat("PID ", kShell))));
  EXPECT_THAT(text, Not(HasSubstr(absl::StrCat("PID ", kUnshare))));

  std::string all = DescribeMountHolders(found, found.holders.size());
  EXPECT_THAT(all, HasSubstr(absl::StrCat("\n  PID ", kShell,
                                          " (sh): its root directory\n")));
  EXPECT_THAT(all,
              HasSubstr(absl::StrCat("\n  PID ", kUnshare,
                                     " (unshare): its mount namespace\n")));
  EXPECT_THAT(all, Not(HasSubstr(" more")));
}

TEST(MountHoldersTest, ReadsThatFailedAreSaid) {
  constexpr size_t kUnread = 3;
  HolderSearch search;
  search.unread = kUnread;
  EXPECT_THAT(DescribeMountHolders(search, kMostHoldersNamed),
              HasSubstr(absl::StrCat("\nReads in /proc that failed: ", kUnread,
                                     "; a program may be missing.\n")));
}

TEST(MountHoldersTest, WhenNobodyIsFoundItSaysSoAndWhatItCannotSee) {
  std::string text = DescribeMountHolders(HolderSearch(), kMostHoldersNamed);
  EXPECT_THAT(text, StartsWith("No program that keeps it was found in /proc."));
  EXPECT_THAT(text, Not(HasSubstr("\n  PID")));
  EXPECT_THAT(text, HasSubstr("another PID namespace"));
  EXPECT_THAT(text, HasSubstr("bind mount or an open namespace file"));
  EXPECT_THAT(text, HasSubstr("in flight on a socket"));
  EXPECT_THAT(text, EndsWith("only one thread of a program has."));
  // A mapping is found, so it is not listed as unseen.
  EXPECT_THAT(text, Not(HasSubstr("mapping")));
}

// A directory of the shape of /proc, on a tmpfs of its own (its device has
// major 0, as a FUSE connection's does), with the processes below. A holder
// of the tmpfs is a holder of the connection whose number is its minor.
class MountHoldersSearchTest : public ::testing::Test {
 protected:
  void SetUp() override {
    ASSERT_OK_AND_ASSIGN(root_, syscalls::mkdtemp("/tmp/mount_holders_XXXXXX"));
    ASSERT_THAT(BackingMount("tmpfs", root_, "tmpfs", 0, nullptr), IsOk());
    mounted_ = true;
    ASSERT_OK_AND_ASSIGN(struct stat st, BackingFstatat(DirFd::kCwd, root_, 0));
    ASSERT_EQ(major(st.st_dev), 0U);
    connection_ = minor(st.st_dev);
    ASSERT_OK_AND_ASSIGN(other_root_,
                         syscalls::mkdtemp("/tmp/mount_holders_XXXXXX"));
    ASSERT_THAT(BackingMount("tmpfs", other_root_, "tmpfs", 0, nullptr),
                IsOk());
    other_mounted_ = true;
    ASSERT_OK_AND_ASSIGN(struct stat other,
                         BackingFstatat(DirFd::kCwd, other_root_, 0));
    other_connection_ = minor(other.st_dev);
    proc_ = absl::StrCat(root_, "/proc");
    ASSERT_THAT(MakeDirectory(proc_), IsOk());
    ASSERT_THAT(WriteStringToFile(absl::StrCat(proc_, "/uptime"), "1 1\n"),
                IsOk());
    // Not processes.
    ASSERT_THAT(MakeDirectory(absl::StrCat(proc_, "/sys")), IsOk());
  }

  void TearDown() override {
    g_getdents = GetdentsFault{};
    if (other_mounted_) EXPECT_THAT(BackingUmount2(other_root_, 0), IsOk());
    if (mounted_) EXPECT_THAT(BackingUmount2(root_, 0), IsOk());
  }

  std::string Dir(std::string_view relative) {
    std::string path = absl::StrCat(proc_, "/", relative);
    EXPECT_THAT(MakeDirectory(path), IsOk()) << path;
    return path;
  }
  void File(std::string_view relative, std::string_view text) {
    std::string path = absl::StrCat(proc_, "/", relative);
    EXPECT_THAT(WriteStringToFile(path, text), IsOk()) << path;
  }
  void Link(std::string_view relative, std::string_view target) {
    std::string path = absl::StrCat(proc_, "/", relative);
    EXPECT_THAT(BackingSymlinkat(target, DirFd::kCwd, path), IsOk()) << path;
  }

  // The maps and mountinfo lines of a program that holds the mount.
  std::string MapsLine() const {
    return absl::StrCat("7f00-7f10 rw-s 00000000 00:", absl::Hex(connection_),
                        " 14 /held\n");
  }
  std::string MountinfoLine() const {
    return absl::StrCat("36 27 0:", connection_, " / /mnt rw - fuse.dcfs x\n");
  }

  std::string root_;
  std::string proc_;
  uint32_t connection_ = 0;
  bool mounted_ = false;
  // A second mount, whose connection is the other one asked for.
  std::string other_root_;
  uint32_t other_connection_ = 0;
  bool other_mounted_ = false;
};

// Process numbers of the directory the tests below make.
constexpr pid_t kHoldsAll = 1000;
constexpr pid_t kEnded = 1001;
constexpr pid_t kUnreadable = 1002;
constexpr pid_t kDangling = 1003;
constexpr pid_t kLoop = 1004;
constexpr pid_t kNoName = 1005;

// Every kind of hold is found, with the two numbers asked for (a program that
// holds one of them holds the mount), and a program with no name file is "?".
// What ended (nothing of it to read, ENOENT) is no hold and no failed read; a
// descriptor that names nothing any more is no failure; what cannot be read
// for another reason is counted, once each.
TEST_F(MountHoldersSearchTest, FindsEachHoldAndCountsWhatCannotBeRead) {
  Dir(absl::StrCat(kHoldsAll));
  File(absl::StrCat(kHoldsAll, "/comm"), "holder\n");
  std::string held = absl::StrCat(root_, "/held");
  ASSERT_THAT(WriteStringToFile(held, "held"), IsOk());
  Dir(absl::StrCat(kHoldsAll, "/fd"));
  Link(absl::StrCat(kHoldsAll, "/fd/3"), held);
  Link(absl::StrCat(kHoldsAll, "/cwd"), root_);
  Link(absl::StrCat(kHoldsAll, "/root"), root_);
  File(absl::StrCat(kHoldsAll, "/maps"),
       "00-01 r--p 0 00:02 3 /x\n" + MapsLine());
  File(absl::StrCat(kHoldsAll, "/mountinfo"), MountinfoLine());

  // Ended: only what the kernel leaves of a name.
  Dir(absl::StrCat(kEnded));
  File(absl::StrCat(kEnded, "/comm"), "gone\n");

  // Each of its files fails otherwise than by the program's end.
  Dir(absl::StrCat(kUnreadable));
  File(absl::StrCat(kUnreadable, "/fd"), "not a directory");
  Dir(absl::StrCat(kUnreadable, "/maps"));
  Link(absl::StrCat(kUnreadable, "/cwd"),
       absl::StrCat(proc_, "/", kUnreadable, "/cwd"));
  Link(absl::StrCat(kUnreadable, "/root"), "/nonexistent");
  Dir(absl::StrCat(kUnreadable, "/mountinfo"));
  constexpr size_t kUnreadableReads = 4;

  // A descriptor whose file is gone.
  Dir(absl::StrCat(kDangling));
  Dir(absl::StrCat(kDangling, "/fd"));
  Link(absl::StrCat(kDangling, "/fd/4"), "/nonexistent");

  // A descriptor that cannot be followed.
  Dir(absl::StrCat(kLoop));
  Dir(absl::StrCat(kLoop, "/fd"));
  Link(absl::StrCat(kLoop, "/fd/5"), absl::StrCat(proc_, "/", kLoop, "/fd/5"));
  constexpr size_t kLoopReads = 1;

  Dir(absl::StrCat(kNoName));
  Link(absl::StrCat(kNoName, "/cwd"), root_);

  std::vector<uint32_t> asked = {connection_ + 1, connection_};
  ASSERT_OK_AND_ASSIGN(HolderSearch found, FindMountHolders(asked, proc_));
  EXPECT_EQ(found.unread, kUnreadableReads + kLoopReads);
  ASSERT_EQ(found.holders.size(), 2U);
  EXPECT_EQ(found.holders[0].pid, kHoldsAll);
  EXPECT_EQ(found.holders[0].name, "holder");
  EXPECT_THAT(found.holders[0].holds,
              ElementsAre(Holding::kOpenFile, Holding::kMapping,
                          Holding::kWorkingDirectory, Holding::kRootDirectory,
                          Holding::kMountNamespace));
  EXPECT_EQ(found.holders[1].pid, kNoName);
  EXPECT_EQ(found.holders[1].name, "?");
  EXPECT_THAT(found.holders[1].holds, ElementsAre(Holding::kWorkingDirectory));

  // What the user reads of it.
  EXPECT_THAT(
      NameMountHolders(asked, proc_),
      AllOf(HasSubstr(absl::StrCat("\n  PID ", kHoldsAll,
                                   " (holder): an open file, a mapping, its "
                                   "working directory, its root directory, "
                                   "its mount namespace\n")),
            HasSubstr(absl::StrCat("\n  PID ", kNoName,
                                   " (?): its working directory\n")),
            HasSubstr(absl::StrCat(
                "\nReads in /proc that failed: ", kUnreadableReads + kLoopReads,
                "; a program may be missing.\n"))));
}

// Nobody holds it: the programs are all found, none named.
TEST_F(MountHoldersSearchTest, ReportsNobodyWhenNobodyHoldsTheMount) {
  Dir(absl::StrCat(kEnded));
  uint32_t other = connection_ + 1;
  ASSERT_OK_AND_ASSIGN(HolderSearch found,
                       FindMountHolders(std::vector<uint32_t>{other}, proc_));
  EXPECT_THAT(found.holders, ::testing::IsEmpty());
  EXPECT_EQ(found.unread, 0U);
}

// A directory that cannot be listed, or a listing that fails, is no list of
// programs: the refusal says so, with the call's own failure, and goes on.
TEST_F(MountHoldersSearchTest, ASearchThatCannotListSaysSoAndWhy) {
  std::vector<uint32_t> asked = {connection_};
  std::string missing = absl::StrCat(root_, "/no-proc");
  EXPECT_THAT(FindMountHolders(asked, missing),
              StatusIs(absl::StatusCode::kNotFound));
  EXPECT_THAT(NameMountHolders(asked, missing),
              StartsWith("Which programs keep it could not be looked up: "));

  g_getdents = {.kind = Getdents::kFails};
  EXPECT_EQ(StatusToErrno(FindMountHolders(asked, proc_).status()), EIO);
  EXPECT_EQ(g_getdents.kind, Getdents::kReal) << "getdents64 was not called";
  g_getdents = {.kind = Getdents::kFails};
  EXPECT_THAT(NameMountHolders(asked, proc_),
              AllOf(StartsWith("Which programs keep it could not be looked "
                               "up: "),
                    HasSubstr("getdents64 (failed by the test)")));

  g_getdents = {.kind = Getdents::kAnswersJunk};
  EXPECT_THAT(FindMountHolders(asked, proc_).status().ToString(),
              HasSubstr("getdents64: a record of 0 bytes in the 1 left"));
  EXPECT_EQ(g_getdents.kind, Getdents::kReal) << "getdents64 was not called";
}

// A listing of one program's descriptors that fails half way through the
// search is one failed read: the program is searched by the rest.
TEST_F(MountHoldersSearchTest, AFailedListingOfOneProgramsFdsIsOneFailedRead) {
  Dir(absl::StrCat(kHoldsAll));
  Dir(absl::StrCat(kHoldsAll, "/fd"));
  Link(absl::StrCat(kHoldsAll, "/fd/3"), root_);
  Link(absl::StrCat(kHoldsAll, "/cwd"), root_);
  std::vector<uint32_t> asked = {connection_};
  // The calls: the listing of proc_ takes two (its entries, then the end);
  // the third is the listing of the program's fd directory.
  constexpr int kProcListingCalls = 2;
  g_getdents = {.kind = Getdents::kFails, .skip = kProcListingCalls};
  ASSERT_OK_AND_ASSIGN(HolderSearch found, FindMountHolders(asked, proc_));
  EXPECT_EQ(g_getdents.kind, Getdents::kReal) << "getdents64 was not called";
  EXPECT_EQ(found.unread, 1U);
  ASSERT_EQ(found.holders.size(), 1U);
  EXPECT_THAT(found.holders[0].holds, ElementsAre(Holding::kWorkingDirectory));
}

// Two connections are asked for, and the program holds the second by a
// descriptor, beside one that cannot be read: the hold is found whichever of
// the two a walk of the directory meets first, and a hold found is no
// missing program, so nothing is counted unread. (Created in the two orders;
// a directory lists in an order of its own.)
TEST_F(MountHoldersSearchTest,
       ADescriptorOfTheSecondConnectionIsFoundBesideOneThatFails) {
  std::string held = absl::StrCat(other_root_, "/held");
  ASSERT_THAT(WriteStringToFile(held, "held"), IsOk());
  constexpr pid_t kFoundFirst = 1100;
  constexpr pid_t kFailsFirst = 1101;
  Dir(absl::StrCat(kFoundFirst));
  Dir(absl::StrCat(kFoundFirst, "/fd"));
  Link(absl::StrCat(kFoundFirst, "/fd/3"), held);
  Link(absl::StrCat(kFoundFirst, "/fd/4"),
       absl::StrCat(proc_, "/", kFoundFirst, "/fd/4"));
  Dir(absl::StrCat(kFailsFirst));
  Dir(absl::StrCat(kFailsFirst, "/fd"));
  Link(absl::StrCat(kFailsFirst, "/fd/3"),
       absl::StrCat(proc_, "/", kFailsFirst, "/fd/3"));
  Link(absl::StrCat(kFailsFirst, "/fd/4"), held);

  std::vector<uint32_t> asked = {connection_, other_connection_};
  ASSERT_OK_AND_ASSIGN(HolderSearch found, FindMountHolders(asked, proc_));
  EXPECT_EQ(found.unread, 0U);
  ASSERT_EQ(found.holders.size(), 2U);
  EXPECT_EQ(found.holders[0].pid, kFoundFirst);
  EXPECT_THAT(found.holders[0].holds, ElementsAre(Holding::kOpenFile));
  EXPECT_EQ(found.holders[1].pid, kFailsFirst);
  EXPECT_THAT(found.holders[1].holds, ElementsAre(Holding::kOpenFile));
}

// A descriptor that cannot be read, and none that is on the connection, is
// one failed read of the program (the first failure is the one it has).
TEST_F(MountHoldersSearchTest, AFailedDescriptorWithNoHoldIsOneFailedRead) {
  constexpr pid_t kFails = 1102;
  Dir(absl::StrCat(kFails));
  Dir(absl::StrCat(kFails, "/fd"));
  Link(absl::StrCat(kFails, "/fd/3"), root_);  // on the first connection
  Link(absl::StrCat(kFails, "/fd/4"),
       absl::StrCat(proc_, "/", kFails, "/fd/4"));
  Link(absl::StrCat(kFails, "/fd/5"),
       absl::StrCat(proc_, "/", kFails, "/fd/5"));
  std::vector<uint32_t> asked = {other_connection_};
  ASSERT_OK_AND_ASSIGN(HolderSearch found, FindMountHolders(asked, proc_));
  EXPECT_EQ(found.unread, 1U);
  EXPECT_THAT(found.holders, ::testing::IsEmpty());
}

}  // namespace
}  // namespace dcfs
