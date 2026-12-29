// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
#include "dcfs/mounts_below.h"

#include <fcntl.h>

#include <cerrno>
#include <cstdint>
#include <cstdlib>
#include <cstring>
#include <functional>
#include <optional>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

#include "absl/status/status.h"
#include "absl/status/status_macros.h"
#include "absl/status/status_matchers.h"
#include "absl/status/statusor.h"
#include "absl/strings/str_cat.h"
#include "bedrock/backing_syscalls.h"
#include "bedrock/fd.h"
#include "bedrock/status.h"
#include "bedrock/syscalls.h"
#include "bedrock/syscalls_environment.h"
#include "bedrock/testonly/assert_ok_and_assign.h"
#include "gmock/gmock.h"
#include "gtest/gtest.h"

namespace dcfs {
namespace {

using ::absl_testing::IsOk;
using ::absl_testing::IsOkAndHolds;
using ::absl_testing::StatusIs;
using ::testing::ElementsAre;
using ::testing::HasSubstr;
using ::testing::IsEmpty;
using ::testing::Optional;

class MountsBelowTest : public ::testing::Test {
 protected:
  void SetUp() override {
    std::optional<std::string> tmpdir = syscalls::getenv("TEST_TMPDIR");
    if (!tmpdir.has_value()) FAIL() << "TEST_TMPDIR is not set";
    std::string templ = absl::StrCat(*tmpdir, "/mounts_below_XXXXXX");
    ASSERT_OK_AND_ASSIGN(source_, syscalls::mkdtemp(templ));
    ASSERT_THAT(BackingMkdirat(DirFd::kCwd, Path("plain"), 0755), IsOk());
    ASSERT_THAT(BackingMkdirat(DirFd::kCwd, Path("mnt"), 0755), IsOk());
  }

  void TearDown() override {
    if (mounted_) {
      BackingUmount2(Path("mnt"), MNT_DETACH).IgnoreError();
    }
  }

  std::string Path(std::string_view rel) const {
    return absl::StrCat(source_, "/", rel);
  }

