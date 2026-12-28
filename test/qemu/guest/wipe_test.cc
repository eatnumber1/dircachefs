// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
// The cache is a cache: it may be deleted whenever dcfs is stopped, and dcfs
// started again on the empty directory gives programs the answers it gave
// before (dcfs(8), "Wiping the cache of one instance"; cache_facts.txt).
// The harness (forget_harness.h) runs the scenario on a real daemon, stops it
// at each point (SIGTERM, or SIGKILL), deletes the cache or not (the control),
// starts it again and compares every later answer with native's and the
// source's. What a deleted cache is allowed to lose is what the facts file
// names as only here; each fact has a case here that shows its loss exactly,
// so that one whose loss no longer happens turns red.
#include <asm-generic/errno.h>
#include <fcntl.h>
#include <linux/magic.h>
#include <linux/stat.h>
// include-cleaner looks for SEEK_* in <stdio.h>, not <cstdio>.
// NOLINTNEXTLINE(modernize-deprecated-headers): the macros' header
#include <stdio.h>
#include <sys/statfs.h>

#include <array>
#include <cerrno>
#include <cstddef>
#include <memory>
#include <span>
#include <string>
#include <string_view>
#include <tuple>
#include <utility>
#include <vector>

#include "absl/algorithm/container.h"
#include "absl/container/btree_map.h"
#include "absl/container/btree_set.h"
#include "absl/functional/function_ref.h"
#include "absl/log/log.h"
#include "absl/status/status.h"
#include "absl/status/status_macros.h"
#include "absl/status/status_matchers.h"
#include "absl/status/statusor.h"
#include "absl/strings/str_cat.h"
#include "absl/strings/str_join.h"
#include "bedrock/backing_syscalls.h"
#include "bedrock/dirents.h"
#include "bedrock/fd.h"
#include "bedrock/testonly/assert_ok_and_assign.h"
#include "bedrock/testonly/files.h"
#include "dcfs/testonly/forget_list.h"
#include "gmock/gmock.h"
#include "gtest/gtest.h"
#include "test/qemu/guest/coarse_clock.h"
#include "test/qemu/guest/forget_harness.h"
#include "test/qemu/guest/guest.h"
#include "test/qemu/guest/wipe_world.h"

namespace dcfs {
namespace {

using ::absl_testing::IsOk;
using ::testing::IsEmpty;

// The bytes a first read of a directory takes, in the cases of a listing's
// position: ".", ".." and one name (24 bytes each), two names, a few, and most
// of it. Not less: before the first name no position can be lost.
constexpr std::array<size_t, 4> kFirstReadBytes = {72, 96, 200, 400};
constexpr size_t kListBufferBytes = 8192;
// The stat flag that makes a network file system ask: harmless here, and what
// the harness uses.
constexpr int kStatForceSync = 0x2000;

class WipeTest : public testing::Test {
 protected:
  void SetUp() override {
    std::string name =
        testing::UnitTest::GetInstance()->current_test_info()->name();
    absl::c_replace(name, '/', '_');
    work_ = absl::StrCat(TestTmp(), "/wipe_", name);
    ASSERT_THAT(MakeDirectory(work_), IsOk());
  }

