// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
// The cache is a cache: it may be deleted whenever dcfs is stopped, and dcfs
// started again on the empty directory gives programs the answers it gave
// before (README.md, "Wiping the cache of one instance"; cache_facts.txt).
// The harness (forget_harness.h) runs the scenario on a real daemon, stops it
// at each point (SIGTERM, or SIGKILL), deletes the cache or not (the control),
// starts it again and compares every later answer with native's and the
// source's. What a deleted cache is allowed to lose is what the facts file
// names as only here; each fact has a case here that shows its loss exactly,
// so that one whose loss no longer happens turns red.
#include <asm-generic/errno.h>
#include <fcntl.h>
#include <linux/stat.h>
// include-cleaner looks for SEEK_* in <stdio.h>, not <cstdio>.
// NOLINTNEXTLINE(modernize-deprecated-headers): the macros' header
#include <stdio.h>
#include <sys/wait.h>

#include <array>
#include <cerrno>
#include <csignal>
#include <cstddef>
#include <memory>
#include <span>
#include <string>
#include <string_view>
#include <tuple>
#include <utility>
#include <vector>

#include "absl/algorithm/container.h"
#include "absl/base/nullability.h"
#include "absl/container/btree_map.h"
#include "absl/container/btree_set.h"
#include "absl/container/fixed_array.h"
#include "absl/log/log.h"
#include "absl/status/status.h"
#include "absl/status/status_macros.h"
#include "absl/status/status_matchers.h"
#include "absl/status/statusor.h"
#include "absl/strings/str_cat.h"
#include "absl/strings/str_join.h"
#include "dcfs/backing_syscalls.h"
#include "dcfs/dirents.h"
#include "dcfs/fd.h"
#include "dcfs/status.h"
#include "dcfs/syscalls_process.h"
#include "dcfs/testonly/assert_ok_and_assign.h"
#include "dcfs/testonly/files.h"
#include "dcfs/testonly/forget_list.h"
#include "dcfs/testonly/process.h"
#include "gmock/gmock.h"
#include "gtest/gtest.h"
#include "test/qemu/guest/coarse_clock.h"
#include "test/qemu/guest/daemon_costs.h"
#include "test/qemu/guest/forget_harness.h"
#include "test/qemu/guest/guest.h"

