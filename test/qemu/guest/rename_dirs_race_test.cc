// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
// Concurrent nested directory renames into each other (row F4115; idea from
// OpenZFS tests/zfs-tests/cmd/rename_dir.c and
// tests/functional/rename_dirs/rename_dirs_001_pos.ksh, rewritten from
// scratch). Runs identically on a native twin directory and through dcfs.
//
// Verdict soundness: no timers or sleeps; every assertion holds under any
// thread schedule or host load. Exact ancestor-into-descendant and ".."
// transitions run deterministically; the concurrent phase checks invariants
// that hold for every interleaving plus barrier-guaranteed move counts.

// No proof: tried formal/dcfs.tla (at most two sibling directories),
// tools/parser_proof/proof_only/harness_rename.cc (single-threaded and
// excludes renaming directories), and tools/kernel_proof/harness_name_calls.cc
// (single requests without concurrent threads); this race crosses the kernel's
// VFS lock_rename, dentry/inode caches, and dcfs's daemon concurrently.

#include <sys/stat.h>  // IWYU pragma: keep (struct stat)

#include <barrier>
#include <cerrno>
#include <cstdint>
#include <memory>
#include <string>
#include <string_view>
#include <thread>
#include <utility>
#include <vector>

#include "absl/container/btree_set.h"
#include "absl/status/status.h"
#include "absl/status/status_macros.h"
#include "absl/status/status_matchers.h"
#include "absl/status/statusor.h"
#include "absl/strings/str_cat.h"
#include "absl/strings/str_format.h"
#include "absl/strings/str_split.h"
#include "bedrock/status.h"
#include "bedrock/syscalls.h"
#include "bedrock/testonly/assert_ok_and_assign.h"
#include "bedrock/testonly/files.h"
#include "gmock/gmock.h"
#include "gtest/gtest.h"
#include "test/qemu/guest/dcfs_mount.h"
#include "test/qemu/guest/guest.h"

