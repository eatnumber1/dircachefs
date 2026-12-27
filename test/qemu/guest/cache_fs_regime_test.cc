// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
// A start whose cache database is on a filesystem outside the cache's crash
// contract (formal/cachefs_wal.tla, CrashSound; row F1564) logs a WARNING
// naming it and serves: ext4 mounted data=writeback
// (formal/limitations/cachefs_wal_ext4_writeback.cfg shows the violation),
// and a filesystem the model does not cover, here another dcfs's mount (russ,
// 2026-12-17: "such as recursive dcfs use"). A cache inside the contract logs
// none; the model shows NOCOW btrfs inside it
// (formal/MC_cachefs_wal_btrfs_nocow.cfg), so a btrfs cache logs none either.
// Nor does a cache on a tmpfs, an in-memory cache, which a daemon's crash
// leaves and a reboot empties.

#include <cstdint>
#include <memory>
#include <string>
#include <string_view>
#include <vector>

#include "absl/algorithm/container.h"
#include "absl/status/status_macros.h"
#include "absl/status/status_matchers.h"
#include "absl/status/statusor.h"
#include "absl/strings/match.h"
#include "absl/strings/str_cat.h"
#include "absl/strings/str_split.h"
#include "bedrock/backing_syscalls.h"
#include "bedrock/fd.h"
#include "bedrock/testonly/assert_ok_and_assign.h"
#include "bedrock/testonly/files.h"
#include "gmock/gmock.h"
#include "gtest/gtest.h"
#include "test/qemu/guest/dcfs_mount.h"
#include "test/qemu/guest/guest.h"

namespace dcfs {
namespace {

using ::absl_testing::IsOk;
using ::absl_testing::IsOkAndHolds;
using ::testing::Gt;
using ::testing::HasSubstr;
using ::testing::Not;

// guest/init made /mnt.
constexpr std::string_view kMnt = "/mnt";
// What every violation's line contains.
constexpr std::string_view kContract = "crash contract";
// What the start on a new cache database logs, and none after a recorded run.
constexpr std::string_view kFirstStart = "before the cache records anything";

// True if a WARNING line of `log` names `path`: a check that could not run
// (which names the cache database too) shows as one, so a cache inside the
// contract expects none.
bool WarnsAbout(const std::string &log, std::string_view path) {
  std::vector<std::string_view> lines = absl::StrSplit(log, '\n');
  return absl::c_any_of(lines, [&](std::string_view line) {
    return absl::StartsWith(line, "W") && absl::StrContains(line, path);
  });
}

// The ext4 disk vdc mounted with `data` (mount(2)'s data argument) at a
// directory of its own, unmounted when the object goes.
class Ext4Disk {
 public:
  Ext4Disk(const std::string &name, const std::string &data)
      : path_(absl::StrCat(TestTmp(), "/", name)) {
    EXPECT_THAT(Mkdir(path_), IsOk());
    EXPECT_THAT(BackingMount("/dev/vdc", path_, "ext4", 0,
                             data.empty() ? nullptr : data.c_str()),
                IsOk());
  }
  Ext4Disk(const Ext4Disk &) = delete;
  Ext4Disk &operator=(const Ext4Disk &) = delete;
  Ext4Disk(Ext4Disk &&) = delete;
  Ext4Disk &operator=(Ext4Disk &&) = delete;
  ~Ext4Disk() { EXPECT_THAT(BackingUmount2(path_, 0), IsOk()); }
  const std::string &path() const { return path_; }

 private:
  std::string path_;
};

// sysfs's /sys/dev/block hidden under an empty tmpfs, for the object's life:
// what ext4's device name is read from is then not there.
class BlockDevicesHidden {
 public:
  BlockDevicesHidden() {
    EXPECT_THAT(BackingMount("tmpfs", kPath, "tmpfs", 0, nullptr), IsOk());
  }
  BlockDevicesHidden(const BlockDevicesHidden &) = delete;
  BlockDevicesHidden &operator=(const BlockDevicesHidden &) = delete;
  BlockDevicesHidden(BlockDevicesHidden &&) = delete;
  BlockDevicesHidden &operator=(BlockDevicesHidden &&) = delete;
  ~BlockDevicesHidden() { EXPECT_THAT(BackingUmount2(kPath, 0), IsOk()); }