  std::string source_;
  bool mounted_ = false;
};

// --- UnescapeMountinfoPath ----------------------------------------------

TEST(UnescapeMountinfoPathTest, OctalEscapesAreDecoded) {
  EXPECT_EQ(UnescapeMountinfoPath("/src/with\\040space"), "/src/with space");
  EXPECT_EQ(UnescapeMountinfoPath("/src/tab\\011in"), "/src/tab\tin");
  EXPECT_EQ(UnescapeMountinfoPath("/src/new\\012line"), "/src/new\nline");
  EXPECT_EQ(UnescapeMountinfoPath("/src/back\\134slash"), "/src/back\\slash");
}

// A backslash that does not start a three-digit octal escape is a plain
// character, wherever the field ends.
TEST(UnescapeMountinfoPathTest, ABackslashThatIsNotAnEscapeIsKept) {
  EXPECT_EQ(UnescapeMountinfoPath("/src/a\\08x"), "/src/a\\08x");
  EXPECT_EQ(UnescapeMountinfoPath("/src/b\\04"), "/src/b\\04");
  EXPECT_EQ(UnescapeMountinfoPath("/src/c\\"), "/src/c\\");
  EXPECT_EQ(UnescapeMountinfoPath("/src/d\\0409"), "/src/d 9");
}

TEST(UnescapeMountinfoPathTest, EveryEscapeInAFieldIsDecoded) {
  EXPECT_EQ(UnescapeMountinfoPath("/my\\040src/m\\040n"), "/my src/m n");
}

// --- ForcedReadOnly (step 11.5) ----------------------------------------------

constexpr std::string_view kMountinfo =
    "22 1 8:1 / / rw,relatime shared:1 - ext4 /dev/vda rw\n"
    "30 22 253:0 / /src rw,relatime shared:5 - btrfs /dev/mapper/b "
    "ro,space_cache=v2\n"
    "31 22 253:1 / /ro rw,relatime - ext4 /dev/vdc rw,errors=remount-ro\n"
    "32 22 253:2 / /both ro,relatime - xfs /dev/vdd ro,attr2\n"
    "33 22 253:3 / /mntro ro,relatime - ext4 /dev/vde rw\n"
    "34 22 0:5 / /broken rw\n"
    "35 22 253:4 / /emerg rw,relatime - ext4 /dev/vdf "
    "rw,errors=remount-ro,emergency_ro\n"
    "36 22 0:44 / /nameless rw,relatime - overlay  ro,lowerdir=/base\n";

TEST(ForcedReadOnlyInTest, AReadOnlySuperblockUnderAReadWriteMountIsForced) {
  EXPECT_TRUE(ForcedReadOnlyIn(kMountinfo, 30));
  EXPECT_TRUE(ForcedReadOnlyIn(kMountinfo, 35));  // ext4's emergency_ro.
  EXPECT_TRUE(ForcedReadOnlyIn(kMountinfo, 36));  // Mounted from "".
}

TEST(ForcedReadOnlyInTest, AnythingElseIsNot) {
  EXPECT_FALSE(ForcedReadOnlyIn(kMountinfo, 22));  // Read-write.
  EXPECT_FALSE(ForcedReadOnlyIn(kMountinfo, 31));  // "ro" only in a name.
  EXPECT_FALSE(ForcedReadOnlyIn(kMountinfo, 32));  // Mounted read-only.
  EXPECT_FALSE(ForcedReadOnlyIn(kMountinfo, 33));  // A read-only bind.
  EXPECT_FALSE(ForcedReadOnlyIn(kMountinfo, 34));  // No "-" separator.
  EXPECT_FALSE(ForcedReadOnlyIn(kMountinfo, 99));  // Not listed.
}

TEST(MountedDeviceInTest, IsTheSourceOfAMountOfTheNumber) {
  constexpr std::string_view kTable =
      "30 1 8:1 / / rw shared:1 - ext4 /dev/root rw\n"
      "31 30 8:17 /a /mnt/a rw - xfs /dev/my\\040disk rw,attr2\n"
      "32 30 8:17 / /mnt/b rw master:2 - xfs /dev/other rw,attr2\n"
      "33 30 8:2 / /cut rw -\n"
      "34 8:3\n";
  EXPECT_THAT(MountedDeviceIn(kTable, "8:1"),
              Optional(MountedDevice{.fstype = "ext4", .device = "/dev/root"}));
  EXPECT_THAT(
      MountedDeviceIn(kTable, "8:17"),
      Optional(MountedDevice{.fstype = "xfs", .device = "/dev/my disk"}));
  for (std::string_view absent : {"8:2", "8:3", "8:18", ""}) {
    EXPECT_EQ(MountedDeviceIn(kTable, absent), std::nullopt) << absent;
  }
}

TEST(SuperblockOptionsInTest, AreTheLastFieldOfTheMountsLine) {
  EXPECT_THAT(SuperblockOptionsIn(kMountinfo, 30),
              IsOkAndHolds("ro,space_cache=v2"));
  EXPECT_THAT(SuperblockOptionsIn(kMountinfo, 33), IsOkAndHolds("rw"));
}

TEST(SuperblockOptionsInTest, AMountThatIsNotListedIsAnError) {
  for (uint64_t mount_id :
       {UINT64_C(34), UINT64_C(99)}) {  // No "-" separator, and no line.
    EXPECT_THAT(SuperblockOptionsIn(kMountinfo, mount_id),
                StatusIs(absl::StatusCode::kFailedPrecondition));
  }
}

// A tmpfs whose superblock is remounted read-only under a read-write bind
// of it: what an error-forced read-only filesystem looks like.
TEST_F(MountsBelowTest, ForcedReadOnlyReadsTheMountOfADescriptor) {
  ASSERT_THAT(BackingMount("tmpfs", Path("mnt"), "tmpfs", 0, nullptr), IsOk());
  mounted_ = true;
  ASSERT_THAT(BackingMount(Path("mnt").c_str(), Path("plain"), nullptr, MS_BIND,
                           nullptr),
              IsOk());
  ASSERT_OK_AND_ASSIGN(
      FileDescriptor fd,
      BackingOpenat(DirFd::kCwd, Path("plain"), O_RDONLY | O_DIRECTORY));
  HeldSourceMount held(std::move(fd));
  EXPECT_THAT(ForcedReadOnly(held), IsOkAndHolds(false));
  ASSERT_THAT(BackingMount("tmpfs", Path("mnt"), "tmpfs",
                           MS_REMOUNT | MS_RDONLY, nullptr),
              IsOk());
  absl::StatusOr<bool> forced = ForcedReadOnly(held);
  EXPECT_THAT(BackingUmount2(Path("plain"), MNT_DETACH), IsOk());
  EXPECT_THAT(forced, IsOkAndHolds(true));
}

TEST_F(MountsBelowTest, SuperblockOptionsAreThoseOfTheDescriptorsMount) {
  ASSERT_THAT(BackingMount("tmpfs", Path("mnt"), "tmpfs", 0, "size=64k"),
              IsOk());
  mounted_ = true;
  ASSERT_OK_AND_ASSIGN(
      FileDescriptor fd,
      BackingOpenat(DirFd::kCwd, Path("mnt"), O_RDONLY | O_DIRECTORY));
  EXPECT_THAT(SuperblockOptions(HeldSourceMount(std::move(fd))),
              IsOkAndHolds(HasSubstr("size=64k")));
}

// The kernel takes "" as a mount's source, and writes the empty field.
TEST_F(MountsBelowTest, SuperblockOptionsOfAMountFromAnEmptySource) {
  ASSERT_THAT(BackingMount("", Path("mnt"), "tmpfs", 0, "size=64k"), IsOk());
  mounted_ = true;
  ASSERT_OK_AND_ASSIGN(
      FileDescriptor fd,
      BackingOpenat(DirFd::kCwd, Path("mnt"), O_RDONLY | O_DIRECTORY));
  EXPECT_THAT(SuperblockOptions(HeldSourceMount(std::move(fd))),
              IsOkAndHolds(HasSubstr("size=64k")));
}

TEST_F(MountsBelowTest, SuperblockOptionsThatCannotBeReadAreAnError) {
  EXPECT_EQ(StatusToErrno(
                SuperblockOptions(HeldSourceMount(FileDescriptor())).status()),
            EBADF);
  ASSERT_OK_AND_ASSIGN(
      FileDescriptor fd,
      BackingOpenat(DirFd::kCwd, Path("mnt"), O_RDONLY | O_DIRECTORY));
  HeldSourceMount held(std::move(fd));
  ASSERT_THAT(BackingMount("tmpfs", "/proc", "tmpfs", 0, nullptr), IsOk());
  absl::Status without_proc = SuperblockOptions(held).status();
  EXPECT_THAT(BackingUmount2("/proc", MNT_DETACH), IsOk());
  EXPECT_EQ(StatusToErrno(without_proc), ENOENT) << without_proc;
}

// SourceMountId: two descriptors of one mount give one id; a mount made
// over the same directory, another instance, gives another (the start
// tells a remounted backing by it: StartRun).
TEST_F(MountsBelowTest, SourceMountIdTellsOneMountFromAnother) {
  auto id_of = [&](std::string_view rel) -> absl::StatusOr<uint64_t> {
    ASSIGN_OR_RETURN(FileDescriptor fd, BackingOpenat(DirFd::kCwd, Path(rel),
                                                      O_RDONLY | O_DIRECTORY));
    return SourceMountId(HeldSourceMount(std::move(fd)));
  };
  ASSERT_OK_AND_ASSIGN(uint64_t plain, id_of("plain"));
  EXPECT_THAT(id_of("mnt"), IsOkAndHolds(plain));
  ASSERT_THAT(BackingMount("tmpfs", Path("mnt"), "tmpfs", 0, nullptr), IsOk());
  mounted_ = true;
  ASSERT_OK_AND_ASSIGN(uint64_t first, id_of("mnt"));
  EXPECT_NE(first, plain);
  ASSERT_THAT(BackingUmount2(Path("mnt"), 0), IsOk());
  ASSERT_THAT(BackingMount("tmpfs", Path("mnt"), "tmpfs", 0, nullptr), IsOk());
  EXPECT_THAT(id_of("mnt"), IsOkAndHolds(testing::AllOf(testing::Ne(first),
                                                        testing::Ne(plain))));
}

// --- StackDepthIn (F169) -----------------------------------------------------

// Mount 22 is an ext4 root; 40 an overlayfs over two of its directories; 41
// an overlayfs over 40's merged directory; 50 a FUSE filesystem; 60 an
// ecryptfs over 40.
constexpr std::string_view kStackMountinfo =
    "22 1 8:1 / / rw,relatime shared:1 - ext4 /dev/vda rw\n"
    "40 22 0:40 / /one rw,relatime - overlay overlay "
    "rw,lowerdir=/base,upperdir=/one_upper,workdir=/one_work\n"
    "41 22 0:41 / /two rw,relatime - overlay overlay "
    "rw,lowerdir=/one,upperdir=/two_upper,workdir=/two_work\n"
    "50 22 0:50 / /fuse rw,nosuid,nodev - fuse.sshfs host:/ "
    "rw,user_id=0,group_id=0\n"
    "60 22 0:60 / /secret rw,relatime - ecryptfs /one/secret "
    "rw,ecryptfs_sig=0\n"
    "70 22 0:70 / /broken rw\n";

// The mount ids in kStackMountinfo, and 80 for the overlayfs a test adds.
constexpr uint64_t kRootMount = 22;
constexpr uint64_t kOverlayOne = 40;
constexpr uint64_t kOverlayTwo = 41;
constexpr uint64_t kFuseMount = 50;
constexpr uint64_t kEcryptfs = 60;
constexpr uint64_t kMalformed = 70;
constexpr uint64_t kTestOverlay = 80;
constexpr uint64_t kNotListed = 99;

// A resolver over `mounts` (an absolute path's mount id) that records each
// path it was asked for in `asked`; any other path is ENOENT.
class FakeMounts {
 public:
  explicit FakeMounts(std::vector<std::pair<std::string, uint64_t>> mounts)
      : mounts_(std::move(mounts)) {}

