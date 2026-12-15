// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
#include "dcfs/mounts_below.h"

#include <fcntl.h>

#include <cerrno>
#include <cstdint>
#include <cstdlib>
#include <cstring>
#include <functional>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

#include "absl/status/status.h"
#include "absl/status/status_macros.h"
#include "absl/status/status_matchers.h"
#include "absl/status/statusor.h"
#include "absl/strings/str_cat.h"
#include "dcfs/backing_syscalls.h"
#include "dcfs/fd.h"
#include "dcfs/syscalls.h"
#include "dcfs/testonly/assert_ok_and_assign.h"
#include "gmock/gmock.h"
#include "gtest/gtest.h"

namespace dcfs {
namespace {

using ::absl_testing::IsOk;
using ::absl_testing::IsOkAndHolds;
using ::testing::ElementsAre;
using ::testing::IsEmpty;
using ::testing::UnorderedElementsAre;

class MountsBelowTest : public ::testing::Test {
 protected:
  void SetUp() override {
    const char *tmpdir = std::getenv("TEST_TMPDIR");
    ASSERT_NE(tmpdir, nullptr);
    std::string templ = absl::StrCat(tmpdir, "/mounts_below_XXXXXX");
    ASSERT_OK_AND_ASSIGN(source_, syscalls::mkdtemp(templ));
    ASSERT_THAT(backing::Mkdirat(DirFd::Cwd(), Path("plain"), 0755), IsOk());
    ASSERT_THAT(backing::Mkdirat(DirFd::Cwd(), Path("mnt"), 0755), IsOk());
  }

  void TearDown() override {
    if (mounted_) {
      backing::Umount2(Path("mnt"), MNT_DETACH).IgnoreError();
    }
  }

  std::string Path(std::string_view rel) const {
    return absl::StrCat(source_, "/", rel);
  }