 private:
  static constexpr std::string_view kPath = "/sys/dev/block";
};

// A dcfs over a fresh SOURCE with its cache database `cache_db` (its
// directory made), started, its log, and stopped. The log is read before the
// stop, which adds lines of its own.
absl::StatusOr<std::string> StartAndLog(const std::string &name,
                                        const std::string &cache_db) {
  std::string src = absl::StrCat(TestTmp(), "/src_", name);
  RETURN_IF_ERROR(Mkdir(src));
  ASSIGN_OR_RETURN(std::unique_ptr<DaemonMount> mount,
                   StartDcfsMount({.source = src,
                                   .mountpoint = std::string(kMnt),
                                   .cache_db = cache_db,
                                   .flags = {"stderrthreshold=0"}}));
  ASSIGN_OR_RETURN(std::string log, mount->Log());
  RETURN_IF_ERROR(mount->Unmount());
  return log;
}

TEST(CacheFsRegimeTest, AnExt4CacheInTheDefaultModeLogsNoWarning) {
  Ext4Disk disk("ext4_default", "");
  std::string db = absl::StrCat(disk.path(), "/c.db");
  ASSERT_OK_AND_ASSIGN(std::string log, StartAndLog("ext4", db));
  EXPECT_FALSE(WarnsAbout(log, db)) << log;
}

// TestTmp is a btrfs: a copy-on-write cache.
TEST(CacheFsRegimeTest, ABtrfsCacheLogsNoWarning) {
  std::string dir = absl::StrCat(TestTmp(), "/cow_cache");
  ASSERT_THAT(Mkdir(dir), IsOk());
  std::string db = absl::StrCat(dir, "/c.db");
  ASSERT_OK_AND_ASSIGN(std::string log, StartAndLog("btrfs_cow", db));
  EXPECT_FALSE(WarnsAbout(log, db)) << log;
}

// An in-memory cache (docs/manual.md, "An in-memory cache"): a tmpfs keeps the
// database through the death of the daemon, so the next start is warm and
// answers with no read of the disk. A reboot empties it (here a new tmpfs in
// its place), so the next start is a first one, and serves what the source has
// by then.
TEST(CacheFsRegimeTest, ACacheOnATmpfsOutlivesTheDaemonAndNotAReboot) {
  Ext4Disk disk("tmpfs_cache_source", "");
  std::string src = absl::StrCat(disk.path(), "/src");
  ASSERT_THAT(Mkdir(src), IsOk());
  ASSERT_THAT(Mkdir(absl::StrCat(src, "/dir")), IsOk());
  ASSERT_THAT(WriteFile(absl::StrCat(src, "/dir/a"), "alpha"), IsOk());
  std::string dir = absl::StrCat(TestTmp(), "/in_memory");
  ASSERT_THAT(Mkdir(dir), IsOk());
  auto mount_tmpfs = [&dir] {
    return BackingMount("tmpfs", dir, "tmpfs", 0, "size=16m,mode=0700");
  };
  ASSERT_THAT(mount_tmpfs(), IsOk());
  std::string db = absl::StrCat(dir, "/c.db");
  MountSpec spec = {.source = src,
                    .mountpoint = std::string(kMnt),
                    .cache_db = db,
                    .flags = {"stderrthreshold=0"}};

  ASSERT_OK_AND_ASSIGN(std::unique_ptr<DaemonMount> mount,
                       StartDcfsMount(spec));
  ASSERT_OK_AND_ASSIGN(std::string log, mount->Log());
  EXPECT_FALSE(WarnsAbout(log, db)) << log;
  EXPECT_THAT(ListTree(kMnt), IsOk());
  ASSERT_THAT(mount->Crash(), IsOk());

  ASSERT_OK_AND_ASSIGN(mount, StartDcfsMount(spec));
  ASSERT_OK_AND_ASSIGN(log, mount->Log());
  EXPECT_THAT(log, HasSubstr("recovery: the last run ended uncleanly"));
  EXPECT_THAT(log, Not(HasSubstr(kFirstStart)));
  ASSERT_THAT(DropCachesQuiesced(src), IsOk());
  ASSERT_OK_AND_ASSIGN(uint64_t before, CostCgroupReadRequests("vdc"));
  EXPECT_THAT(ListTree(kMnt), IsOk());
  EXPECT_THAT(CostCgroupReadRequests("vdc"), IsOkAndHolds(before));
  // The counter sees a read.
  EXPECT_THAT(CompareTrees(src, kMnt), IsOk());
  EXPECT_THAT(CostCgroupReadRequests("vdc"), IsOkAndHolds(Gt(before)));
  ASSERT_THAT(mount->Crash(), IsOk());

  ASSERT_THAT(BackingUmount2(dir, 0), IsOk());
  ASSERT_THAT(WriteFile(absl::StrCat(src, "/dir/b"), "beta"), IsOk());
  ASSERT_THAT(mount_tmpfs(), IsOk());
  ASSERT_OK_AND_ASSIGN(mount, StartDcfsMount(spec));
  ASSERT_OK_AND_ASSIGN(log, mount->Log());
  EXPECT_THAT(log, HasSubstr(kFirstStart));
  EXPECT_THAT(CompareTrees(src, kMnt), IsOk());
  EXPECT_THAT(mount->Unmount(), IsOk());
  EXPECT_THAT(BackingUmount2(dir, 0), IsOk());
}

// A check that cannot run does not stop the start: it says so, and dcfs
// serves.
TEST(CacheFsRegimeTest, ACheckThatCannotRunWarnsAndTheStartGoesOn) {
  Ext4Disk disk("ext4_unreadable", "");
  std::string db = absl::StrCat(disk.path(), "/unreadable.db");
  BlockDevicesHidden hidden;
  ASSERT_OK_AND_ASSIGN(std::string log, StartAndLog("ext4_unreadable", db));
  EXPECT_TRUE(absl::StrContains(
      log, absl::StrCat("could not tell whether the filesystem of the cache "
                        "database ",
                        db, " keeps the cache's crash contract")))
      << log;
}

TEST(CacheFsRegimeTest, AnExt4MountedDataWritebackWarns) {
  Ext4Disk disk("ext4_writeback", "data=writeback");
  ASSERT_OK_AND_ASSIGN(
      std::string log,
      StartAndLog("ext4_wb", absl::StrCat(disk.path(), "/wb.db")));
  EXPECT_TRUE(absl::StrContains(log, "mounted data=writeback")) << log;
  EXPECT_TRUE(absl::StrContains(log, kContract)) << log;
  EXPECT_TRUE(absl::StrContains(log, "torn or stale cache database")) << log;
  EXPECT_TRUE(absl::StrContains(log, "data=ordered")) << log;
}

// The filesystem the model does not cover is another dcfs's mount: the
// cache of an outer dcfs lives in an inner one (FUSE's f_type). The outer
// warns, names the type, and runs: it lists, writes through to its backing,
// stops clean, and starts warm again on the same cache, whose SQLite WAL
// and locks work over the inner mount. The outer stops
// before the inner, whose mount holds the outer's cache.
TEST(CacheFsRegimeTest, ACacheOnAnotherDcfsWarnsAndRuns) {
  std::string outer_src = absl::StrCat(TestTmp(), "/outer_src");
  ASSERT_THAT(Mkdir(outer_src), IsOk());
  ASSERT_THAT(Mkdir(absl::StrCat(outer_src, "/dir")), IsOk());
  ASSERT_THAT(WriteFile(absl::StrCat(outer_src, "/dir/a"), "alpha"), IsOk());
  std::string inner_src = absl::StrCat(TestTmp(), "/inner_src");
  std::string inner_mnt = absl::StrCat(TestTmp(), "/inner_mnt");
  ASSERT_THAT(Mkdir(inner_src), IsOk());
  ASSERT_THAT(Mkdir(inner_mnt), IsOk());
  ASSERT_OK_AND_ASSIGN(
      std::unique_ptr<DaemonMount> inner,
      StartDcfsMount({.source = inner_src,
                      .mountpoint = inner_mnt,
                      .cache_db = absl::StrCat(TestTmp(), "/inner.db"),
                      .flags = {"stderrthreshold=0"}}));
  std::string outer_db = absl::StrCat(inner_mnt, "/outer.db");
  MountSpec outer_spec = {.source = outer_src,
                          .mountpoint = std::string(kMnt),
                          .cache_db = outer_db,
                          .flags = {"stderrthreshold=0"}};

  ASSERT_OK_AND_ASSIGN(std::unique_ptr<DaemonMount> outer,
                       StartDcfsMount(outer_spec));
  ASSERT_OK_AND_ASSIGN(std::string log, outer->Log());
  EXPECT_TRUE(
      absl::StrContains(log, absl::StrCat("the cache database ", outer_db,
                                          " is on a filesystem of "
                                          "type fuse")))
      << log;
  EXPECT_TRUE(absl::StrContains(log, "does not cover")) << log;
  EXPECT_THAT(CompareTrees(outer_src, kMnt), IsOk());
  ASSERT_THAT(WriteFile(absl::StrCat(kMnt, "/dir/b"), "beta"), IsOk());
  EXPECT_THAT(CompareTrees(outer_src, kMnt), IsOk());
  ASSERT_THAT(BackingFstatat(DirFd::kCwd, absl::StrCat(outer_src, "/dir/b")),
              IsOk());
  ASSERT_THAT(outer->Unmount(), IsOk());

  ASSERT_OK_AND_ASSIGN(outer, StartDcfsMount(outer_spec));
  ASSERT_OK_AND_ASSIGN(log, outer->Log());
  EXPECT_TRUE(absl::StrContains(log, "recovery: the last run ended cleanly"))
      << log;
  EXPECT_THAT(CompareTrees(outer_src, kMnt), IsOk());
  EXPECT_THAT(outer->Unmount(), IsOk());
  EXPECT_THAT(inner->Unmount(), IsOk());
}

}  // namespace
}  // namespace dcfs
