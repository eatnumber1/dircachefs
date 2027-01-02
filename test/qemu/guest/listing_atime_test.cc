// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
// The access time of a listing beside the times of the changes before it, as
// the kernel and as dcfs, which stamps the listings it serves from its cache
// itself (DirCacheFS::StampAtime), give them (row F3102). The kernel's rules
// alone: kernel_facts_clock_test.cc.
#include <asm-generic/int-ll64.h>
#include <fcntl.h>
#include <linux/btrfs.h>
#include <linux/fs.h>  // FS_NOATIME_FL
#include <linux/limits.h>
#include <linux/mount.h>
#include <linux/stat.h>
#include <sys/mount.h>
#include <sys/stat.h>  // IWYU pragma: keep (struct stat)
#include <sys/types.h>

#include <array>
#include <cstddef>
#include <cstdint>
#include <memory>
#include <optional>
#include <string>
#include <string_view>
#include <utility>

#include "absl/base/nullability.h"
#include "absl/functional/function_ref.h"
#include "absl/status/status.h"
#include "absl/status/status_macros.h"
#include "absl/status/status_matchers.h"
#include "absl/status/statusor.h"
#include "absl/strings/str_cat.h"
#include "absl/time/time.h"
#include "bedrock/backing_syscalls.h"
#include "bedrock/fd.h"
#include "bedrock/ioctl_requests.h"  // IWYU pragma: keep (FS_IOC_SETFLAGS)
#include "bedrock/syscalls.h"
#include "bedrock/testonly/assert_ok_and_assign.h"
#include "bedrock/testonly/files.h"
#include "bedrock/testonly/process.h"
#include "gmock/gmock.h"
#include "gtest/gtest.h"
#include "test/qemu/guest/coarse_clock.h"
#include "test/qemu/guest/dcfs_mount.h"
#include "test/qemu/guest/guest.h"