  std::string work_;
};

// ---- The scenario, at every point ----

using PointAndStop = std::tuple<int, StopHow>;

class WipeAtEveryPoint : public WipeTest,
                         public testing::WithParamInterface<PointAndStop> {};

// NOLINTNEXTLINE(misc-override-with-different-visibility): gtest macro code
TEST_P(WipeAtEveryPoint, TheCacheDeletedAndTheControlGiveNativeAnswers) {
  auto [point, how] = GetParam();
  ForgetHarness harness(
      work_,
      HarnessOptions{.drop_caches = true, .forgettable = {}, .kept = {}});
  std::vector<WhileStopped> all = {WhileStopped::kNothing,
                                   WhileStopped::kCacheDeleted};
  // A killed daemon has left no such mark.
  if (how == StopHow::kInOrder) {
    all.push_back(WhileStopped::kCleanShutdownForgotten);
  }
  for (WhileStopped meanwhile : all) {
    ASSERT_OK_AND_ASSIGN(RunReport report,
                         harness.RunRestartAt(point, how, meanwhile));
    EXPECT_THAT(report.mismatches, IsEmpty())
        << ForgetHarness::Describe(point, report);
  }
}

// NOLINTNEXTLINE(modernize-type-traits): gtest macro expansion.
INSTANTIATE_TEST_SUITE_P(
    Points, WipeAtEveryPoint,
    testing::Combine(testing::Range(0, kScenarioSteps + 1),
                     testing::Values(StopHow::kInOrder, StopHow::kKilled)),
    [](const testing::TestParamInfo<PointAndStop> &chosen) {
      return absl::StrCat(
          "Point", std::get<0>(chosen.param),
          std::get<1>(chosen.param) == StopHow::kKilled ? "Killed" : "InOrder");
    });

// ---- What a deleted cache loses, case by case ----

std::string AtimeOf(const std::string &path) {
  absl::StatusOr<struct statx> x = BackingStatx(
      DirFd::kCwd, path, AT_SYMLINK_NOFOLLOW | kStatForceSync, STATX_ATIME);
  if (!x.ok()) return absl::StrCat(x.status());
  return absl::StrCat(x->stx_atime.tv_sec, ".", x->stx_atime.tv_nsec);
}

absl::StatusOr<std::vector<std::string>> NamesFrom(const FileDescriptor &dir,
                                                   size_t bytes, bool all) {
  std::vector<std::string> names;
  std::vector<char> buf(bytes);
  while (true) {
    ASSIGN_OR_RETURN(ssize_t n, BackingGetdents64(dir, buf.data(), buf.size()));
    if (n == 0) break;
    RETURN_IF_ERROR(ForEachDirentName(
        std::span<const char>(buf).first(static_cast<size_t>(n)),
        [&](std::string_view name) { names.emplace_back(name); }));
    if (!all) break;
  }
  return names;
}

class WipePinTest : public WipeTest {
 protected:
  absl::StatusOr<std::unique_ptr<WipeWorld>> World(
      bool wipe,
      absl::FunctionRef<absl::Status(const std::string &dir)> make_source =
          MakePlainSource) {
    std::string dir = absl::StrCat(work_, "/pin", wipe ? "w" : "c");
    RETURN_IF_ERROR(MakeDirectory(dir));
    RETURN_IF_ERROR(make_source(dir));
    return WipeWorld::Create(dir, absl::StrCat(dir, "/src"));
  }

