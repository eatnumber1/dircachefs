// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
// dcfs started again over a SOURCE whose mount maps ids otherwise than at the
// last start, or not at all: the owners, ACLs and file capabilities that it
// serves are the ones that mount shows, as natively.
#include <fcntl.h>
#include <linux/mount.h>
#include <sys/mount.h>
#include <sys/stat.h>  // IWYU pragma: keep (struct stat)

#include <array>
#include <cstddef>
#include <cstdint>
#include <memory>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

#include "absl/base/nullability.h"
#include "absl/cleanup/cleanup.h"
#include "absl/status/status.h"
#include "absl/status/status_macros.h"
#include "absl/status/status_matchers.h"
#include "absl/status/statusor.h"
#include "absl/strings/escaping.h"
#include "absl/strings/str_cat.h"
#include "absl/time/time.h"
#include "bedrock/backing_syscalls.h"
#include "bedrock/fd.h"
#include "bedrock/span_of.h"
#include "bedrock/subprocess.h"
#include "bedrock/syscalls.h"
#include "bedrock/testonly/assert_ok_and_assign.h"
#include "bedrock/testonly/files.h"
#include "bedrock/testonly/process.h"
#include "gmock/gmock.h"
#include "gtest/gtest.h"
#include "test/qemu/guest/acl_naming.h"
#include "test/qemu/guest/coarse_clock.h"
#include "test/qemu/guest/dcfs_mount.h"
#include "test/qemu/guest/guest.h"
#include "test/qemu/guest/kernel_facts_files.h"
#include "test/qemu/guest/kernel_release.h"

namespace dcfs {
namespace {

using ::absl_testing::IsOk;
using ::absl_testing::IsOkAndHolds;
using ::testing::AllOf;
using ::testing::HasSubstr;
using ::testing::Not;

constexpr uid_t kOwner = 5;  // chosen: these three are in both maps
constexpr gid_t kGroup = 6;
constexpr uid_t kNamed = 7;
constexpr uid_t kUnmapped = 5000;  // chosen: in neither map
constexpr size_t kAclEntries = 5;
constexpr size_t kMostValue = 256;
constexpr std::string_view kPlain;
constexpr std::string_view kMap = "0 100000 1000\n";
constexpr std::string_view kOtherMap = "0 200000 1000\n";
constexpr std::string_view kDevice = "vdc";
// Of the check's one line of counts.
constexpr std::string_view kNoDifference = " 0 differences,";
constexpr std::string_view kNothingLeftOut =
    " 0 rows that the next mount reads again";

// The xattr `name` of `path` in hexadecimal, or why it cannot be read.
std::string Xattr(const std::string &path, std::string_view name) {
  std::array<char, kMostValue> value{};
  absl::StatusOr<size_t> size =
      BackingGetxattr(path, name, value.data(), value.size());
  if (!size.ok()) return Result(size.status());
  return absl::BytesToHexString(std::string_view(value.data(), *size));
}

// All that the mapping of the mount at `root` changes, of a directory, a file
// and a symlink.
absl::StatusOr<std::string> Shown(const std::string &root) {
  std::string shown;
  for (std::string_view name : {"/dir", "/dir/file", "/dir/link"}) {
    std::string path = absl::StrCat(root, name);
    ASSIGN_OR_RETURN(struct stat st,
                     BackingFstatat(DirFd::kCwd, path, AT_SYMLINK_NOFOLLOW));
    absl::StrAppend(&shown, name, " ", st.st_uid, ":", st.st_gid, "\n");
    if (S_ISLNK(st.st_mode)) continue;
    for (std::string_view xattr :
         {"system.posix_acl_access", "system.posix_acl_default",
          "security.capability"}) {
      absl::StrAppend(&shown, "  ", xattr, " ", Xattr(path, xattr), "\n");
    }
  }
  return shown;
}

class SourceIdMapTest : public ::testing::Test {
 protected:
  void SetUp() override {
    for (const std::string &dir : {disk_, source_, mnt_}) {
      ASSERT_THAT(Mkdir(dir), IsOk());
    }
    ASSERT_THAT(BackingMount("/dev/vdc", disk_, "ext4", 0, nullptr), IsOk());
    std::string dir = absl::StrCat(disk_, "/dir");
    std::string file = absl::StrCat(dir, "/file");
    std::string link = absl::StrCat(dir, "/link");
    ASSERT_THAT(Mkdir(dir), IsOk());
    ASSERT_THAT(WriteFile(file, "contents"), IsOk());
    ASSERT_THAT(BackingSymlinkat("file", DirFd::kCwd, link), IsOk());
    for (const std::string &path : {dir, file, link}) {
      ASSERT_THAT(BackingFchownat(DirFd::kCwd, path, kOwner, kGroup,
                                  AT_SYMLINK_NOFOLLOW),
                  IsOk());
    }
    auto acl = AclNaming(kNamed, kAclEntries);
    ASSERT_THAT(BackingSetxattr(dir, "system.posix_acl_default", acl, 0),
                IsOk());
    for (const std::string &path : {dir, file}) {
      ASSERT_THAT(BackingSetxattr(path, "system.posix_acl_access", acl, 0),
                  IsOk());
    }
    ASSERT_THAT(SetFileCapability(file), IsOk());
  }