namespace dcfs {
namespace {

using ::absl_testing::IsOk;
using ::absl_testing::IsOkAndHolds;

struct Times {
  absl::Time atime;
  absl::Time ctime;
};
absl::StatusOr<Times> TimesOf(std::string_view path) {
  ASSIGN_OR_RETURN(struct stat st,
                   BackingFstatat(DirFd::kCwd, path, AT_SYMLINK_NOFOLLOW));
  return Times{.atime = absl::TimeFromTimespec(st.st_atim),
               .ctime = absl::TimeFromTimespec(st.st_ctim)};
}

// After two changes of `dir` and a listing, as fast as they go, from the
// beginning of a tick on: its times. Then a stat asks for the change time.
absl::StatusOr<Times> AfterTwoChangesAndAListing(const std::string &dir) {
  RETURN_IF_ERROR(NextTick().status());
  for (mode_t mode : {0700U, 0755U}) {
    RETURN_IF_ERROR(BackingFchmodat(DirFd::kCwd, dir, mode, 0));
    RETURN_IF_ERROR(TimesOf(dir).status());
  }
  RETURN_IF_ERROR(ListDirectory(dir).status());
  return TimesOf(dir);
}

// Whenever the ticks fall, a listing is not before a change that came before
// it, natively and through dcfs: also not one with a fine time in its own tick.
TEST(ListingAtimeTest, AListingIsNotBeforeTheChangesBeforeIt) {
  std::string source = absl::StrCat(TestTmp(), "/src");
  std::string mnt = absl::StrCat(TestTmp(), "/mnt");
  ASSERT_THAT(Mkdir(source), IsOk());
  ASSERT_THAT(Mkdir(mnt), IsOk());
  ASSERT_OK_AND_ASSIGN(
      std::unique_ptr<DaemonMount> mount,
      StartDcfsMount({.source = source,
                      .mountpoint = mnt,
                      .cache_db = absl::StrCat(TestTmp(), "/cache.db")}));
  constexpr int kRounds = 200;  // chosen: some of them within one tick
  for (const std::string &where : {TestTmp(), mnt}) {
    std::string dir = absl::StrCat(where, "/d");
    SCOPED_TRACE(dir);
    ASSERT_THAT(Mkdir(dir), IsOk());
    int before = 0;
    for (int i = 0; i < kRounds; ++i) {
      ASSERT_OK_AND_ASSIGN(Times times, AfterTwoChangesAndAListing(dir));
      if (times.atime < times.ctime) ++before;
    }
    EXPECT_EQ(before, 0) << "of " << kRounds << " listings";
  }
  ASSERT_THAT(mount->Unmount(), IsOk());
}

// Of a directory listed in parts, whether each part, the last and empty one
// too, moved the access time: with a change of the directory before the second.
absl::StatusOr<std::string> PartsThatMove(const std::string &dir) {
  constexpr int kNames = 40;
  constexpr size_t kRoom = 256;  // chosen: some of them
  RETURN_IF_ERROR(Mkdir(dir));
  for (int i = 0; i < kNames; ++i) {
    RETURN_IF_ERROR(WriteFile(absl::StrCat(dir, "/", i), ""));
  }
  ASSIGN_OR_RETURN(FileDescriptor opened,
                   BackingOpenat(DirFd::kCwd, dir, O_RDONLY | O_DIRECTORY));
  std::string moved;
  for (ssize_t got = 1; got > 0;) {
    if (moved.size() == 1) {
      // The first part's access time may be a fine one, and a change in the
      // next tick be stamped before it: then no access time is due.
      RETURN_IF_ERROR(WaitOutEveryStamp());
      RETURN_IF_ERROR(BackingFchmodat(DirFd::kCwd, dir, 0700, 0));
    }
    RETURN_IF_ERROR(NextTick().status());
    ASSIGN_OR_RETURN(Times before, TimesOf(dir));
    std::array<char, kRoom> records{};
    ASSIGN_OR_RETURN(got,
                     BackingGetdents64(opened, records.data(), records.size()));
    ASSIGN_OR_RETURN(Times after, TimesOf(dir));
    moved += after.atime > before.atime ? '+' : '-';
  }
  return moved;
}

// Of four listings of `dir`, which move its access time: one as opened, one
// opened with O_NOATIME, one that F_SETFL gave it, and one that it took it
// from.
absl::StatusOr<std::string> ListingsThatMove(const std::string &dir) {
  constexpr size_t kRoom = 4096;  // chosen: all of an empty directory
  RETURN_IF_ERROR(Mkdir(dir));
  std::string moved;
  for (auto [opened, then] :
       {std::pair(0, 0), std::pair(O_NOATIME, O_NOATIME),
        std::pair(0, O_NOATIME), std::pair(O_NOATIME, 0)}) {
    ASSIGN_OR_RETURN(
        FileDescriptor fd,
        BackingOpenat(DirFd::kCwd, dir, O_RDONLY | O_DIRECTORY | opened));
    RETURN_IF_ERROR(syscalls::fcntl<F_SETFL>(fd, then));
    RETURN_IF_ERROR(NextTick().status());
    ASSIGN_OR_RETURN(Times before, TimesOf(dir));
    std::array<char, kRoom> records{};
    RETURN_IF_ERROR(
        BackingGetdents64(fd, records.data(), records.size()).status());
    ASSIGN_OR_RETURN(Times after, TimesOf(dir));
    moved += after.atime > before.atime ? '+' : '-';
  }
  return moved;
}

// The kernel's default of kernel.overflowuid and kernel.overflowgid
// (include/linux/highuid.h, Linux v6.18).
constexpr uid_t kDefaultOverflowId = 65534;

// Sets what a stat shows for an id that has no mapping.
absl::Status SetOverflowIds(uid_t uid, gid_t gid) {
  RETURN_IF_ERROR(
      WriteStringToFile("/proc/sys/kernel/overflowuid", absl::StrCat(uid)));
  return WriteStringToFile("/proc/sys/kernel/overflowgid", absl::StrCat(gid));
}

struct RuleCase {
  std::string_view name;
  uint64_t flags = MOUNT_ATTR_RELATIME;
  bool directory_keeps_atime = false;  // chattr +A
  // On an idmapped mount that maps the disk's root alone, to this.
  std::optional<uid_t> maps_root_to = {};
  // What a stat shows for an owner, or a group, that has no mapping.
  uid_t overflow_uid = kDefaultOverflowId;
  gid_t overflow_gid = kDefaultOverflowId;
  bool read_only_subvolume = false;  // of a btrfs, all of which it is
  bool immutable_root = false;       // chattr +i of SOURCE itself
  uid_t owner = 0;
  gid_t group = 0;
  bool listing_moves = true;
  bool readlink_moves = true;
};

// A mount of a directory of the disk with attributes of its own, and dcfs over
// it.
class MountRuleTest : public ::testing::Test {
 protected:
  void TearDown() override { EXPECT_THAT(End(), IsOk()); }