  absl::StatusOr<uint64_t> operator()(const std::string &path) {
    asked_.push_back(path);
    for (const auto &[mount_path, id] : mounts_) {
      if (mount_path == path) return id;
    }
    return absl::NotFoundError(path);
  }

  const std::vector<std::string> &asked() const { return asked_; }

 private:
  std::vector<std::pair<std::string, uint64_t>> mounts_;
  std::vector<std::string> asked_;
};

StackDepth Exact(int depth) { return {.at_least = depth, .exact = true}; }
StackDepth AtLeast(int depth) { return {.at_least = depth, .exact = false}; }

FakeMounts StackMounts() {
  return FakeMounts({{"/base", kRootMount},
                     {"/one_upper", kRootMount},
                     {"/one", kOverlayOne},
                     {"/two_upper", kRootMount},
                     {"/one/secret", kOverlayOne}});
}

TEST(StackDepthInTest, AnOrdinaryFilesystemIsAtDepthZero) {
  FakeMounts mounts = StackMounts();
  EXPECT_EQ(StackDepthIn(kStackMountinfo, kRootMount, std::ref(mounts)),
            Exact(0));
  EXPECT_THAT(mounts.asked(), IsEmpty());
}

TEST(StackDepthInTest, AnOverlayIsOneAboveItsDeepestLayer) {
  FakeMounts mounts = StackMounts();
  EXPECT_EQ(StackDepthIn(kStackMountinfo, kOverlayOne, std::ref(mounts)),
            Exact(1));
  EXPECT_THAT(mounts.asked(), ElementsAre("/base", "/one_upper"));
}

TEST(StackDepthInTest, AnOverlayFromAnEmptySourceIsOneAboveItsLayer) {
  FakeMounts mounts = StackMounts();
  EXPECT_EQ(StackDepthIn(absl::StrCat(kStackMountinfo,
                                      "80 22 0:80 / /nameless rw - overlay  "
                                      "rw,lowerdir=/base\n"),
                         kTestOverlay, std::ref(mounts)),
            Exact(1));
}

// A shared mount's line has fields between its options and the "-".
TEST(StackDepthInTest, AnOverlayOnASharedMountIsRecognized) {
  std::string mountinfo =
      absl::StrCat(kStackMountinfo,
                   "80 22 0:80 / /o rw shared:7 master:1 - overlay overlay "
                   "rw,lowerdir=/base,upperdir=/one_upper,workdir=/one_work\n");
  FakeMounts mounts = StackMounts();
  EXPECT_EQ(StackDepthIn(mountinfo, kTestOverlay, std::ref(mounts)), Exact(1));
}

// A relative layer was resolved in the directory of whoever mounted it, which
// nothing here knows: what the same path names from here is another object.
TEST(StackDepthInTest, ARelativeLayerIsNotLookedUp) {
  std::string mountinfo =
      absl::StrCat(kStackMountinfo,
                   "80 22 0:80 / /o rw - overlay overlay "
                   "rw,lowerdir=base,upperdir=/one_upper,workdir=/one_work\n");
  FakeMounts mounts({{"base", kRootMount}, {"/one_upper", kRootMount}});
  EXPECT_EQ(StackDepthIn(mountinfo, kTestOverlay, std::ref(mounts)),
            AtLeast(1));
  EXPECT_THAT(mounts.asked(), ElementsAre("/one_upper"));
}

TEST(StackDepthInTest, AnOverlayOverAnOverlayIsAtDepthTwo) {
  FakeMounts mounts = StackMounts();
  EXPECT_EQ(StackDepthIn(kStackMountinfo, kOverlayTwo, std::ref(mounts)),
            Exact(2));
}

// An overlayfs whose layers are all on overlayfs 41: its depth is 3, and 41's
// own layers (and 40's under them) are followed once, not once per layer.
TEST(StackDepthInTest, AMountThatIsALayerOfManyIsFollowedOnce) {
  std::string mountinfo = absl::StrCat(
      kStackMountinfo,
      "80 22 0:80 / /o rw - overlay overlay rw,lowerdir=/two/a:/two/b:/two/c,"
      "upperdir=/two/u,workdir=/two/w\n");
  FakeMounts mounts({{"/two/a", kOverlayTwo},
                     {"/two/b", kOverlayTwo},
                     {"/two/c", kOverlayTwo},
                     {"/two/u", kOverlayTwo},
                     {"/one", kOverlayOne},
                     {"/two_upper", kRootMount},
                     {"/base", kRootMount},
                     {"/one_upper", kRootMount}});
  EXPECT_EQ(StackDepthIn(mountinfo, kTestOverlay, std::ref(mounts)), Exact(3));
  EXPECT_THAT(mounts.asked(),
              ElementsAre("/two/a", "/one", "/base", "/one_upper", "/two_upper",
                          "/two/b", "/two/c", "/two/u"));
}

TEST(StackDepthInTest, AnEcryptfsIsOneAboveItsLowerDirectory) {
  FakeMounts mounts = StackMounts();
  EXPECT_EQ(StackDepthIn(kStackMountinfo, kEcryptfs, std::ref(mounts)),
            Exact(2));
  EXPECT_THAT(mounts.asked(),
              ElementsAre("/one/secret", "/base", "/one_upper"));
}

TEST(StackDepthInTest, AFuseFilesystemsDepthIsUnknown) {
  for (std::string_view fstype :
       {"fuse", "fuseblk", "fuse.sshfs", "virtiofs"}) {
    SCOPED_TRACE(fstype);
    std::string mountinfo =
        absl::StrCat("50 22 0:50 / /f rw - ", fstype, " src rw\n");
    FakeMounts mounts({});
    EXPECT_EQ(StackDepthIn(mountinfo, kFuseMount, std::ref(mounts)),
              AtLeast(0));
  }
  // A name that only starts like one is an ordinary filesystem.
  FakeMounts mounts({});
  EXPECT_EQ(StackDepthIn("50 22 0:50 / /f rw - fusectl src rw\n", kFuseMount,
                         std::ref(mounts)),
            Exact(0));
}

TEST(StackDepthInTest, AnOverlayOverFuseIsAtLeastOne) {
  std::string mountinfo = absl::StrCat(
      kStackMountinfo,
      "80 22 0:80 / /o rw - overlay overlay rw,lowerdir=/fuse,upperdir=/u,"
      "workdir=/w\n");
  FakeMounts mounts({{"/fuse", kFuseMount}, {"/u", kRootMount}});
  EXPECT_EQ(StackDepthIn(mountinfo, kTestOverlay, std::ref(mounts)),
            AtLeast(1));
}

TEST(StackDepthInTest, AnUnknownLayerStillCountsTheKnownOnes) {
  std::string mountinfo = absl::StrCat(
      kStackMountinfo,
      "80 22 0:80 / /o rw - overlay overlay rw,lowerdir=/fuse:/one,"
      "upperdir=/u,workdir=/w\n");
  FakeMounts with_fuse({{"/fuse", kFuseMount},
                        {"/one", kOverlayOne},
                        {"/u", kRootMount},
                        {"/base", kRootMount},
                        {"/one_upper", kRootMount}});
  EXPECT_EQ(StackDepthIn(mountinfo, kTestOverlay, std::ref(with_fuse)),
            AtLeast(2));
}

// An upperdir with a backslash names one directory if its mounter wrote it, and
// another if the kernel did, for one given as a descriptor: neither is asked
// for.
TEST(StackDepthInTest, AnUpperdirWithABackslashIsUnknown) {
  std::string mountinfo =
      absl::StrCat(kStackMountinfo,
                   "80 22 0:80 / /o rw - overlay overlay "
                   "rw,lowerdir=/l,upperdir=/a\\134b,workdir=/w\n");
  FakeMounts mounts(
      {{"/l", kRootMount}, {"/ab", kOverlayOne}, {"/a\\b", kOverlayOne}});
  EXPECT_EQ(StackDepthIn(mountinfo, kTestOverlay, std::ref(mounts)),
            AtLeast(1));
}

TEST(StackDepthInTest, LowerLayersSplitAtUnescapedColons) {
  // The mounter's lowerdir "/a\:b:/c\\d::/e" (a colon and a backslash in
  // names, escaped for overlayfs; "::" before a data layer), with
  // seq_escape's octal for the backslashes and a comma in "/f,g".
  std::string mountinfo =
      absl::StrCat(kStackMountinfo,
                   "80 22 0:80 / /o rw - overlay overlay "
                   "rw,lowerdir=/a\\134:b:/c\\134\\134d::/e,upperdir=/f\\054g,"
                   "workdir=/w,redirect_dir=on\n");
  FakeMounts mounts({{"/a:b", kRootMount},
                     {"/c\\d", kRootMount},
                     {"/e", kRootMount},
                     {"/f,g", kRootMount}});
  EXPECT_EQ(StackDepthIn(mountinfo, kTestOverlay, std::ref(mounts)), Exact(1));
  EXPECT_THAT(mounts.asked(), ElementsAre("/a:b", "/c\\d", "/e", "/f,g"));
}

TEST(StackDepthInTest, LayersAddedOneByOneAreTakenAsTheyAre) {
  // lowerdir+ and datadir+ keep a backslash (ovl_mount_dir_noesc).
  std::string mountinfo =
      "80 22 0:80 / /o rw - overlay overlay "
      "rw,lowerdir+=/one,lowerdir+=/x\\134:y,datadir+=/z\n";
  FakeMounts mounts({{"/one", kOverlayOne},
                     {"/x\\:y", kRootMount},
                     {"/z", kRootMount},
                     {"/base", kRootMount},
                     {"/one_upper", kRootMount}});
  EXPECT_EQ(StackDepthIn(absl::StrCat(kStackMountinfo, mountinfo), kTestOverlay,
                         std::ref(mounts)),
            Exact(2));
  EXPECT_THAT(mounts.asked(),
              ElementsAre("/one", "/base", "/one_upper", "/x\\:y", "/z"));
}

TEST(StackDepthInTest, ALayerThatCannotBeFollowedIsUnknown) {
  // Relative (resolved from the mounter's working directory), not found
  // here, and hidden by the overlayfs itself, mounted over its own lower
  // directory.
  for (std::string_view lower : {"base", "/gone", "/self"}) {
    SCOPED_TRACE(lower);
    std::string mountinfo = absl::StrCat(
        "22 1 8:1 / / rw - ext4 /dev/vda rw\n",
        "80 22 0:80 / /self rw - overlay overlay rw,lowerdir=", lower,
        ",upperdir=/u,workdir=/w\n");
    FakeMounts mounts({{"/self", kTestOverlay}, {"/u", kRootMount}});
    EXPECT_EQ(StackDepthIn(mountinfo, kTestOverlay, std::ref(mounts)),
              AtLeast(1));
  }
}

TEST(StackDepthInTest, AMountNotListedOrMalformedIsUnknown) {
  FakeMounts mounts({});
  EXPECT_EQ(StackDepthIn(kStackMountinfo, kNotListed, std::ref(mounts)),
            AtLeast(0));
  EXPECT_EQ(StackDepthIn(kStackMountinfo, kMalformed, std::ref(mounts)),
            AtLeast(0));
}

// The kernel's own answers: a tmpfs (depth 0), an overlayfs over two of its
// directories (1), and an overlayfs over that one (2), each read from the
// mount a descriptor is on.
TEST_F(MountsBelowTest, BackingStackDepthFollowsRealOverlays) {
  ASSERT_THAT(BackingMount("tmpfs", Path("mnt"), "tmpfs", 0, nullptr), IsOk());
  mounted_ = true;
  for (std::string_view dir : {"base", "one", "one_upper", "one_work", "two",
                               "two_upper", "two_work"}) {
    ASSERT_THAT(
        BackingMkdirat(DirFd::kCwd, Path(absl::StrCat("mnt/", dir)), 0755),
        IsOk());
  }
  auto overlay = [&](std::string_view name, std::string_view lower) {
    std::string options =
        absl::StrCat("lowerdir=", Path(absl::StrCat("mnt/", lower)),
                     ",upperdir=", Path(absl::StrCat("mnt/", name, "_upper")),
                     ",workdir=", Path(absl::StrCat("mnt/", name, "_work")));
    return BackingMount("overlay", Path(absl::StrCat("mnt/", name)), "overlay",
                        0, options.c_str());
  };
  auto depth_at = [&](std::string_view rel) -> absl::StatusOr<StackDepth> {
    ASSIGN_OR_RETURN(FileDescriptor fd, BackingOpenat(DirFd::kCwd, Path(rel),
                                                      O_RDONLY | O_DIRECTORY));
    return BackingStackDepth(HeldSourceMount(std::move(fd)));
  };
  EXPECT_THAT(depth_at("mnt/base"), IsOkAndHolds(Exact(0)));
  ASSERT_THAT(overlay("one", "base"), IsOk());
  EXPECT_THAT(depth_at("mnt/one"), IsOkAndHolds(Exact(1)));
  ASSERT_THAT(overlay("two", "one"), IsOk());
  EXPECT_THAT(depth_at("mnt/two"), IsOkAndHolds(Exact(2)));
  EXPECT_THAT(BackingUmount2(Path("mnt/two"), MNT_DETACH), IsOk());
  EXPECT_THAT(BackingUmount2(Path("mnt/one"), MNT_DETACH), IsOk());
}

// An overlayfs whose layers were on a tmpfs since detached: its mount options
// still name them, but the paths no longer reach them.
TEST_F(MountsBelowTest, BackingStackDepthOfLayersGoneFromView) {
  ASSERT_THAT(BackingMount("tmpfs", Path("mnt"), "tmpfs", 0, nullptr), IsOk());
  mounted_ = true;
  for (std::string_view dir : {"base", "upper", "work"}) {
    ASSERT_THAT(
        BackingMkdirat(DirFd::kCwd, Path(absl::StrCat("mnt/", dir)), 0755),
        IsOk());
  }
  std::string options = absl::StrCat("lowerdir=", Path("mnt/base"),
                                     ",upperdir=", Path("mnt/upper"),
                                     ",workdir=", Path("mnt/work"));
  ASSERT_THAT(
      BackingMount("overlay", Path("plain"), "overlay", 0, options.c_str()),
      IsOk());
  ASSERT_THAT(BackingUmount2(Path("mnt"), MNT_DETACH), IsOk());
  mounted_ = false;
  ASSERT_OK_AND_ASSIGN(
      FileDescriptor fd,
      BackingOpenat(DirFd::kCwd, Path("plain"), O_RDONLY | O_DIRECTORY));
  EXPECT_THAT(BackingStackDepth(HeldSourceMount(std::move(fd))),
              IsOkAndHolds(AtLeast(1)));
  EXPECT_THAT(BackingUmount2(Path("plain"), MNT_DETACH), IsOk());
}

}  // namespace
}  // namespace dcfs