  void TearDown() override {
    if (dcfs_ != nullptr) EXPECT_THAT(StopDcfs(), IsOk());
    if (mounted_) EXPECT_THAT(UnmountSource(), IsOk());
    RemoveAll(absl::StrCat(disk_, "/dir"));
    EXPECT_THAT(BackingUmount2(disk_, 0), IsOk());
    for (const std::string &path : {disk_, source_, mnt_, cache_db_}) {
      RemoveAll(path);
    }
  }

  // Mounts the disk's root as SOURCE, idmapped by `map` if there is one.
  absl::Status MountSource(std::string_view map) {
    ASSIGN_OR_RETURN(FileDescriptor tree,
                     syscalls::open_tree(DirFd::kCwd, disk_, OPEN_TREE_CLONE));
    if (!map.empty()) {
      ASSIGN_OR_RETURN(FileDescriptor userns, UserNamespaceWithMap(map));
      RETURN_IF_ERROR(IdmapDetachedMount(tree, userns));
    }
    RETURN_IF_ERROR(syscalls::move_mount(tree, "", DirFd::kCwd, source_,
                                         MOVE_MOUNT_F_EMPTY_PATH));
    mounted_ = true;
    return absl::OkStatus();
  }
  absl::Status UnmountSource() {
    mounted_ = false;
    return BackingUmount2(source_, 0);
  }
  absl::Status StartDcfs() {
    ASSIGN_OR_RETURN(dcfs_, StartDcfsMount({.source = source_,
                                            .mountpoint = mnt_,
                                            .cache_db = cache_db_}));
    return absl::OkStatus();
  }
  absl::Status StopDcfs() {
    RETURN_IF_ERROR(dcfs_->Unmount());
    dcfs_.reset();
    return absl::OkStatus();
  }

  // The reads of the source's disk for a look at all of it through dcfs, with
  // nothing in the kernel's caches.
  absl::StatusOr<uint64_t> ReadsToLook() {
    RETURN_IF_ERROR(DropCachesQuiesced(disk_));
    ASSIGN_OR_RETURN(uint64_t before, CostCgroupReadRequests(kDevice));
    RETURN_IF_ERROR(Shown(mnt_).status());
    ASSIGN_OR_RETURN(uint64_t after, CostCgroupReadRequests(kDevice));
    return after - before;
  }

  // All that a check of the cache against SOURCE says.
  absl::StatusOr<std::string> Check(std::string_view mode = "-n") const {
    std::vector<std::string> argv = {"fsck.dcfs",
                                     "--with-source",
                                     std::string(mode),
                                     "-o",
                                     absl::StrCat("cache_db=", cache_db_),
                                     source_};
    ASSIGN_OR_RETURN(ProgramRun run,
                     RunProgram(kDcfsBinary, argv, Capture::kOutput));
    return std::move(run.output);
  }