  absl::Status Begin() {
    for (const std::string &dir : {disk_, source_, mnt_}) {
      RETURN_IF_ERROR(Mkdir(dir));
    }
    return absl::OkStatus();
  }

  // Unmounts what there is, and removes all of it.
  absl::Status End() {
    RETURN_IF_ERROR(SetOverflowIds(kDefaultOverflowId, kDefaultOverflowId));
    if (dcfs_ != nullptr) RETURN_IF_ERROR(StopDcfs());
    if (mounted_) RETURN_IF_ERROR(BackingUmount2(source_, 0));
    mounted_ = false;
    // Undone in turn: what is read-only takes no change of a flag.
    if (on_btrfs_) RETURN_IF_ERROR(SetSubvolumeFlags(0));
    if (root_flagged_) RETURN_IF_ERROR(SetFlags(disk_, 0));
    root_flagged_ = false;
    if (on_btrfs_) {
      for (std::string_view name : {"/native", "/dcfs"}) {
        RemoveAll(absl::StrCat(disk_, name));
      }
      RETURN_IF_ERROR(BackingUmount2(disk_, 0));
    }
    on_btrfs_ = false;
    for (const std::string &path : {disk_, source_, mnt_, cache_db_}) {
      RemoveAll(path);
    }
    return absl::OkStatus();
  }

  // Puts the btrfs of the guest's second disk on the disk's directory.
  absl::Status PutBtrfsOnDisk() {
    RETURN_IF_ERROR(BackingMount("/dev/vdc", disk_, "btrfs", 0, nullptr));
    on_btrfs_ = true;
    return absl::OkStatus();
  }

  absl::Status SetSubvolumeFlags(__u64 flags) {
    ASSIGN_OR_RETURN(FileDescriptor subvolume,
                     BackingOpenat(DirFd::kCwd, disk_, O_RDONLY | O_DIRECTORY));
    return BackingIoctl<BTRFS_IOC_SUBVOL_SETFLAGS>(subvolume, &flags).status();
  }

  // Gives the directory `dir` the flags `flags` (FS_*_FL) alone.
  static absl::Status SetFlags(const std::string &dir, int flags) {
    ASSIGN_OR_RETURN(FileDescriptor opened,
                     BackingOpenat(DirFd::kCwd, dir, O_RDONLY | O_DIRECTORY));
    return BackingIoctl<FS_IOC_SETFLAGS>(opened, &flags).status();
  }

  // Makes SOURCE's root, and then its subvolume, what `rule` says.
  absl::Status CloseDisk(const RuleCase &rule) {
    if (rule.immutable_root) {
      RETURN_IF_ERROR(SetFlags(disk_, FS_IMMUTABLE_FL));
      root_flagged_ = true;
    }
    if (!rule.read_only_subvolume) return absl::OkStatus();
    return SetSubvolumeFlags(BTRFS_SUBVOL_RDONLY);
  }

