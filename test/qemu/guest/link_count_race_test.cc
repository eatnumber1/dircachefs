// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
// Link count under rename, unlink, open(O_CREAT|O_APPEND) and stat (row F4115;
// idea from OpenZFS tests/zfs-tests/cmd/rm_lnkcnt_zero_file.c and
// link_count_001.ksh, rewritten from scratch). Runs identically on a native
// twin directory and through dcfs.
//
// Verdict soundness: no timers or sleeps; every assertion holds under any
// thread schedule or host load. Exact open-while-unlinked transitions run
// deterministically, while the concurrent phase checks invariants that hold
// for every interleaving plus pigeonhole and barrier-guaranteed counts.

// No proof: tried formal/gone_rows.tla (sequential on one file),
// formal/dcfs.tla and formal/kcache.tla (omit child link counts), and
// tools/parser_proof and tools/kernel_proof (single requests without
// concurrent threads); this race crosses the kernel's VFS, dentry/inode
// caches, FUSE invalidation and dcfs's daemon concurrently across threads.

#include <fcntl.h>
#include <sys/stat.h>  // IWYU pragma: keep (struct stat)

#include <barrier>
#include <cerrno>
#include <cstddef>
#include <cstdint>
#include <memory>
#include <string>
#include <string_view>
#include <thread>
#include <vector>

#include "absl/status/status.h"
#include "absl/status/status_macros.h"
#include "absl/status/status_matchers.h"
#include "absl/status/statusor.h"
#include "absl/strings/str_cat.h"
#include "absl/strings/str_format.h"
#include "absl/strings/str_split.h"
#include "bedrock/backing_syscalls.h"
#include "bedrock/fd.h"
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
constexpr std::string_view kCacheDb = "/cache/link_count_race.db";
constexpr std::string_view kBaseName = "file";
constexpr std::string_view kMovedName = "moved";
constexpr std::string_view kRecord = "x\n";
// chosen: regular file mode for the raced base file.
constexpr mode_t kFileMode = 0644;
// chosen: enough rounds and ops per round for all four threads to contend
// across barriers while finishing quickly under software emulation (TCG).
constexpr int kRounds = 24;
constexpr int kOpsPerRound = 24;
// chosen: one extra rename per round ensures mover attempts strictly exceed
// initial file + writer opens, guaranteeing mover_enoent > 0 on every schedule.
constexpr int kMoverOpsPerRound = kOpsPerRound + 1;
// chosen: small slot ring so mover and cleaner collide on the same names.
constexpr int kSlots = 8;
// chosen: drop kernel dentries/inodes four times so lookups and stats hit dcfs.
constexpr int kDropEvery = 6;
// Mover, cleaner, writer and observer.
constexpr int kParticipants = 4;

std::string Path(std::string_view dir, std::string_view name) {
  return absl::StrCat(dir, "/", name);
}

std::string SlotPath(std::string_view dir, int slot) {
  return absl::StrFormat("%s/%s.%02d", dir, kBaseName, slot);
}

struct RaceCounts {
  int64_t mover_moved = 0;
  int64_t mover_enoent = 0;
  int64_t cleaner_removed = 0;
  int64_t cleaner_enoent = 0;
  int64_t writer_ok = 0;
  int64_t writer_saw_linked = 0;
  int64_t writer_saw_unlinked = 0;
  int64_t observer_found = 0;
  int64_t observer_enoent = 0;
  int64_t observer_transient_zero = 0;
};

// Checks every entry currently in `dir` while the three mutators are paused at
// the round barrier: every surviving name must have st_nlink == 1 and, when
// `backing_dir` is non-empty, match the backing directory's inode, link count
// and size.
absl::Status CheckQuiescent(std::string_view dir,
                            std::string_view backing_dir) {
  ASSIGN_OR_RETURN(std::vector<std::string> names, ListDirectory(dir));
  for (const std::string &name : names) {
    ASSIGN_OR_RETURN(struct stat st, syscalls::stat(Path(dir, name)));
    if (st.st_nlink != 1) {
      return InternalErrorBuilder() << "quiescent entry " << Path(dir, name)
                                    << " has st_nlink=" << st.st_nlink;
    }
    if (backing_dir.empty()) continue;
    ASSIGN_OR_RETURN(struct stat backing,
                     syscalls::stat(Path(backing_dir, name)));
    if (st.st_ino != backing.st_ino || st.st_nlink != backing.st_nlink ||
        st.st_size != backing.st_size) {
      return InternalErrorBuilder()
             << "entry " << name
             << " differs from backing: dcfs(ino=" << st.st_ino
             << ",nlink=" << st.st_nlink << ",size=" << st.st_size
             << ") vs backing(ino=" << backing.st_ino
             << ",nlink=" << backing.st_nlink << ",size=" << backing.st_size
             << ")";
    }
  }
  return absl::OkStatus();
}