 private:
  static absl::Status MakePlainSource(const std::string &dir) {
    return MakeDirectory(absl::StrCat(dir, "/src"));
  }
};

// A tmpfs of its own at `dir`/src.
absl::Status MakeTmpfsSource(const std::string &dir) {
  std::string src = absl::StrCat(dir, "/src");
  RETURN_IF_ERROR(MakeDirectory(src));
  return BackingMount("tmpfs", src, "tmpfs", 0, nullptr);
}

// H1 (inodes.id, inodes.fuse_gen): where dcfs makes the numbers of a file
// itself, as on tmpfs, a file handle taken before opens by handle after a
// restart that keeps the cache, and is ESTALE after one that deleted it. Where
// they are the filesystem's own, it opens (handles_after_wipe_test).
TEST_F(WipePinTest, H1AFileHandleOnTmpfsIsStaleAfterTheCacheIsDeleted) {
  absl::btree_map<bool, std::pair<int, int>> opens;  // by wipe: before, after
  for (bool wipe : {false, true}) {
    ASSERT_OK_AND_ASSIGN(std::unique_ptr<WipeWorld> world,
                         World(wipe, MakeTmpfsSource));
    ASSERT_THAT(WriteStringToFile(world->Mount("f"), "data"), IsOk());
    ASSERT_OK_AND_ASSIGN(Handle handle, Handle::Of(world->Mount("f")));
    int before = handle.OpenOn(world->Mount());
    ASSERT_THAT(world->Restart(StopHow::kInOrder, wipe), IsOk());
    opens[wipe] = {before, handle.OpenOn(world->Mount())};
  }
  EXPECT_EQ(opens[false], std::make_pair(0, 0)) << "the control";
  EXPECT_EQ(opens[true], std::make_pair(0, ESTALE)) << "the cache deleted";
}

// H1b (subvolumes.id, subvolumes.fuse_gen of a placeholder): a handle of a
// snapshot's placeholder still finds it after a restart that keeps the cache
// (the open of what it finds is refused, as of any stub), and is ESTALE after
// one that deleted it. btrfs alone has placeholders.
TEST_F(WipePinTest, H1bAPlaceholdersHandleIsStaleAfterTheCacheIsDeleted) {
  ASSERT_OK_AND_ASSIGN(FileDescriptor disk,
                       BackingOpenat(DirFd::kCwd, work_, O_RDONLY));
  ASSERT_OK_AND_ASSIGN(struct statfs fs, BackingFstatfs(disk));
  if (!std::cmp_equal(fs.f_type, BTRFS_SUPER_MAGIC)) {
    GTEST_SKIP() << "needs btrfs subvolumes";
  }
  absl::btree_map<bool, std::pair<int, int>> opens;  // by wipe: before, after
  for (bool wipe : {false, true}) {
    ASSERT_OK_AND_ASSIGN(std::unique_ptr<WipeWorld> world,
                         World(wipe, MakeSourceWithPlaceholders));
    ASSERT_OK_AND_ASSIGN(Handle handle, Handle::Of(world->Mount("s1/n")));
    int before = handle.OpenOn(world->Mount());
    ASSERT_THAT(world->Restart(StopHow::kInOrder, wipe), IsOk());
    opens[wipe] = {before, handle.OpenOn(world->Mount())};
  }
  EXPECT_EQ(opens[false], std::make_pair(EOPNOTSUPP, EOPNOTSUPP))
      << "the control";
  EXPECT_EQ(opens[true], std::make_pair(EOPNOTSUPP, ESTALE))
      << "the cache deleted";
}

// H2 (inodes.atime of directories and symlinks, allowed): the access time that
// dcfs stamped for a listed directory is kept by a restart and goes with a
// deleted cache, which shows the source's own.
TEST_F(WipePinTest, H2TheStampedAccessTimeOfADirectoryGoesWithTheCache) {
  // The access time of the directory, as the mount and the source show it.
  struct Looks {
    std::string mount_before;
    std::string source_before;
    std::string mount_after;
    std::string source_after;
    std::string mount_listed_again;
  };
  absl::btree_map<bool, Looks> seen;
  for (bool wipe : {false, true}) {
    ASSERT_OK_AND_ASSIGN(std::unique_ptr<WipeWorld> world, World(wipe));
    ASSERT_THAT(MakeDirectory(world->Mount("d")), IsOk());
    ASSERT_THAT(WriteStringToFile(world->Mount("d/a"), "a"), IsOk());
    auto list = [&]() -> absl::Status {
      ASSIGN_OR_RETURN(FileDescriptor dir,
                       BackingOpenat(DirFd::kCwd, world->Mount("d"),
                                     O_RDONLY | O_DIRECTORY));
      return NamesFrom(dir, kListBufferBytes, true).status();
    };
    // The stamp is later than every time the directory got from its making, so
    // relatime stamps this listing, and of the control's not the next.
    ASSERT_THAT(WaitOutEveryStamp(), IsOk());
    ASSERT_THAT(list(), IsOk());
    Looks looks;
    looks.mount_before = AtimeOf(world->Mount("d"));
    looks.source_before = AtimeOf(world->Source("d"));
    ASSERT_THAT(world->Restart(StopHow::kInOrder, wipe), IsOk());
    looks.mount_after = AtimeOf(world->Mount("d"));
    looks.source_after = AtimeOf(world->Source("d"));
    ASSERT_THAT(WaitOutEveryStamp(), IsOk());
    ASSERT_THAT(list(), IsOk());
    looks.mount_listed_again = AtimeOf(world->Mount("d"));
    LOG(INFO) << "PIN H2 wipe=" << wipe << " mount before "
              << looks.mount_before << ", source before " << looks.source_before
              << ", mount after " << looks.mount_after << ", source after "
              << looks.source_after;
    seen[wipe] = looks;
  }
  // before the stop: what dcfs stamped differs from the source's own;
  EXPECT_NE(seen[true].mount_before, seen[true].source_before)
      << "dcfs stamps the directory";
  // the control keeps it; the deleted cache shows the source's own.
  EXPECT_EQ(seen[false].mount_after, seen[false].mount_before) << "the control";
  EXPECT_EQ(seen[true].mount_after, seen[true].source_after)
      << "the cache deleted";
  // and the next listing: the control's time stays, the deleted cache's moves
  // once more (the source's own time is no later than the directory's change).
  EXPECT_EQ(seen[false].mount_listed_again, seen[false].mount_after)
      << "the control, listed again";
  EXPECT_NE(seen[true].mount_listed_again, seen[true].mount_after)
      << "the cache deleted, listed again";
}

// H3 (dentries.rowid): a listing's position kept across a restart, taken after
// several sizes of a first read so that no one offset decides: the control
// goes on with the names that were left; with the cache deleted the same
// position does not go on with them. What is certain is that, and that the
// names it gives are names of the directory. Every other name made is removed
// again, so that the old cache's numbers have gaps and a fresh one's have none:
// then the two differ in whatever order the file system lists (xfs and btrfs
// list a small directory in the order it was made, as dcfs numbered it).
TEST_F(WipePinTest, H3APositionInAListingIsNotKeptByTheCache) {
  constexpr int kNames = 20;
  constexpr int kFirstName = 100;
  absl::btree_map<bool, std::vector<std::vector<std::string>>> rests;
  for (bool wipe : {false, true}) {
    ASSERT_OK_AND_ASSIGN(std::unique_ptr<WipeWorld> world, World(wipe));
    ASSERT_THAT(MakeDirectory(world->Mount("d")), IsOk());
    for (int i = 0; i < kNames; ++i) {
      std::string gap = world->Mount(absl::StrCat("d/g", kFirstName - i));
      ASSERT_THAT(WriteStringToFile(gap, "x"), IsOk());
      ASSERT_THAT(WriteStringToFile(
                      world->Mount(absl::StrCat("d/n", kFirstName - i)), "x"),
                  IsOk());
      ASSERT_THAT(BackingUnlinkat(DirFd::kCwd, gap, 0), IsOk());
    }
    std::vector<off_t> cookies;
    std::vector<std::vector<std::string>> before;
    for (size_t bytes : kFirstReadBytes) {
      ASSERT_OK_AND_ASSIGN(FileDescriptor dir,
                           BackingOpenat(DirFd::kCwd, world->Mount("d"),
                                         O_RDONLY | O_DIRECTORY));
      ASSERT_THAT(NamesFrom(dir, bytes, false), IsOk());
      ASSERT_OK_AND_ASSIGN(off_t cookie, BackingLseek(dir, 0, SEEK_CUR));
      cookies.push_back(cookie);
      ASSERT_OK_AND_ASSIGN(std::vector<std::string> rest,
                           NamesFrom(dir, kListBufferBytes, true));
      before.push_back(rest);
    }
    ASSERT_THAT(world->Restart(StopHow::kInOrder, wipe), IsOk());
    for (size_t i = 0; i < cookies.size(); ++i) {
      ASSERT_OK_AND_ASSIGN(FileDescriptor dir,
                           BackingOpenat(DirFd::kCwd, world->Mount("d"),
                                         O_RDONLY | O_DIRECTORY));
      ASSERT_THAT(BackingLseek(dir, cookies[i], SEEK_SET), IsOk());
      ASSERT_OK_AND_ASSIGN(std::vector<std::string> rest,
                           NamesFrom(dir, kListBufferBytes, true));
      rests[wipe].push_back(rest);
      LOG(INFO) << "PIN H3 wipe=" << wipe << " first read "
                << kFirstReadBytes[i] << " bytes: before ["
                << absl::StrJoin(before[i], ",") << "] after ["
                << absl::StrJoin(rest, ",") << "]";
      if (!wipe) {
        EXPECT_EQ(rest, before[i]) << "the control, first read " << i;
      }
    }
  }
  absl::btree_set<std::string> existing;
  for (int i = 0; i < kNames; ++i) {
    existing.insert(absl::StrCat("n", kFirstName - i));
  }
  ASSERT_EQ(rests[true].size(), rests[false].size());
  for (size_t i = 0; i < rests[true].size(); ++i) {
    EXPECT_NE(rests[true][i], rests[false][i])
        << "the cache deleted, first read " << kFirstReadBytes[i] << " bytes";
    for (const std::string &name : rests[true][i]) {
      EXPECT_TRUE(existing.contains(name)) << name;
    }
  }
}

// H6 (held_inodes, held_mounts): a file held open through a daemon that was
// killed (its passthrough descriptor works with no daemon) is written after
// the new daemon has recorded its size. With the cache kept the new daemon
// knows the held file and shows the size the backing has; with it deleted it
// shows the size it recorded.
TEST_F(WipePinTest, H6AFileHeldThroughAKilledDaemonIsUnknownToANewCache) {
  constexpr std::string_view kHeld = "aaa";
  constexpr std::string_view kMore = "bbbbb";
  constexpr off_t kHeldSize = kHeld.size();
  absl::btree_map<bool, std::vector<off_t>> sizes;
  for (bool wipe : {false, true}) {
    ASSERT_OK_AND_ASSIGN(std::unique_ptr<WipeWorld> world, World(wipe));
    ASSERT_THAT(WriteStringToFile(world->Mount("f"), kHeld), IsOk());
    ASSERT_OK_AND_ASSIGN(FileDescriptor held,
                         BackingOpenat(DirFd::kCwd, world->Mount("f"), O_RDWR));
    ASSERT_THAT(world->Restart(StopHow::kKilled, wipe), IsOk());
    auto size_now = [&]() -> off_t {
      absl::StatusOr<struct statx> x =
          BackingStatx(DirFd::kCwd, world->Mount("f"),
                       AT_SYMLINK_NOFOLLOW | kStatForceSync, STATX_SIZE);
      return x.ok() ? static_cast<off_t>(x->stx_size) : -1;
    };
    sizes[wipe].push_back(size_now());
    absl::StatusOr<size_t> wrote =
        BackingPwrite(held, kMore.data(), kMore.size(), kHeldSize);
    LOG(INFO) << "PIN H6 wipe=" << wipe
              << " write through the old descriptor: " << wrote.status();
    ASSERT_THAT(wrote, IsOk());
    sizes[wipe].push_back(size_now());
  }
  constexpr off_t kGrown = kHeldSize + kMore.size();
  EXPECT_EQ(sizes[false], (std::vector<off_t>{kHeldSize, kGrown}))
      << "the control";
  EXPECT_EQ(sizes[true], (std::vector<off_t>{kHeldSize, kHeldSize}))
      << "the cache deleted";
}

// Each fact of cache_facts.txt has a pinned case here or is named with the
// test that has it: a failed fsync needs a disk that fails a write.
struct NoPin {
  std::string_view fact;
  std::string_view reason;
};
constexpr std::array<NoPin, 3> kNoPin = {{
    {.fact = "H4", .reason = "pinned by //test/qemu:wipe_fault_test"},
    {.fact = "H5", .reason = "pinned by //test/qemu:wipe_fault_test"},
    {.fact = "H7", .reason = "the daemon refuses NFS (row F3184 owes the pin)"},
}};
constexpr std::array<std::string_view, 5> kPinned = {"H1", "H1b", "H2", "H3",
                                                     "H6"};

TEST_F(WipePinTest, EveryFactIsPinnedOrNamedWithItsReason) {
  std::vector<std::string> problems;
  for (const Fact &fact : TheCacheMarks().facts) {
    bool pinned = absl::c_linear_search(kPinned, fact.id);
    bool named = absl::c_any_of(
        kNoPin, [&](const NoPin &no) { return no.fact == fact.id; });
    if (pinned == named) {
      problems.push_back(absl::StrCat(
          fact.id, pinned ? " is pinned and named in kNoPin"
                          : " is neither pinned nor named in kNoPin"));
    }
  }
  EXPECT_THAT(problems, IsEmpty());
}

}  // namespace
}  // namespace dcfs