  // Mounts the directory with the flags `set` (MOUNT_ATTR_*), idmapped if
  // `maps_root_to` says to what it maps root, alone.
  absl::Status MountDisk(uint64_t set,
                         std::optional<uid_t> maps_root_to = std::nullopt) {
    ASSIGN_OR_RETURN(FileDescriptor tree,
                     syscalls::open_tree(DirFd::kCwd, disk_, OPEN_TREE_CLONE));
    if (maps_root_to.has_value()) {
      ASSIGN_OR_RETURN(FileDescriptor userns,
                       UserNamespaceMappingRootTo(*maps_root_to));
      RETURN_IF_ERROR(IdmapDetachedMount(tree, userns));
    }
    RETURN_IF_ERROR(syscalls::mount_setattr(tree, "", AT_EMPTY_PATH,
                                            {.attr_set = set,
                                             .attr_clr = MOUNT_ATTR__ATIME,
                                             .propagation = 0,
                                             .userns_fd = 0}));
    RETURN_IF_ERROR(syscalls::move_mount(tree, "", DirFd::kCwd, source_,
                                         MOVE_MOUNT_F_EMPTY_PATH));
    mounted_ = true;
    return absl::OkStatus();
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

  // The disk's directory `name`, with a symlink in it, as `rule` has them.
  absl::Status MakeDirectory(const RuleCase &rule, std::string_view name) {
    std::string dir = absl::StrCat(disk_, name);
    std::string link = absl::StrCat(dir, kLink);
    RETURN_IF_ERROR(Mkdir(dir));
    RETURN_IF_ERROR(BackingSymlinkat("target", DirFd::kCwd, link));
    for (const std::string &path : {dir, link}) {
      RETURN_IF_ERROR(BackingFchownat(DirFd::kCwd, path, rule.owner, rule.group,
                                      AT_SYMLINK_NOFOLLOW));
    }
    if (!rule.directory_keeps_atime) return absl::OkStatus();
    return SetFlags(dir, FS_NOATIME_FL);
  }

  // Lists `dir` and reads its symlink, and says which access time moved.
  struct Moved {
    bool listing = false;
    bool readlink = false;
  };
  static absl::StatusOr<Moved> ListAndReadLink(const std::string &dir) {
    std::string link = absl::StrCat(dir, kLink);
    ASSIGN_OR_RETURN(Times dir_before, TimesOf(dir));
    ASSIGN_OR_RETURN(Times link_before, TimesOf(link));
    RETURN_IF_ERROR(NextTick().status());
    RETURN_IF_ERROR(ListDirectory(dir).status());
    std::array<char, PATH_MAX> target{};
    RETURN_IF_ERROR(
        BackingReadlinkat(DirFd::kCwd, link, target.data(), target.size())
            .status());
    ASSIGN_OR_RETURN(Times dir_after, TimesOf(dir));
    ASSIGN_OR_RETURN(Times link_after, TimesOf(link));
    return Moved{.listing = dir_after.atime > dir_before.atime,
                 .readlink = link_after.atime > link_before.atime};
  }

  // How a program reads a symlink.
  enum class LinkRead {
    kReadlink,  // readlink(2) of its name
    kWalk,      // a path that leads through it
    kRemoved,   // readlink(2) through a descriptor; the change removes its name
  };

  static absl::Status ReadLink(DirFd dir, std::string_view path) {
    std::array<char, PATH_MAX> target{};
    return BackingReadlinkat(dir, path, target.data(), target.size()).status();
  }

  // Reads the symlink `link`, which `held` leads to, and says whether that
  // moves its access time ('+') or not ('-').
  static absl::StatusOr<char> ReadMoves(const std::string &link, LinkRead how,
                                        const FileDescriptor &held) {
    auto access_time = [&]() -> absl::StatusOr<absl::Time> {
      ASSIGN_OR_RETURN(struct statx stx,
                       BackingStatx(held, "", AT_EMPTY_PATH, STATX_ATIME));
      return absl::FromUnixSeconds(stx.stx_atime.tv_sec) +
             absl::Nanoseconds(stx.stx_atime.tv_nsec);
    };
    ASSIGN_OR_RETURN(absl::Time before, access_time());
    RETURN_IF_ERROR(NextTick().status());
    switch (how) {
      case LinkRead::kReadlink:
        RETURN_IF_ERROR(ReadLink(DirFd::kCwd, link));
        break;
      case LinkRead::kWalk: {
        // Its target isn't there.
        absl::Status walked =
            BackingFstatat(DirFd::kCwd, link, /*flags=*/0).status();
        if (!absl::IsNotFound(walked)) RETURN_IF_ERROR(walked);
        break;
      }
      case LinkRead::kRemoved:
        RETURN_IF_ERROR(ReadLink(held, ""));
        break;
    }
    ASSIGN_OR_RETURN(absl::Time after, access_time());
    return after == before ? '-' : '+';
  }

  // Which reads of the symlink of `dir` move its access time: two, a third
  // after `restart`, and two after a change of it.
  static absl::StatusOr<std::string> ReadsThatMove(
      const std::string &dir, LinkRead how,
      absl::FunctionRef<absl::Status()> restart) {
    std::string link = absl::StrCat(dir, kLink);
    std::string moved;
    {
      ASSIGN_OR_RETURN(FileDescriptor held,
                       BackingOpenat(DirFd::kCwd, link, O_PATH | O_NOFOLLOW));
      for (int i = 0; i < 2; ++i) {
        ASSIGN_OR_RETURN(char one, ReadMoves(link, how, held));
        moved += one;
      }
    }
    RETURN_IF_ERROR(restart());
    ASSIGN_OR_RETURN(FileDescriptor held,
                     BackingOpenat(DirFd::kCwd, link, O_PATH | O_NOFOLLOW));
    ASSIGN_OR_RETURN(char restarted, ReadMoves(link, how, held));
    moved += restarted;
    // As in PartsThatMove: the change is to be later than the access time.
    RETURN_IF_ERROR(WaitOutEveryStamp());
    RETURN_IF_ERROR(how == LinkRead::kRemoved
                        ? BackingUnlinkat(DirFd::kCwd, link, 0)
                        : BackingFchownat(DirFd::kCwd, link, kNewOwner, 0,
                                          AT_SYMLINK_NOFOLLOW));
    for (int i = 0; i < 2; ++i) {
      ASSIGN_OR_RETURN(char one, ReadMoves(link, how, held));
      moved += one;
    }
    return moved;
  }

  static constexpr uid_t kNewOwner = 7;  // chosen: not root
  static constexpr std::string_view kLink = "/link";
  std::string disk_ = absl::StrCat(TestTmp(), "/disk");
  std::string source_ = absl::StrCat(TestTmp(), "/source");
  std::string mnt_ = absl::StrCat(TestTmp(), "/served");
  std::string cache_db_ = absl::StrCat(TestTmp(), "/rule.db");
  absl_nullable std::unique_ptr<DaemonMount> dcfs_;
  bool mounted_ = false;
  bool on_btrfs_ = false;
  bool root_flagged_ = false;
};

constexpr uid_t kUnmapped = 5;     // chosen: not root
constexpr uid_t kMappedTo = 1000;  // chosen
// Chosen: neither the default, nor each other's, nor kMappedTo.
constexpr uid_t kOtherOverflowUid = 4000;
constexpr gid_t kOtherOverflowGid = 4001;
constexpr std::array kRuleCases = {
    RuleCase{.name = "relatime"},
    RuleCase{.name = "nodiratime",
             .flags = MOUNT_ATTR_NODIRATIME,
             .listing_moves = false},
    RuleCase{.name = "read-only",
             .flags = MOUNT_ATTR_RDONLY,
             .listing_moves = false,
             .readlink_moves = false},
    RuleCase{.name = "read-only subvolume",
             .read_only_subvolume = true,
             .listing_moves = false,
             .readlink_moves = false},
    RuleCase{.name = "read-only with an immutable root",
             .flags = MOUNT_ATTR_RDONLY,
             .immutable_root = true,
             .listing_moves = false,
             .readlink_moves = false},
    RuleCase{.name = "read-only subvolume with an immutable root",
             .read_only_subvolume = true,
             .immutable_root = true,
             .listing_moves = false,
             .readlink_moves = false},
    RuleCase{.name = "chattr +A",
             .directory_keeps_atime = true,
             .listing_moves = false},
    RuleCase{.name = "idmapped", .maps_root_to = kMappedTo},
    RuleCase{.name = "idmapped without the owner",
             .maps_root_to = kMappedTo,
             .owner = kUnmapped,
             .listing_moves = false,
             .readlink_moves = false},
    RuleCase{.name = "idmapped without the group",
             .maps_root_to = kMappedTo,
             .group = kUnmapped,
             .listing_moves = false,
             .readlink_moves = false},
    // A stat shows the same owner and group in these three.
    RuleCase{.name = "mapped to the id of the unmapped",
             .maps_root_to = kDefaultOverflowId},
    RuleCase{.name = "without the owner, the group mapped to its id",
             .maps_root_to = kDefaultOverflowId,
             .owner = kUnmapped,
             .listing_moves = false,
             .readlink_moves = false},
    RuleCase{.name = "without the group, the owner mapped to its id",
             .maps_root_to = kDefaultOverflowId,
             .group = kUnmapped,
             .listing_moves = false,
             .readlink_moves = false},
    RuleCase{.name = "without the owner, shown by another id",
             .maps_root_to = kMappedTo,
             .overflow_uid = kOtherOverflowUid,
             .overflow_gid = kOtherOverflowGid,
             .owner = kUnmapped,
             .listing_moves = false,
             .readlink_moves = false},
    RuleCase{.name = "without the group, shown by another id",
             .maps_root_to = kMappedTo,
             .overflow_uid = kOtherOverflowUid,
             .overflow_gid = kOtherOverflowGid,
             .group = kUnmapped,
             .listing_moves = false,
             .readlink_moves = false},
};

// Where the source takes no access time of a listing or of a readlink, dcfs
// shows none that moved, and lists such a directory all the same (one whose
// owner is not mapped cannot be opened with O_NOATIME).
TEST_F(MountRuleTest, WhereTheSourceTakesNoAccessTimeDcfsGivesNone) {
  for (const RuleCase &rule : kRuleCases) {
    SCOPED_TRACE(rule.name);
    ASSERT_THAT(Begin(), IsOk());
    if (rule.read_only_subvolume) ASSERT_THAT(PutBtrfsOnDisk(), IsOk());
    ASSERT_THAT(MakeDirectory(rule, "/native"), IsOk());
    ASSERT_THAT(MakeDirectory(rule, "/dcfs"), IsOk());
    ASSERT_THAT(CloseDisk(rule), IsOk());
    ASSERT_THAT(MountDisk(rule.flags, rule.maps_root_to), IsOk());
    ASSERT_THAT(SetOverflowIds(rule.overflow_uid, rule.overflow_gid), IsOk());
    ASSERT_THAT(StartDcfs(), IsOk());
    for (const std::string &dir :
         {absl::StrCat(source_, "/native"), absl::StrCat(mnt_, "/dcfs")}) {
      SCOPED_TRACE(dir);
      ASSERT_OK_AND_ASSIGN(Moved moved, ListAndReadLink(dir));
      EXPECT_EQ(moved.listing, rule.listing_moves);
      EXPECT_EQ(moved.readlink, rule.readlink_moves);
    }
    ASSERT_THAT(End(), IsOk());
  }
}

// The ids that a stat shows for an owner and a group that have no mapping are
// two settings. After a change of them dcfs shows the new ones at once, as
// natively, whether it ran at the change or not, and gives such an object no
// access time still.
TEST_F(MountRuleTest, AnUnmappedOwnerFollowsAChangeOfTheIdsShownForIt) {
  constexpr RuleCase kNobodys = {
      .name = "nobody's", .owner = kUnmapped, .group = kUnmapped};
  auto owners = [](const std::string &root) -> absl::StatusOr<std::string> {
    std::string shown;
    for (std::string_view name : {"/dcfs", "/dcfs/link"}) {
      ASSIGN_OR_RETURN(struct stat st,
                       BackingFstatat(DirFd::kCwd, absl::StrCat(root, name),
                                      AT_SYMLINK_NOFOLLOW));
      absl::StrAppend(&shown, st.st_uid, ":", st.st_gid, " ");
    }
    return shown;
  };
  for (bool running : {true, false}) {
    SCOPED_TRACE(running);
    ASSERT_THAT(Begin(), IsOk());
    ASSERT_THAT(MakeDirectory(kNobodys, "/native"), IsOk());
    ASSERT_THAT(MakeDirectory(kNobodys, "/dcfs"), IsOk());
    ASSERT_THAT(MountDisk(MOUNT_ATTR_RELATIME, kMappedTo), IsOk());
    ASSERT_THAT(StartDcfs(), IsOk());
    std::string last;
    for (auto [uid, gid] :
         {std::pair(kDefaultOverflowId, kDefaultOverflowId),
          std::pair(kOtherOverflowUid, kDefaultOverflowId),
          std::pair(kOtherOverflowUid, kOtherOverflowGid),
          std::pair(kDefaultOverflowId, kDefaultOverflowId)}) {
      SCOPED_TRACE(absl::StrCat(uid, ":", gid));
      if (!running) ASSERT_THAT(StopDcfs(), IsOk());
      ASSERT_THAT(SetOverflowIds(uid, gid), IsOk());
      if (!running) ASSERT_THAT(StartDcfs(), IsOk());
      ASSERT_OK_AND_ASSIGN(std::string native, owners(source_));
      ASSERT_NE(native, last) << "the change shows nothing";
      EXPECT_THAT(owners(mnt_), IsOkAndHolds(native));
      last = native;
      for (const std::string &dir :
           {absl::StrCat(source_, "/native"), absl::StrCat(mnt_, "/dcfs")}) {
        SCOPED_TRACE(dir);
        ASSERT_OK_AND_ASSIGN(Moved moved, ListAndReadLink(dir));
        EXPECT_EQ(moved.listing, false);
        EXPECT_EQ(moved.readlink, false);
      }
    }
    ASSERT_THAT(End(), IsOk());
  }
}

// A listing by a descriptor with O_NOATIME leaves the access time alone,
// whether the open gave it the flag or F_SETFL. Who may set it, the kernel has
// asked before (fs/namei.c:may_open, fs/fcntl.c:setfl, Linux v6.18).
// No proof: crux-llvm was tried, and shows that dcfs goes by the flags of the
// request (tools/parser_proof, stamp_listing and list_*), and not that the
// kernel sends those that the descriptor has then.
TEST_F(MountRuleTest, AListingWithoutAccessTimeStampsAsNatively) {
  ASSERT_THAT(Begin(), IsOk());
  ASSERT_THAT(MountDisk(MOUNT_ATTR_STRICTATIME), IsOk());
  ASSERT_THAT(StartDcfs(), IsOk());
  for (const std::string &dir :
       {absl::StrCat(source_, "/native"), absl::StrCat(mnt_, "/dcfs")}) {
    SCOPED_TRACE(dir);
    EXPECT_THAT(ListingsThatMove(dir), IsOkAndHolds("+--+"));
  }
}

// Under strictatime each part of a listing moves the access time, the last and
// empty one too; under relatime the first, and one after a change.
TEST_F(MountRuleTest, EachPartOfAListingStampsAsNatively) {
  for (bool strict : {false, true}) {
    ASSERT_THAT(Begin(), IsOk());
    ASSERT_THAT(
        MountDisk(strict ? MOUNT_ATTR_STRICTATIME : MOUNT_ATTR_RELATIME),
        IsOk());
    ASSERT_THAT(StartDcfs(), IsOk());
    for (const std::string &dir :
         {absl::StrCat(source_, "/native"), absl::StrCat(mnt_, "/dcfs")}) {
      SCOPED_TRACE(absl::StrCat(dir, ", strict ", strict));
      ASSERT_OK_AND_ASSIGN(std::string moved, PartsThatMove(dir));
      ASSERT_GE(moved.size(), 4) << "too few parts to tell";
      EXPECT_EQ(moved, strict ? std::string(moved.size(), '+')
                              : absl::StrCat(
                                    "++", std::string(moved.size() - 2, '-')));
    }
    ASSERT_THAT(End(), IsOk());
  }
}

// Under strictatime each read of a symlink moves its access time; under
// relatime the first, and one after a change. A walk through it is a read, and
// one that a descriptor alone still leads to is read as well.
TEST_F(MountRuleTest, EachReadOfASymlinkStampsAsNatively) {
  for (bool strict : {false, true}) {
    for (LinkRead how :
         {LinkRead::kReadlink, LinkRead::kWalk, LinkRead::kRemoved}) {
      SCOPED_TRACE(
          absl::StrCat("strict ", strict, ", way ", static_cast<int>(how)));
      ASSERT_THAT(Begin(), IsOk());
      ASSERT_THAT(MakeDirectory({}, "/native"), IsOk());
      ASSERT_THAT(MakeDirectory({}, "/dcfs"), IsOk());
      ASSERT_THAT(
          MountDisk(strict ? MOUNT_ATTR_STRICTATIME : MOUNT_ATTR_RELATIME),
          IsOk());
      ASSERT_THAT(StartDcfs(), IsOk());
      std::string_view want = strict ? "+++++" : "+--+-";
      EXPECT_THAT(ReadsThatMove(absl::StrCat(source_, "/native"), how,
                                [] { return absl::OkStatus(); }),
                  IsOkAndHolds(want));
      EXPECT_THAT(ReadsThatMove(absl::StrCat(mnt_, "/dcfs"), how,
                                [&]() -> absl::Status {
                                  RETURN_IF_ERROR(StopDcfs());
                                  return StartDcfs();
                                }),
                  IsOkAndHolds(want));
      ASSERT_THAT(End(), IsOk());
    }
  }
}

// A change in d/sub does not move d's access time, also where the kernel has
// dropped the name of d/sub and dcfs opens it by its handle.
TEST_F(MountRuleTest, AnOpenByHandleMovesNoParentsAccessTime) {
  ASSERT_THAT(Begin(), IsOk());
  std::string d = absl::StrCat(disk_, "/d");
  ASSERT_THAT(Mkdir(d), IsOk());
  ASSERT_THAT(Mkdir(absl::StrCat(d, "/sub")), IsOk());
  ASSERT_THAT(MountDisk(MOUNT_ATTR_RELATIME), IsOk());
  ASSERT_THAT(StartDcfs(), IsOk());
  std::string served = absl::StrCat(mnt_, "/d/sub");
  ASSERT_THAT(ListDirectory(served), IsOk());
  ASSERT_OK_AND_ASSIGN(Times before, TimesOf(d));
  // The second start has none of the first's names in the kernel's cache.
  ASSERT_THAT(StopDcfs(), IsOk());
  ASSERT_THAT(DropCachesQuiesced(source_), IsOk());
  ASSERT_THAT(StartDcfs(), IsOk());
  ASSERT_THAT(Mkdir(absl::StrCat(served, "/new")), IsOk());
  ASSERT_OK_AND_ASSIGN(Times after, TimesOf(d));
  EXPECT_EQ(after.atime, before.atime);
}

}  // namespace
}  // namespace dcfs