// Verifies the exact rename -> unlink-while-open -> recreate -> drop_caches
// link-count transitions deterministically without relying on scheduling.
void CheckOpenUnlinkedSequence(std::string_view side, std::string_view dir,
                               std::string_view backing_dir) {
  SCOPED_TRACE(side);
  std::string base = Path(dir, kBaseName);
  std::string moved = Path(dir, kMovedName);

  ASSERT_OK_AND_ASSIGN(
      FileDescriptor fd1,
      syscalls::open(base, O_RDWR | O_CREAT | O_APPEND, kFileMode));
  ASSERT_OK_AND_ASSIGN(struct stat st1, BackingFstat(fd1));
  EXPECT_EQ(st1.st_nlink, 1);

  ASSERT_THAT(syscalls::rename(base, moved), IsOk());
  ASSERT_OK_AND_ASSIGN(st1, BackingFstat(fd1));
  EXPECT_EQ(st1.st_nlink, 1);
  EXPECT_EQ(StatusToErrno(syscalls::stat(base).status()), ENOENT);

  ASSERT_THAT(syscalls::unlink(moved), IsOk());
  ASSERT_OK_AND_ASSIGN(st1, BackingFstat(fd1));
  EXPECT_EQ(st1.st_nlink, 0);
  EXPECT_EQ(StatusToErrno(syscalls::stat(moved).status()), ENOENT);

  ASSERT_OK_AND_ASSIGN(
      FileDescriptor fd2,
      syscalls::open(base, O_RDWR | O_CREAT | O_APPEND, kFileMode));
  ASSERT_OK_AND_ASSIGN(size_t w1,
                       BackingWrite(fd1, kRecord.data(), kRecord.size()));
  EXPECT_EQ(w1, kRecord.size());
  ASSERT_OK_AND_ASSIGN(size_t w2,
                       BackingWrite(fd2, kRecord.data(), kRecord.size()));
  EXPECT_EQ(w2, kRecord.size());

  ASSERT_THAT(WriteFile("/proc/sys/vm/drop_caches", "2\n"), IsOk());
  ASSERT_OK_AND_ASSIGN(st1, BackingFstat(fd1));
  ASSERT_OK_AND_ASSIGN(struct stat st2, BackingFstat(fd2));
  ASSERT_OK_AND_ASSIGN(struct stat base_st, syscalls::stat(base));
  EXPECT_EQ(st1.st_nlink, 0);
  EXPECT_EQ(st2.st_nlink, 1);
  EXPECT_NE(st1.st_ino, st2.st_ino);
  EXPECT_EQ(base_st.st_ino, st2.st_ino);
  EXPECT_EQ(base_st.st_nlink, 1);
  EXPECT_THAT(CheckQuiescent(dir, backing_dir), IsOk());

  ASSERT_THAT(fd1.Close(), IsOk());
  ASSERT_OK_AND_ASSIGN(base_st, syscalls::stat(base));
  EXPECT_EQ(base_st.st_ino, st2.st_ino);
  EXPECT_EQ(base_st.st_nlink, 1);
  ASSERT_THAT(fd2.Close(), IsOk());
  ASSERT_THAT(syscalls::unlink(base), IsOk());
}

void RunMover(std::string_view dir, std::barrier<> &phase, RaceCounts &counts,
              absl::Status &result) {
  std::string base = Path(dir, kBaseName);
  for (int round = 0; round < kRounds; ++round) {
    phase.arrive_and_wait();
    for (int op = 0; op < kMoverOpsPerRound; ++op) {
      int slot = ((round * kMoverOpsPerRound) + op) % kSlots;
      absl::Status status = syscalls::rename(base, SlotPath(dir, slot));
      if (status.ok()) {
        ++counts.mover_moved;
      } else if (StatusToErrno(status) == ENOENT) {
        ++counts.mover_enoent;
      } else {
        result.Update(status);
      }
    }
    phase.arrive_and_wait();
    phase.arrive_and_wait();
  }
}

void RunCleaner(std::string_view dir, std::barrier<> &phase, RaceCounts &counts,
                absl::Status &result) {
  for (int round = 0; round < kRounds; ++round) {
    phase.arrive_and_wait();
    for (int op = 0; op < kOpsPerRound; ++op) {
      int slot = ((round * kOpsPerRound) + op) % kSlots;
      absl::Status status = syscalls::unlink(SlotPath(dir, slot));
      if (status.ok()) {
        ++counts.cleaner_removed;
      } else if (StatusToErrno(status) == ENOENT) {
        ++counts.cleaner_enoent;
      } else {
        result.Update(status);
      }
    }
    phase.arrive_and_wait();
    phase.arrive_and_wait();
  }
}

absl::Status WriteOnce(const std::string &base, RaceCounts &counts) {
  ASSIGN_OR_RETURN(
      FileDescriptor fd,
      syscalls::open(base, O_RDWR | O_CREAT | O_APPEND, kFileMode));
  ASSIGN_OR_RETURN(size_t wrote,
                   BackingWrite(fd, kRecord.data(), kRecord.size()));
  if (wrote != kRecord.size()) {
    return InternalErrorBuilder() << "short write on " << base << ": " << wrote;
  }
  ASSIGN_OR_RETURN(struct stat st, BackingFstat(fd));
  if (st.st_nlink > 1) {
    return InternalErrorBuilder()
           << "open fd on " << base << " has st_nlink=" << st.st_nlink;
  }
  if (st.st_nlink == 0) {
    ++counts.writer_saw_unlinked;
  } else {
    ++counts.writer_saw_linked;
  }
  RETURN_IF_ERROR(fd.Close());
  ++counts.writer_ok;
  return absl::OkStatus();
}