  std::string disk_ = absl::StrCat(TestTmp(), "/disk");
  std::string source_ = absl::StrCat(TestTmp(), "/source");
  std::string mnt_ = absl::StrCat(TestTmp(), "/served");
  std::string cache_db_ = absl::StrCat(TestTmp(), "/map.db");
  absl_nullable std::unique_ptr<DaemonMount> dcfs_;
  bool mounted_ = false;
};

TEST_F(SourceIdMapTest, AfterAStartOnAnotherMappingOwnersAreAsNatively) {
  std::string last;
  for (std::string_view map : {kPlain, kMap, kOtherMap, kPlain}) {
    SCOPED_TRACE(map);
    ASSERT_THAT(MountSource(map), IsOk());
    ASSERT_THAT(StartDcfs(), IsOk());
    ASSERT_OK_AND_ASSIGN(std::string native, Shown(source_));
    ASSERT_NE(native, last) << "the mapping changes nothing";
    ASSERT_OK_AND_ASSIGN(std::string served, Shown(mnt_));
    ExpectSameAsBacking(native, served);
    last = native;
    ASSERT_THAT(StopDcfs(), IsOk());
    ASSERT_THAT(UnmountSource(), IsOk());
  }
}

// A start that knows the mapping to be the last one's reads nothing again: on
// the same mount always, on another where the kernel shows the maps.
TEST_F(SourceIdMapTest, OnTheSameMappingAStartReadsNothingAgain) {
  ASSERT_OK_AND_ASSIGN(bool shows_maps, KernelIsAtLeast(6, 15));
  for (std::string_view map : {kPlain, kMap}) {
    SCOPED_TRACE(map);
    ASSERT_THAT(MountSource(map), IsOk());
    ASSERT_THAT(StartDcfs(), IsOk());
    ASSERT_THAT(Shown(mnt_), IsOk());
    ASSERT_THAT(StopDcfs(), IsOk());

    ASSERT_THAT(StartDcfs(), IsOk());
    ASSERT_OK_AND_ASSIGN(uint64_t same_mount, ReadsToLook());
    EXPECT_EQ(same_mount, 0);
    ASSERT_THAT(StopDcfs(), IsOk());
    ASSERT_THAT(UnmountSource(), IsOk());

    ASSERT_THAT(MountSource(map), IsOk());
    ASSERT_THAT(StartDcfs(), IsOk());
    ASSERT_OK_AND_ASSIGN(uint64_t other_mount, ReadsToLook());
    EXPECT_EQ(other_mount == 0, map.empty() || shows_maps) << other_mount;
    ASSERT_THAT(StopDcfs(), IsOk());
    ASSERT_THAT(UnmountSource(), IsOk());
  }
}

// Without the ids by which a stat shows what the mount does not map, dcfs could
// not tell which owners to read again: it refuses an idmapped SOURCE, and no
// other.
TEST_F(SourceIdMapTest, AnIdmappedSourceNeedsTheIdsShownForTheUnmapped) {
  std::string nothing = absl::StrCat(TestTmp(), "/nothing");
  std::string setting = "/proc/sys/kernel/overflowuid";
  ASSERT_THAT(WriteFile(nothing, ""), IsOk());
  ASSERT_THAT(BackingMount(nothing.c_str(), setting, "", MS_BIND, nullptr),
              IsOk());
  absl::Cleanup uncover = [&] {
    EXPECT_THAT(BackingUmount2(setting, 0), IsOk());
    RemoveAll(nothing);
  };
  for (std::string_view map : {kPlain, kMap}) {
    SCOPED_TRACE(map);
    ASSERT_THAT(MountSource(map), IsOk());
    absl::Status started = StartDcfs();
    EXPECT_EQ(started.ok(), map.empty()) << started;
    if (started.ok()) ASSERT_THAT(StopDcfs(), IsOk());
    ASSERT_THAT(UnmountSource(), IsOk());
  }
}

// The access time of a listing that dcfs answered is in its cache alone, and is
// not forgotten with the owner.
TEST_F(SourceIdMapTest, AListingsAccessTimeOutlivesAChangeOfTheMapping) {
  auto atime = [](const std::string &root) -> absl::StatusOr<absl::Time> {
    ASSIGN_OR_RETURN(
        struct stat st,
        BackingFstatat(DirFd::kCwd, absl::StrCat(root, "/dir"), 0));
    return absl::TimeFromTimespec(st.st_atim);
  };
  ASSERT_THAT(MountSource(kMap), IsOk());
  ASSERT_THAT(StartDcfs(), IsOk());
  ASSERT_THAT(NextTick(), IsOk());
  ASSERT_THAT(ListDirectory(absl::StrCat(mnt_, "/dir")), IsOk());
  ASSERT_OK_AND_ASSIGN(absl::Time listed, atime(mnt_));
  ASSERT_OK_AND_ASSIGN(absl::Time on_disk, atime(source_));
  ASSERT_GT(listed, on_disk);
  ASSERT_THAT(StopDcfs(), IsOk());
  ASSERT_THAT(UnmountSource(), IsOk());

  ASSERT_THAT(MountSource(kOtherMap), IsOk());
  ASSERT_THAT(StartDcfs(), IsOk());
  ASSERT_OK_AND_ASSIGN(absl::Time after, atime(mnt_));
  EXPECT_EQ(after, listed);
}

// What fsck.dcfs --with-source says over a mount with another mapping: nothing
// of what the next start there forgets, and of the rest what differs.
TEST_F(SourceIdMapTest, TheCheckLeavesOutWhatTheNextStartForgets) {
  ASSERT_OK_AND_ASSIGN(bool shows_maps, KernelIsAtLeast(6, 15));
  std::string file = absl::StrCat(disk_, "/dir/file");
  // In no map.
  ASSERT_THAT(BackingFchownat(DirFd::kCwd, absl::StrCat(disk_, "/dir/link"),
                              kUnmapped, kGroup, AT_SYMLINK_NOFOLLOW),
              IsOk());
  ASSERT_THAT(MountSource(kMap), IsOk());
  ASSERT_THAT(StartDcfs(), IsOk());
  ASSERT_THAT(Snapshot(mnt_), IsOk());
  ASSERT_THAT(StopDcfs(), IsOk());
  EXPECT_THAT(Check(), IsOkAndHolds(AllOf(HasSubstr(kNoDifference),
                                          HasSubstr(kNothingLeftOut))));
  {
    SCOPED_TRACE("the ids shown for the unmapped are others");
    std::string setting = "/proc/sys/kernel/overflowuid";
    ASSERT_OK_AND_ASSIGN(std::string was, ReadFileToString(setting));
    absl::Cleanup put_back = [&] {
      EXPECT_THAT(WriteFile(setting, was), IsOk());
    };
    ASSERT_THAT(WriteFile(setting, "1234"), IsOk());
    EXPECT_THAT(Check(), IsOkAndHolds(AllOf(HasSubstr(kNoDifference),
                                            Not(HasSubstr(kNothingLeftOut)))));
  }
  {
    SCOPED_TRACE("they cannot be read");
    std::string setting = "/proc/sys/kernel/overflowuid";
    ASSERT_THAT(BackingMount(file.c_str(), setting, nullptr, MS_BIND, nullptr),
                IsOk());
    EXPECT_THAT(Check(), IsOkAndHolds(HasSubstr(
                             "the cache was not compared with the source: ")));
    ASSERT_THAT(BackingUmount2(setting, 0), IsOk());
  }
  ASSERT_THAT(UnmountSource(), IsOk());

  for (std::string_view map : {kOtherMap, kPlain}) {
    SCOPED_TRACE(map);
    ASSERT_THAT(MountSource(map), IsOk());
    EXPECT_THAT(Check(), IsOkAndHolds(AllOf(HasSubstr(kNoDifference),
                                            Not(HasSubstr(kNothingLeftOut)))));
    ASSERT_THAT(UnmountSource(), IsOk());
  }

  // That there is no such xattr the start does not forget.
  ASSERT_THAT(BackingSetxattr(file, "user.new", BlobOf("x"), 0), IsOk());
  ASSERT_THAT(MountSource(kOtherMap), IsOk());
  EXPECT_THAT(Check(),
              IsOkAndHolds(AllOf(HasSubstr(" 1 difference,"),
                                 HasSubstr("there is no xattr user.new"))));
  ASSERT_THAT(UnmountSource(), IsOk());

  // The attributes are compared again where the owners are: on another mount if
  // the kernel shows that it maps ids as the last one did.
  ASSERT_THAT(syscalls::chmod(absl::StrCat(disk_, "/dir"), S_IRWXU), IsOk());
  ASSERT_THAT(MountSource(kMap), IsOk());
  auto mode = HasSubstr("/dir: the cache has mode ");
  if (shows_maps) {
    EXPECT_THAT(Check(), IsOkAndHolds(mode));
  } else {
    EXPECT_THAT(Check(), IsOkAndHolds(Not(mode)));
  }
  ASSERT_THAT(UnmountSource(), IsOk());
}

// The start forgets the attributes and keeps the link count, by which a link
// is known to be outside every mountpoint name (schema.sql).
TEST_F(SourceIdMapTest, TheCheckFindsALinkCountThatIsTooLow) {
  ASSERT_THAT(MountSource(kMap), IsOk());
  ASSERT_THAT(StartDcfs(), IsOk());
  ASSERT_THAT(Snapshot(mnt_), IsOk());
  ASSERT_THAT(StopDcfs(), IsOk());
  ASSERT_THAT(UnmountSource(), IsOk());
  ASSERT_THAT(BackingLinkat(DirFd::kCwd, absl::StrCat(disk_, "/dir/file"),
                            DirFd::kCwd, absl::StrCat(disk_, "/dir/again"), 0),
              IsOk());
  ASSERT_THAT(MountSource(kOtherMap), IsOk());
  auto too_low = HasSubstr(": the cache has link count 1, not 2");
  EXPECT_THAT(Check(), IsOkAndHolds(too_low));
  EXPECT_THAT(Check("-y"), IsOkAndHolds(too_low));
  EXPECT_THAT(Check(), IsOkAndHolds(HasSubstr(kNoDifference)));
  ASSERT_THAT(UnmountSource(), IsOk());
}

}  // namespace
}  // namespace dcfs