  std::string source_;
  bool mounted_ = false;
};

TEST_F(MountsBelowTest, NothingBelowAPlainDirectory) {
  EXPECT_THAT(MountsBelow(source_), IsOkAndHolds(IsEmpty()));
}

TEST_F(MountsBelowTest, ReportsATmpfsMountedBelowTheSource) {
  ASSERT_THAT(backing::Mount("tmpfs", Path("mnt"), "tmpfs", 0, nullptr),
              IsOk());
  mounted_ = true;
  EXPECT_THAT(MountsBelow(source_),
              IsOkAndHolds(UnorderedElementsAre(Path("mnt"))));
}

// A mount ON the source itself (root_fs === --source, e.g. dcfs pointed
// directly at a filesystem's mount point, or a bind mount of the source
// onto itself) is not "below" it -- amendment 12's startup check must not
// refuse this configuration.
TEST_F(MountsBelowTest, AMountOnTheSourceItselfIsNotReported) {
  ASSERT_THAT(
      backing::Mount(source_.c_str(), source_, nullptr, MS_BIND, nullptr),
      IsOk());
  auto result = MountsBelow(source_);
  EXPECT_THAT(backing::Umount2(source_, MNT_DETACH), IsOk());
  EXPECT_THAT(result, IsOkAndHolds(IsEmpty()));
}

// --- The parser, on canned /proc/self/mountinfo text ---------------------

// A mountinfo line with the five leading fields the parser reads, `point` as
// field 5 (already escaped by the caller), some optional fields and the
// separator.
std::string Line(std::string_view point,
                 std::string_view optional = "shared:1") {
  return absl::StrCat("36 35 98:0 / ", point, " rw,noatime ", optional,
                      " - ext4 /dev/root rw\n");
}

TEST(MountPointsBelowTest, OnlyMountsStrictlyBelowTheSource) {
  std::string info =
      absl::StrCat(Line("/"), Line("/src"), Line("/src/a"), Line("/srcother"),
                   Line("/src/a/b"), Line("/elsewhere/src/c"), Line("/sr"));
  EXPECT_THAT(MountPointsBelow(info, "/src"),
              ::testing::ElementsAre("/src/a", "/src/a/b"));
}

TEST(MountPointsBelowTest, ARootSourceTakesEveryOtherMount) {
  std::string info = absl::StrCat(Line("/"), Line("/proc"), Line("/a/b"));
  EXPECT_THAT(MountPointsBelow(info, "/"),
              ::testing::ElementsAre("/proc", "/a/b"));
}

TEST(MountPointsBelowTest, OctalEscapesAreDecoded) {
  std::string info =
      absl::StrCat(Line("/src/with\\040space"), Line("/src/tab\\011in"),
                   Line("/src/new\\012line"), Line("/src/back\\134slash"));
  EXPECT_THAT(MountPointsBelow(info, "/src"),
              ::testing::ElementsAre("/src/with space", "/src/tab\tin",
                                     "/src/new\nline", "/src/back\\slash"));
}

// A backslash that does not start a three-digit octal escape is a plain
// character, wherever the field ends.
TEST(MountPointsBelowTest, ABackslashThatIsNotAnEscapeIsKept) {
  std::string info = absl::StrCat(Line("/src/a\\08x"), Line("/src/b\\04"),
                                  Line("/src/c\\"), Line("/src/d\\0409"));
  EXPECT_THAT(MountPointsBelow(info, "/src"),
              ::testing::ElementsAre("/src/a\\08x", "/src/b\\04", "/src/c\\",
                                     "/src/d 9"));
}

TEST(MountPointsBelowTest, ASourceNameThatNeedsEscapingStillMatches) {
  // The source is canonical (decoded); the file's field is escaped.
  std::string info = absl::StrCat(Line("/my\\040src"), Line("/my\\040src/m"));
  EXPECT_THAT(MountPointsBelow(info, "/my src"),
              ::testing::ElementsAre("/my src/m"));
}

TEST(MountPointsBelowTest, ShortLinesAndBlankLinesAreIgnored) {
  std::string info =
      absl::StrCat("\n", "36 35 98:0 /\n", "36 35 98:0 /src/short\n", "   \n",
                   Line("/src/ok"), "\n\n");
  EXPECT_THAT(MountPointsBelow(info, "/src"),
              ::testing::ElementsAre("/src/ok"));
}

TEST(MountPointsBelowTest, ExactlyFiveFieldsIsEnough) {
  EXPECT_THAT(MountPointsBelow("1 2 3:4 / /src/five\n", "/src"),
              ::testing::ElementsAre("/src/five"));
}

TEST(MountPointsBelowTest, ExtraSpacesBetweenFieldsAreSkipped) {
  EXPECT_THAT(MountPointsBelow("1  2   3:4 / /src/x rw - ext4 a b\n", "/src"),
              ::testing::ElementsAre("/src/x"));
}

TEST(MountPointsBelowTest, NoTrailingNewlineIsFine) {
  EXPECT_THAT(MountPointsBelow("1 2 3:4 / /src/x rw - ext4 a b", "/src"),
              ::testing::ElementsAre("/src/x"));
}

TEST(MountPointsBelowTest, EmptyInputHasNothingBelow) {
  EXPECT_THAT(MountPointsBelow("", "/src"), IsEmpty());
}

// --- The real mountinfo ------------------------------------------------

TEST_F(MountsBelowTest, NestedMountsAreAllReported) {
  ASSERT_THAT(backing::Mount("tmpfs", Path("mnt"), "tmpfs", 0, nullptr),
              IsOk());
  mounted_ = true;
  ASSERT_THAT(backing::Mkdirat(DirFd::Cwd(), Path("mnt/inner"), 0755), IsOk());
  ASSERT_THAT(backing::Mount("tmpfs", Path("mnt/inner"), "tmpfs", 0, nullptr),
              IsOk());
  EXPECT_THAT(MountsBelow(source_), IsOkAndHolds(UnorderedElementsAre(
                                        Path("mnt"), Path("mnt/inner"))));
}

// The kernel escapes a mount point's space, tab, newline and backslash; a
// mount below a directory named with all four is still found, by its real
// name.
TEST_F(MountsBelowTest, AMountPointWithSpecialCharactersIsReportedByName) {
  const std::string name = "sp ace\ttab\nnl\\bs";
  ASSERT_THAT(backing::Mkdirat(DirFd::Cwd(), Path(name), 0755), IsOk());
  ASSERT_THAT(backing::Mount("tmpfs", Path(name), "tmpfs", 0, nullptr), IsOk());
  auto result = MountsBelow(source_);
  EXPECT_THAT(backing::Umount2(Path(name), MNT_DETACH), IsOk());
  EXPECT_THAT(result, IsOkAndHolds(UnorderedElementsAre(Path(name))));
}

// A path that is not canonical (a "..", a symlink) names the same source.
TEST_F(MountsBelowTest, ThePathIsCanonicalizedFirst) {
  ASSERT_THAT(backing::Mount("tmpfs", Path("mnt"), "tmpfs", 0, nullptr),
              IsOk());
  mounted_ = true;
  EXPECT_THAT(MountsBelow(Path("plain/..")),
              IsOkAndHolds(UnorderedElementsAre(Path("mnt"))));
}

TEST_F(MountsBelowTest, ASourceThatDoesNotExistIsAnError) {
  EXPECT_THAT(MountsBelow(Path("missing")),
              absl_testing::StatusIs(absl::StatusCode::kNotFound));
}

// With "/" as the source, every other mount is below it, and "/" itself is
// not.
TEST_F(MountsBelowTest, TheRootSourceSeesTheGuestsMounts) {
  ASSERT_THAT(backing::Mount("tmpfs", Path("mnt"), "tmpfs", 0, nullptr),
              IsOk());
  mounted_ = true;
  absl::StatusOr<std::vector<std::string>> below = MountsBelow("/");
  ASSERT_THAT(below, IsOk());
  EXPECT_THAT(*below, ::testing::Contains(Path("mnt")));
  EXPECT_THAT(*below, ::testing::Not(::testing::Contains("/")));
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
    "rw,errors=remount-ro,emergency_ro\n";

TEST(ForcedReadOnlyInTest, AReadOnlySuperblockUnderAReadWriteMountIsForced) {
  EXPECT_TRUE(ForcedReadOnlyIn(kMountinfo, 30));
  EXPECT_TRUE(ForcedReadOnlyIn(kMountinfo, 35));  // ext4's emergency_ro.
}

TEST(ForcedReadOnlyInTest, AnythingElseIsNot) {
  EXPECT_FALSE(ForcedReadOnlyIn(kMountinfo, 22));  // Read-write.
  EXPECT_FALSE(ForcedReadOnlyIn(kMountinfo, 31));  // "ro" only in a name.
  EXPECT_FALSE(ForcedReadOnlyIn(kMountinfo, 32));  // Mounted read-only.
  EXPECT_FALSE(ForcedReadOnlyIn(kMountinfo, 33));  // A read-only bind.
  EXPECT_FALSE(ForcedReadOnlyIn(kMountinfo, 34));  // No "-" separator.
  EXPECT_FALSE(ForcedReadOnlyIn(kMountinfo, 99));  // Not listed.
}

// A tmpfs whose superblock is remounted read-only under a read-write bind
// of it: what an error-forced read-only filesystem looks like.
TEST_F(MountsBelowTest, ForcedReadOnlyReadsTheMountOfADescriptor) {
  ASSERT_THAT(backing::Mount("tmpfs", Path("mnt"), "tmpfs", 0, nullptr),
              IsOk());
  mounted_ = true;
  ASSERT_THAT(backing::Mount(Path("mnt").c_str(), Path("plain"), nullptr,
                             MS_BIND, nullptr),
              IsOk());
  ASSERT_OK_AND_ASSIGN(
      FileDescriptor fd,
      backing::Openat(DirFd::Cwd(), Path("plain"), O_RDONLY | O_DIRECTORY));
  HeldSourceMount held(std::move(fd));
  EXPECT_THAT(ForcedReadOnly(held), IsOkAndHolds(false));
  ASSERT_THAT(backing::Mount("tmpfs", Path("mnt"), "tmpfs",
                             MS_REMOUNT | MS_RDONLY, nullptr),
              IsOk());
  absl::StatusOr<bool> forced = ForcedReadOnly(held);
  EXPECT_THAT(backing::Umount2(Path("plain"), MNT_DETACH), IsOk());
  EXPECT_THAT(forced, IsOkAndHolds(true));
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
  ASSERT_THAT(backing::Mount("tmpfs", Path("mnt"), "tmpfs", 0, nullptr),
              IsOk());
  mounted_ = true;
  for (std::string_view dir : {"base", "one", "one_upper", "one_work", "two",
                               "two_upper", "two_work"}) {
    ASSERT_THAT(
        backing::Mkdirat(DirFd::Cwd(), Path(absl::StrCat("mnt/", dir)), 0755),
        IsOk());
  }
  auto overlay = [&](std::string_view name, std::string_view lower) {
    std::string options =
        absl::StrCat("lowerdir=", Path(absl::StrCat("mnt/", lower)),
                     ",upperdir=", Path(absl::StrCat("mnt/", name, "_upper")),
                     ",workdir=", Path(absl::StrCat("mnt/", name, "_work")));
    return backing::Mount("overlay", Path(absl::StrCat("mnt/", name)),
                          "overlay", 0, options.c_str());
  };
  auto depth_at = [&](std::string_view rel) -> absl::StatusOr<StackDepth> {
    ASSIGN_OR_RETURN(
        FileDescriptor fd,
        backing::Openat(DirFd::Cwd(), Path(rel), O_RDONLY | O_DIRECTORY));
    return BackingStackDepth(HeldSourceMount(std::move(fd)));
  };
  EXPECT_THAT(depth_at("mnt/base"), IsOkAndHolds(Exact(0)));
  ASSERT_THAT(overlay("one", "base"), IsOk());
  EXPECT_THAT(depth_at("mnt/one"), IsOkAndHolds(Exact(1)));
  ASSERT_THAT(overlay("two", "one"), IsOk());
  EXPECT_THAT(depth_at("mnt/two"), IsOkAndHolds(Exact(2)));
  EXPECT_THAT(backing::Umount2(Path("mnt/two"), MNT_DETACH), IsOk());
  EXPECT_THAT(backing::Umount2(Path("mnt/one"), MNT_DETACH), IsOk());
}

// An overlayfs whose layers were on a tmpfs since detached: its mount options
// still name them, but the paths no longer reach them.
TEST_F(MountsBelowTest, BackingStackDepthOfLayersGoneFromView) {
  ASSERT_THAT(backing::Mount("tmpfs", Path("mnt"), "tmpfs", 0, nullptr),
              IsOk());
  mounted_ = true;
  for (std::string_view dir : {"base", "upper", "work"}) {
    ASSERT_THAT(
        backing::Mkdirat(DirFd::Cwd(), Path(absl::StrCat("mnt/", dir)), 0755),
        IsOk());
  }
  std::string options = absl::StrCat("lowerdir=", Path("mnt/base"),
                                     ",upperdir=", Path("mnt/upper"),
                                     ",workdir=", Path("mnt/work"));
  ASSERT_THAT(
      backing::Mount("overlay", Path("plain"), "overlay", 0, options.c_str()),
      IsOk());
  ASSERT_THAT(backing::Umount2(Path("mnt"), MNT_DETACH), IsOk());
  mounted_ = false;
  ASSERT_OK_AND_ASSIGN(
      FileDescriptor fd,
      backing::Openat(DirFd::Cwd(), Path("plain"), O_RDONLY | O_DIRECTORY));
  EXPECT_THAT(BackingStackDepth(HeldSourceMount(std::move(fd))),
              IsOkAndHolds(AtLeast(1)));
  EXPECT_THAT(backing::Umount2(Path("plain"), MNT_DETACH), IsOk());
}

}  // namespace
}  // namespace dcfs