void RunWriter(std::string_view dir, std::barrier<> &phase, RaceCounts &counts,
               absl::Status &result) {
  std::string base = Path(dir, kBaseName);
  for (int round = 0; round < kRounds; ++round) {
    phase.arrive_and_wait();
    for (int op = 0; op < kOpsPerRound; ++op) {
      result.Update(WriteOnce(base, counts));
    }
    phase.arrive_and_wait();
    phase.arrive_and_wait();
  }
}

absl::Status ObserveOnce(const std::string &base, RaceCounts &counts) {
  absl::StatusOr<struct stat> st = syscalls::stat(base);
  if (!st.ok()) {
    if (StatusToErrno(st.status()) == ENOENT) {
      ++counts.observer_enoent;
      return absl::OkStatus();
    }
    return st.status();
  }
  ++counts.observer_found;
  if (st->st_nlink > 1) {
    return InternalErrorBuilder()
           << "stat(" << base << ") saw st_nlink=" << st->st_nlink;
  }
  if (st->st_nlink == 0) {
    ++counts.observer_transient_zero;
  }
  return absl::OkStatus();
}

void RunObserver(std::string_view dir, std::string_view backing_dir,
                 std::barrier<> &phase, RaceCounts &counts,
                 absl::Status &result) {
  std::string base = Path(dir, kBaseName);
  for (int round = 0; round < kRounds; ++round) {
    phase.arrive_and_wait();
    for (int op = 0; op < kOpsPerRound; ++op) {
      result.Update(ObserveOnce(base, counts));
    }
    phase.arrive_and_wait();
    if (round % kDropEvery == 0) {
      result.Update(WriteFile("/proc/sys/vm/drop_caches", "2\n"));
    }
    result.Update(CheckQuiescent(dir, backing_dir));
    phase.arrive_and_wait();
  }
}

void RunScenario(std::string_view side, std::string_view dir,
                 std::string_view backing_dir) {
  ASSERT_THAT(Mkdir(dir), IsOk()) << side;
  CheckOpenUnlinkedSequence(side, dir, backing_dir);
  ASSERT_THAT(WriteFile(Path(dir, kBaseName), "init\n"), IsOk()) << side;

  std::barrier<> phase(kParticipants);
  RaceCounts counts;
  absl::Status mover_status = absl::OkStatus();
  absl::Status cleaner_status = absl::OkStatus();
  absl::Status writer_status = absl::OkStatus();
  absl::Status observer_status = absl::OkStatus();

  std::thread mover([&] { RunMover(dir, phase, counts, mover_status); });
  std::thread cleaner([&] { RunCleaner(dir, phase, counts, cleaner_status); });
  std::thread writer([&] { RunWriter(dir, phase, counts, writer_status); });
  std::thread observer(
      [&] { RunObserver(dir, backing_dir, phase, counts, observer_status); });
  mover.join();
  cleaner.join();
  writer.join();
  observer.join();

  absl::PrintF(
      "%s race counts: moved=%d mover_enoent=%d removed=%d cleaner_enoent=%d "
      "writer_ok=%d linked=%d unlinked=%d found=%d obs_enoent=%d "
      "transient_zero=%d\n",
      side, counts.mover_moved, counts.mover_enoent, counts.cleaner_removed,
      counts.cleaner_enoent, counts.writer_ok, counts.writer_saw_linked,
      counts.writer_saw_unlinked, counts.observer_found, counts.observer_enoent,
      counts.observer_transient_zero);

  EXPECT_THAT(mover_status, IsOk()) << side << " mover";
  EXPECT_THAT(cleaner_status, IsOk()) << side << " cleaner";
  EXPECT_THAT(writer_status, IsOk()) << side << " writer";
  EXPECT_THAT(observer_status, IsOk()) << side << " observer";

  // Schedule-independent progress guarantees (see file header).
  EXPECT_GT(counts.mover_moved, 0) << side;
  EXPECT_GT(counts.mover_enoent, 0) << side;
  EXPECT_GT(counts.cleaner_removed, 0) << side;
  EXPECT_EQ(counts.writer_ok, kRounds * kOpsPerRound) << side;
  EXPECT_EQ(counts.observer_found + counts.observer_enoent,
            kRounds * kOpsPerRound)
      << side;
}

void ExpectCleanLog(const std::string &log) {
  EXPECT_THAT(log, Not(HasSubstr("out-of-band")));
  for (std::string_view line : absl::StrSplit(log, '\n')) {
    EXPECT_THAT(line, Not(StartsWith("E"))) << log;
  }
}

TEST(LinkCountRaceTest, LiveNamesKeepLinkCountOneAcrossRenameUnlinkAndOpen) {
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