namespace dcfs {
namespace {

using ::absl_testing::IsOk;
using ::testing::IsEmpty;

// The bytes a first read of a directory takes, in the cases of a listing's
// position: one record or two, a few, and most of it.
constexpr std::array<size_t, 4> kFirstReadBytes = {48, 96, 200, 400};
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
  for (bool wipe : {false, true}) {
    ASSERT_OK_AND_ASSIGN(RunReport report, harness.RunWipeAt(point, how, wipe));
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

// A real daemon on a source, which can be stopped, have its cache deleted, and
// be started again.
class PinWorld {
 public:
  static absl::StatusOr<std::unique_ptr<PinWorld>> Create(
      const std::string &dir) {
    RETURN_IF_ERROR(MakeDirectory(dir));
    RETURN_IF_ERROR(MakeDirectory(absl::StrCat(dir, "/src")));
    RETURN_IF_ERROR(MakeDirectory(absl::StrCat(dir, "/mnt")));
    std::unique_ptr<PinWorld> world(new PinWorld(dir));
    RETURN_IF_ERROR(world->StartDaemon());
    return world;
  }

  std::string Source(std::string_view rel = "") const {
    return absl::StrCat(dir_, "/src", rel.empty() ? "" : "/", rel);
  }
  std::string Mount(std::string_view rel = "") const {
    return absl::StrCat(dir_, "/mnt", rel.empty() ? "" : "/", rel);
  }

  // Stops the daemon, deletes the cache if `wipe`, starts it again. In order
  // (SIGTERM) the daemon has ended every release first, so the test holds
  // nothing open; killed (SIGKILL) it may hold files open.
  absl::Status Restart(StopHow how, bool wipe) {
    if (how == StopHow::kKilled) {
      RETURN_IF_ERROR(mount_->Crash());
    } else {
      ASSIGN_OR_RETURN(pid_t pid, mount_->Running());
      RETURN_IF_ERROR(WaitForReleases(
          {.counters = Counters(), .mount = Mount(), .pid = pid}));
      RETURN_IF_ERROR(syscalls::kill(pid, SIGTERM));
      ASSIGN_OR_RETURN(int wait_status, mount_->Reap());
      if (!WIFEXITED(wait_status) || WEXITSTATUS(wait_status) != 0) {
        return InternalErrorBuilder()
               << "the daemon ended with wait status " << wait_status;
      }
      RETURN_IF_ERROR(RunCommand({"/bin/umount", "-l", Mount()}));
    }
    if (wipe) {
      for (std::string_view suffix : {"", "-wal", "-shm"}) {
        absl::Status removed = BackingUnlinkat(
            DirFd::Cwd(), absl::StrCat(dir_, "/cache.db", suffix), 0);
        if (!removed.ok() && !absl::IsNotFound(removed)) return removed;
      }
    }
    return StartDaemon();
  }

 private:
  explicit PinWorld(std::string dir) : dir_(std::move(dir)) {}

  std::string Counters() const { return absl::StrCat(dir_, "/counters"); }

  absl::Status StartDaemon() {
    absl::Status removed = BackingUnlinkat(DirFd::Cwd(), Counters(), 0);
    if (!removed.ok() && !absl::IsNotFound(removed)) return removed;
    RETURN_IF_ERROR(CountInto(Counters()));
    ASSIGN_OR_RETURN(
        mount_,
        DcfsMount::Start({.source = Source(),
                          .mountpoint = Mount(),
                          .cache_db = absl::StrCat(dir_, "/cache.db")}));
    return absl::OkStatus();
  }

  std::string dir_;
  absl_nullable std::unique_ptr<DcfsMount> mount_;
};

std::string AtimeOf(const std::string &path) {
  absl::StatusOr<struct statx> x = BackingStatx(
      DirFd::Cwd(), path, AT_SYMLINK_NOFOLLOW | kStatForceSync, STATX_ATIME);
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
  absl::StatusOr<std::unique_ptr<PinWorld>> World(bool wipe) {
    return PinWorld::Create(absl::StrCat(work_, "/pin", wipe ? "w" : "c"));
  }
};

// H1 (inodes.id, inodes.fuse_gen): a file handle taken before opens by handle
// after a restart that keeps the cache, and is ESTALE after one that deleted
// it.
TEST_F(WipePinTest, H1AFileHandleIsStaleAfterTheCacheIsDeleted) {
  constexpr size_t kMaxHandleBytes = 128;
  absl::btree_map<bool, std::pair<int, int>> opens;  // by wipe: before, after
  for (bool wipe : {false, true}) {
    ASSERT_OK_AND_ASSIGN(std::unique_ptr<PinWorld> world, World(wipe));
    ASSERT_THAT(WriteStringToFile(world->Mount("f"), "data"), IsOk());
    absl::FixedArray<unsigned char> storage(sizeof(file_handle) +
                                            kMaxHandleBytes);
    auto *absl_nonnull handle = reinterpret_cast<file_handle *>(storage.data());
    handle->handle_bytes = kMaxHandleBytes;
    int mount_id = 0;
    ASSERT_THAT(BackingNameToHandleAt(DirFd::Cwd(), world->Mount("f"), *handle,
                                      mount_id),
                IsOk());
    auto open_it = [&]() -> int {
      absl::StatusOr<FileDescriptor> root =
          BackingOpenat(DirFd::Cwd(), world->Mount(), O_RDONLY | O_DIRECTORY);
      if (!root.ok()) return StatusToErrno(root.status());
      absl::StatusOr<FileDescriptor> opened =
          BackingOpenByHandleAt(*root, *handle, O_RDONLY);
      return opened.ok() ? 0 : StatusToErrno(opened.status());
    };
    int before = open_it();
    ASSERT_THAT(world->Restart(StopHow::kInOrder, wipe), IsOk());
    opens[wipe] = {before, open_it()};
  }
  EXPECT_EQ(opens[false], std::make_pair(0, 0)) << "the control";
  EXPECT_EQ(opens[true], std::make_pair(0, ESTALE)) << "the cache deleted";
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
    ASSERT_OK_AND_ASSIGN(std::unique_ptr<PinWorld> world, World(wipe));
    ASSERT_THAT(MakeDirectory(world->Mount("d")), IsOk());
    ASSERT_THAT(WriteStringToFile(world->Mount("d/a"), "a"), IsOk());
    auto list = [&]() -> absl::Status {
      ASSIGN_OR_RETURN(FileDescriptor dir,
                       BackingOpenat(DirFd::Cwd(), world->Mount("d"),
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
// names it gives are names of the directory.
TEST_F(WipePinTest, H3APositionInAListingIsNotKeptByTheCache) {
  constexpr int kNames = 20;
  constexpr int kFirstName = 100;
  absl::btree_map<bool, std::vector<std::vector<std::string>>> rests;
  for (bool wipe : {false, true}) {
    ASSERT_OK_AND_ASSIGN(std::unique_ptr<PinWorld> world, World(wipe));
    ASSERT_THAT(MakeDirectory(world->Mount("d")), IsOk());
    for (int i = 0; i < kNames; ++i) {
      ASSERT_THAT(WriteStringToFile(
                      world->Mount(absl::StrCat("d/n", kFirstName - i)), "x"),
                  IsOk());
    }
    std::vector<off_t> cookies;
    std::vector<std::vector<std::string>> before;
    for (size_t bytes : kFirstReadBytes) {
      ASSERT_OK_AND_ASSIGN(FileDescriptor dir,
                           BackingOpenat(DirFd::Cwd(), world->Mount("d"),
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
                           BackingOpenat(DirFd::Cwd(), world->Mount("d"),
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
    ASSERT_OK_AND_ASSIGN(std::unique_ptr<PinWorld> world, World(wipe));
    ASSERT_THAT(WriteStringToFile(world->Mount("f"), kHeld), IsOk());
    ASSERT_OK_AND_ASSIGN(
        FileDescriptor held,
        BackingOpenat(DirFd::Cwd(), world->Mount("f"), O_RDWR));
    ASSERT_THAT(world->Restart(StopHow::kKilled, wipe), IsOk());
    auto size_now = [&]() -> off_t {
      absl::StatusOr<struct statx> x =
          BackingStatx(DirFd::Cwd(), world->Mount("f"),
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

// Each fact of cache_facts.txt has a pinned case or is named here with its
// reason and the slice that brings it.
struct NoPin {
  std::string_view fact;
  std::string_view reason;
};
constexpr std::array<NoPin, 3> kNoPin = {{
    {.fact = "H1b",
     .reason = "a snapshot's placeholder needs a btrfs snapshot with a nested "
               "subvolume: the btrfs slice"},
    {.fact = "H4",
     .reason = "a failed fsync needs a disk that fails a write, and an ext4 "
               "without a journal: the slice with a fault disk"},
    {.fact = "H5",
     .reason = "the error an fsync owes needs a failed write too: the slice "
               "with a fault disk"},
}};
constexpr std::array<std::string_view, 4> kPinned = {"H1", "H2", "H3", "H6"};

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