namespace dcfs {
namespace {

using ::absl_testing::IsOk;
using ::testing::HasSubstr;
using ::testing::Not;
using ::testing::StartsWith;

// guest/init made /mnt and /cache.
constexpr std::string_view kMnt = "/mnt";
constexpr std::string_view kCacheDb = "/cache/rename_dirs_race.db";
// chosen: enough rounds and ops per round for both movers to collide head-on
// across barriers while finishing quickly under software emulation (TCG).
constexpr int kRounds = 24;
constexpr int kOpsPerRound = 12;
// chosen: drop kernel dentries/inodes four times so lookups and stats hit dcfs.
constexpr int kDropEvery = 6;
// chosen: upper bound on valid tree depth (root/a1/sub2/d1/sub1/f1 is 5).
constexpr int kMaxDepth = 8;
// mover_a, mover_b and observer.
constexpr int kParticipants = 3;

std::string Path(std::string_view dir, std::string_view rel) {
  return absl::StrCat(dir, "/", rel);
}

struct RaceCounts {
  int64_t a_moved = 0;
  int64_t a_enoent = 0;
  int64_t a_einval = 0;
  int64_t a_cycle_einval = 0;
  int64_t a_cycle_enoent = 0;
  int64_t b_moved = 0;
  int64_t b_enoent = 0;
  int64_t b_einval = 0;
  int64_t b_cycle_einval = 0;
  int64_t b_cycle_enoent = 0;
  int64_t observer_ok = 0;
};

absl::StatusOr<absl::btree_set<ino_t>> SetupTree(std::string_view dir) {
  RETURN_IF_ERROR(Mkdir(dir));
  RETURN_IF_ERROR(Mkdir(Path(dir, "d1")));
  RETURN_IF_ERROR(Mkdir(Path(dir, "d1/sub1")));
  RETURN_IF_ERROR(WriteFile(Path(dir, "d1/sub1/f1"), "leaf1\n"));
  RETURN_IF_ERROR(Mkdir(Path(dir, "a1")));
  RETURN_IF_ERROR(Mkdir(Path(dir, "a1/sub2")));
  RETURN_IF_ERROR(WriteFile(Path(dir, "a1/sub2/f2"), "leaf2\n"));

  absl::btree_set<ino_t> expected;
  constexpr std::string_view kPaths[] = {
      "", "d1", "d1/sub1", "d1/sub1/f1", "a1", "a1/sub2", "a1/sub2/f2"};
  for (std::string_view rel : kPaths) {
    std::string full = rel.empty() ? std::string(dir) : Path(dir, rel);
    ASSIGN_OR_RETURN(struct stat st, syscalls::stat(full));
    expected.insert(st.st_ino);
  }
  return expected;
}

struct WalkNode {
  std::string path;
  ino_t parent_ino = 0;
  int depth = 0;
};

absl::Status WalkOneNode(const WalkNode &node, absl::btree_set<ino_t> &seen,
                         std::vector<WalkNode> &stack) {
  if (node.depth > kMaxDepth) {
    return InternalErrorBuilder() << "cycle or runaway depth at " << node.path;
  }
  ASSIGN_OR_RETURN(struct stat st, syscalls::stat(node.path));
  if (!seen.insert(st.st_ino).second) {
    return InternalErrorBuilder()
           << "duplicate or cyclic inode " << st.st_ino << " at " << node.path;
  }
  if (!S_ISDIR(st.st_mode)) return absl::OkStatus();
  if (node.depth > 0) {
    ASSIGN_OR_RETURN(struct stat dotdot, syscalls::stat(Path(node.path, "..")));
    if (dotdot.st_ino != node.parent_ino) {
      return InternalErrorBuilder()
             << node.path << "/.. has ino=" << dotdot.st_ino
             << ", expected parent ino=" << node.parent_ino;
    }
  }
  ASSIGN_OR_RETURN(std::vector<std::string> names, ListDirectory(node.path));
  for (const std::string &name : names) {
    stack.push_back({.path = Path(node.path, name),
                     .parent_ino = st.st_ino,
                     .depth = node.depth + 1});
  }
  return absl::OkStatus();
}

absl::Status WalkTree(std::string_view root, absl::btree_set<ino_t> &seen) {
  std::vector<WalkNode> stack;
  stack.push_back({.path = std::string(root), .parent_ino = 0, .depth = 0});
  while (!stack.empty()) {
    WalkNode node = std::move(stack.back());
    stack.pop_back();
    RETURN_IF_ERROR(WalkOneNode(node, seen, stack));
  }
  return absl::OkStatus();
}

// Walks `dir` while mutators are paused at the round barrier: verifies no
// cycles, consistent ".." parent links, all original inodes intact, and (on
// dcfs) exact agreement with `backing_dir`.
absl::Status CheckTree(std::string_view dir, std::string_view backing_dir,
                       const absl::btree_set<ino_t> &expected) {
  absl::btree_set<ino_t> seen;
  RETURN_IF_ERROR(WalkTree(dir, seen));
  if (seen != expected) {
    return InternalErrorBuilder()
           << "tree inode set mismatch under " << dir << ": saw " << seen.size()
           << " inodes, expected " << expected.size();
  }
  if (!backing_dir.empty()) {
    RETURN_IF_ERROR(CompareTrees(backing_dir, dir));
  }
  return absl::OkStatus();
}

absl::Status RestoreIfNested(const std::string &src, const std::string &dst) {
  absl::Status status = syscalls::rename(src, dst);
  if (status.ok() || StatusToErrno(status) == ENOENT) {
    return absl::OkStatus();
  }
  return status;
}

// Moves either subtree back to top level so every round starts with both `d1`
// and `a1` directly under `dir`.
absl::Status RestoreTopLevel(std::string_view dir) {
  RETURN_IF_ERROR(RestoreIfNested(Path(dir, "a1/sub2/d1"), Path(dir, "d1")));
  return RestoreIfNested(Path(dir, "d1/sub1/a1"), Path(dir, "a1"));
}

// Deterministically verifies ancestor-into-descendant EINVAL, nested subtree
// move, ".." update across drop_caches, and move back.
void CheckNestedRenameSequence(std::string_view side, std::string_view dir,
                               std::string_view backing_dir,
                               const absl::btree_set<ino_t> &expected) {
  SCOPED_TRACE(side);
  ASSERT_OK_AND_ASSIGN(struct stat root_st, syscalls::stat(dir));
  ASSERT_OK_AND_ASSIGN(struct stat sub2_st,
                       syscalls::stat(Path(dir, "a1/sub2")));

  EXPECT_EQ(
      StatusToErrno(syscalls::rename(Path(dir, "d1"), Path(dir, "d1/sub1/d1"))),
      EINVAL);

  ASSERT_THAT(syscalls::rename(Path(dir, "d1"), Path(dir, "a1/sub2/d1")),
              IsOk());
  EXPECT_EQ(StatusToErrno(syscalls::stat(Path(dir, "d1")).status()), ENOENT);
  ASSERT_OK_AND_ASSIGN(struct stat moved_dotdot,
                       syscalls::stat(Path(dir, "a1/sub2/d1/..")));
  EXPECT_EQ(moved_dotdot.st_ino, sub2_st.st_ino);
  EXPECT_THAT(CheckTree(dir, backing_dir, expected), IsOk());

  EXPECT_EQ(StatusToErrno(syscalls::rename(Path(dir, "a1"),
                                           Path(dir, "a1/sub2/d1/sub1/a1"))),
            EINVAL);

  ASSERT_THAT(WriteFile("/proc/sys/vm/drop_caches", "2\n"), IsOk());
  ASSERT_OK_AND_ASSIGN(moved_dotdot,
                       syscalls::stat(Path(dir, "a1/sub2/d1/..")));
  EXPECT_EQ(moved_dotdot.st_ino, sub2_st.st_ino);
  EXPECT_THAT(CheckTree(dir, backing_dir, expected), IsOk());

  ASSERT_THAT(syscalls::rename(Path(dir, "a1/sub2/d1"), Path(dir, "d1")),
              IsOk());
  ASSERT_OK_AND_ASSIGN(struct stat back_dotdot,
                       syscalls::stat(Path(dir, "d1/..")));
  EXPECT_EQ(back_dotdot.st_ino, root_st.st_ino);
  EXPECT_THAT(CheckTree(dir, backing_dir, expected), IsOk());
}

absl::Status TryMove(const std::string &src, const std::string &dst,
                     int64_t &moved, int64_t &enoent, int64_t &einval) {
  absl::Status status = syscalls::rename(src, dst);
  if (status.ok()) {
    ++moved;
    return absl::OkStatus();
  }
  int err = StatusToErrno(status);
  if (err == ENOENT) {
    ++enoent;
    return absl::OkStatus();
  }
  if (err == EINVAL) {
    ++einval;
    return absl::OkStatus();
  }
  return status;
}

absl::Status TryCycle(const std::string &src, const std::string &dst,
                      int64_t &einval, int64_t &enoent) {
  absl::Status status = syscalls::rename(src, dst);
  if (status.ok()) {
    return InternalErrorBuilder()
           << "cycle rename unexpectedly succeeded: " << src << " -> " << dst;
  }
  int err = StatusToErrno(status);
  if (err == EINVAL) {
    ++einval;
    return absl::OkStatus();
  }
  if (err == ENOENT) {
    ++enoent;
    return absl::OkStatus();
  }
  return status;
}

struct MoverPaths {
  std::string own;
  std::string nested;
  std::string deep_dst;
  std::string self_dst;
};

void RunMover(const MoverPaths &paths, std::barrier<> &phase, int64_t &moved,
              int64_t &enoent, int64_t &einval, int64_t &cycle_einval,
              int64_t &cycle_enoent, absl::Status &result) {
  for (int round = 0; round < kRounds; ++round) {
    phase.arrive_and_wait();
    for (int op = 0; op < kOpsPerRound; ++op) {
      result.Update(TryMove(paths.own, paths.nested, moved, enoent, einval));
      // `deep_dst` may succeed if the peer moves the intermediate subtree out
      // between destination lookup and lock_rename; `self_dst` is always under
      // `own` and must never succeed.
      result.Update(TryMove(paths.own, paths.deep_dst, moved, enoent, einval));
      result.Update(
          TryCycle(paths.own, paths.self_dst, cycle_einval, cycle_enoent));
      result.Update(TryMove(paths.nested, paths.own, moved, enoent, einval));
    }
    phase.arrive_and_wait();
    phase.arrive_and_wait();
  }
}

absl::Status ObserveRootOnce(std::string_view dir, RaceCounts &counts) {
  RETURN_IF_ERROR(syscalls::stat(dir).status());
  ASSIGN_OR_RETURN(std::vector<std::string> names, ListDirectory(dir));
  for (const std::string &name : names) {
    if (name != "d1" && name != "a1") {
      return InternalErrorBuilder()
             << "unexpected entry in " << dir << ": " << name;
    }
  }
  ++counts.observer_ok;
  return absl::OkStatus();
}

void RunObserver(std::string_view dir, std::string_view backing_dir,
                 const absl::btree_set<ino_t> &expected, std::barrier<> &phase,
                 RaceCounts &counts, absl::Status &result) {
  for (int round = 0; round < kRounds; ++round) {
    phase.arrive_and_wait();
    for (int op = 0; op < kOpsPerRound; ++op) {
      result.Update(ObserveRootOnce(dir, counts));
    }
    phase.arrive_and_wait();
    if (round % kDropEvery == 0) {
      result.Update(WriteFile("/proc/sys/vm/drop_caches", "2\n"));
    }
    result.Update(CheckTree(dir, backing_dir, expected));
    result.Update(RestoreTopLevel(dir));
    result.Update(CheckTree(dir, backing_dir, expected));
    phase.arrive_and_wait();
  }
}

void RunScenario(std::string_view side, std::string_view dir,
                 std::string_view backing_dir) {
  ASSERT_OK_AND_ASSIGN(absl::btree_set<ino_t> expected, SetupTree(dir));
  CheckNestedRenameSequence(side, dir, backing_dir, expected);

  MoverPaths paths_a = {.own = Path(dir, "d1"),
                        .nested = Path(dir, "a1/sub2/d1"),
                        .deep_dst = Path(dir, "d1/sub1/a1/sub2/d1"),
                        .self_dst = Path(dir, "d1/sub1/d1")};
  MoverPaths paths_b = {.own = Path(dir, "a1"),
                        .nested = Path(dir, "d1/sub1/a1"),
                        .deep_dst = Path(dir, "a1/sub2/d1/sub1/a1"),
                        .self_dst = Path(dir, "a1/sub2/a1")};

  std::barrier<> phase(kParticipants);
  RaceCounts counts;
  absl::Status status_a = absl::OkStatus();
  absl::Status status_b = absl::OkStatus();
  absl::Status status_obs = absl::OkStatus();

  std::thread mover_a([&] {
    RunMover(paths_a, phase, counts.a_moved, counts.a_enoent, counts.a_einval,
             counts.a_cycle_einval, counts.a_cycle_enoent, status_a);
  });
  std::thread mover_b([&] {
    RunMover(paths_b, phase, counts.b_moved, counts.b_enoent, counts.b_einval,
             counts.b_cycle_einval, counts.b_cycle_enoent, status_b);
  });
  std::thread observer([&] {
    RunObserver(dir, backing_dir, expected, phase, counts, status_obs);
  });
  mover_a.join();
  mover_b.join();
  observer.join();

  absl::PrintF(
      "%s race counts: a_moved=%d a_enoent=%d a_einval=%d a_cycle_einval=%d "
      "a_cycle_enoent=%d b_moved=%d b_enoent=%d b_einval=%d b_cycle_einval=%d "
      "b_cycle_enoent=%d obs_ok=%d\n",
      side, counts.a_moved, counts.a_enoent, counts.a_einval,
      counts.a_cycle_einval, counts.a_cycle_enoent, counts.b_moved,
      counts.b_enoent, counts.b_einval, counts.b_cycle_einval,
      counts.b_cycle_enoent, counts.observer_ok);

  EXPECT_THAT(status_a, IsOk()) << side << " mover_a";
  EXPECT_THAT(status_b, IsOk()) << side << " mover_b";
  EXPECT_THAT(status_obs, IsOk()) << side << " observer";

  // Schedule-independent progress guarantees (see file header).
  EXPECT_GE(counts.a_moved + counts.b_moved, kRounds) << side;
  EXPECT_EQ(counts.a_cycle_einval + counts.a_cycle_enoent +
                counts.b_cycle_einval + counts.b_cycle_enoent,
            2 * kRounds * kOpsPerRound)
      << side;
  EXPECT_EQ(counts.observer_ok, kRounds * kOpsPerRound) << side;
}

void ExpectCleanLog(const std::string &log) {
  EXPECT_THAT(log, Not(HasSubstr("out-of-band")));
  for (std::string_view line : absl::StrSplit(log, '\n')) {
    EXPECT_THAT(line, Not(StartsWith("E"))) << log;
  }
}

TEST(RenameDirsRaceTest, NestedDirectoryRenamesKeepTreeConsistentAndAcyclic) {
  std::string src = Path(TestTmp(), "src");
  std::string twin = Path(TestTmp(), "twin");
  ASSERT_THAT(Mkdir(src), IsOk());
  ASSERT_THAT(Mkdir(twin), IsOk());

  RunScenario("native", Path(twin, "case"), "");
  ASSERT_FALSE(::testing::Test::HasFailure()) << "broken native fixture";

  MountSpec spec = {.source = src,
                    .mountpoint = std::string(kMnt),
                    .cache_db = std::string(kCacheDb)};
  ASSERT_OK_AND_ASSIGN(std::unique_ptr<DaemonMount> mount,
                       StartDcfsMount(spec));
  std::string served = Path(kMnt, "case");
  std::string backing = Path(src, "case");
  RunScenario("dcfs", served, backing);

  EXPECT_THAT(CompareTrees(backing, served), IsOk()) << "warm";
  ASSERT_THAT(DropCachesQuiesced(src), IsOk());
  EXPECT_THAT(CompareTrees(backing, served), IsOk()) << "after drop_caches";

  EXPECT_THAT(mount->Unmount(), IsOk());
  ASSERT_OK_AND_ASSIGN(std::string first_log, mount->Log());
  ExpectCleanLog(first_log);

  // Cold restart from the persisted cache database.
  ASSERT_OK_AND_ASSIGN(mount, StartDcfsMount(spec));
  EXPECT_THAT(CompareTrees(backing, served), IsOk()) << "after restart";
  EXPECT_THAT(mount->Unmount(), IsOk());
  ASSERT_OK_AND_ASSIGN(std::string second_log, mount->Log());
  ExpectCleanLog(second_log);
}

}  // namespace
}  // namespace dcfs
