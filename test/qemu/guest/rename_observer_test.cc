// SPDX-License-Identifier: MIT
// The same-directory RenameObservedAtomic observer oracle in
// docs/plan/notes/p6-rename-tests-design-2026-10-31.md (T2).

#include <fcntl.h>
#include <sys/stat.h>  // IWYU pragma: keep (struct stat)

#include <barrier>
#include <memory>
#include <string>
#include <string_view>
#include <thread>
#include <vector>

#include "absl/status/status.h"
#include "absl/status/status_macros.h"
#include "absl/status/status_matchers.h"
#include "absl/strings/str_cat.h"
#include "absl/strings/str_split.h"
#include "dcfs/backing_syscalls.h"
#include "dcfs/fd.h"
#include "dcfs/status.h"
#include "dcfs/syscalls.h"
#include "dcfs/testonly/assert_ok_and_assign.h"
#include "dcfs/testonly/files.h"
#include "gmock/gmock.h"
#include "gtest/gtest.h"
#include "test/qemu/guest/guest.h"

namespace dcfs {
namespace {

using ::absl_testing::IsOk;

// Chosen initial workload: 32 round trips and two probes per observer per
// round, dropping dentries every fourth round. Guest timing is still needed.
constexpr int kRounds = 32;
constexpr int kDropEvery = 4;

// `list` adds the directory listing, which is only checked once the writer is
// idle: a readdir racing a rename may miss either name on the native btrfs
// (measured: the twin run failed with it), so it cannot be an oracle then.
absl::Status Probe(std::string_view root, const struct stat &first,
                   const struct stat &second, bool list) {
  std::string b = absl::StrCat(root, "/b");
  ASSIGN_OR_RETURN(struct stat st, syscalls::stat(b));
  auto allowed = [&](const struct stat &observed) {
    return (observed.st_dev == first.st_dev &&
            observed.st_ino == first.st_ino) ||
           (observed.st_dev == second.st_dev &&
            observed.st_ino == second.st_ino);
  };
  if (!allowed(st)) {
    return absl::InternalError(
        absl::StrCat("stat: foreign inode for b: ", st.st_dev, ":", st.st_ino,
                     " expected ", first.st_ino, " or ", second.st_ino));
  }

  // O_PATH checks lookup/open identity without the unrelated simultaneous
  // passthrough-open limitation documented in guest/rename.sh (unlink-open).
  ASSIGN_OR_RETURN(FileDescriptor fd, syscalls::open(b, O_PATH));
  ASSIGN_OR_RETURN(st, backing::Fstat(fd));
  if (!allowed(st)) {
    return absl::InternalError(
        absl::StrCat("open: foreign inode for b: ", st.st_dev, ":", st.st_ino,
                     " expected ", first.st_ino, " or ", second.st_ino));
  }

  if (!list) return absl::OkStatus();
  ASSIGN_OR_RETURN(std::vector<std::string> names,
                   testonly::ListDirectory(root));
  if (!::testing::Matches(::testing::Contains("b"))(names)) {
    return absl::InternalError("list: ENOENT for b (missing directory entry)");
  }
  return absl::OkStatus();
}

// Each result belongs to one thread and is read only after join. Retain the
// first failure without abandoning any rendezvous or changing the counts.
void Remember(absl::Status &first, const absl::Status &next) {
  first.Update(next);
}

void Observe(std::string_view side, int observer, std::string_view root,
             const struct stat &a, const struct stat &b, std::barrier<> &phase,
             absl::Status &result) {
  for (int round = 0; round < kRounds; ++round) {
    phase.arrive_and_wait();
    Remember(result, Probe(root, a, b, /*list=*/false));
    phase.arrive_and_wait();
    // Only dentries/inodes: unlike DropCachesQuiesced, do not freeze or sync
    // a filesystem while the writer is active. All probe fds are closed here.
    if (round % kDropEvery == 0) {
      Remember(result, WriteFile("/proc/sys/vm/drop_caches", "2\n"));
    }
    Remember(result, Probe(root, a, b, /*list=*/true));
    phase.arrive_and_wait();
  }
  EXPECT_THAT(result, IsOk())
      << side << " observer " << observer << " saw "
      << (result.ok() ? "ok" : ErrnoToErrorName(StatusToErrno(result)))
      << " for b: " << result;
}

void RunScenario(std::string_view side, std::string_view root) {
  ASSERT_THAT(Mkdir(root), IsOk());
  std::string a = absl::StrCat(root, "/a");
  std::string b = absl::StrCat(root, "/b");
  ASSERT_THAT(WriteFile(a, "object a"), IsOk());
  ASSERT_THAT(WriteFile(b, "object b"), IsOk());
  ASSERT_OK_AND_ASSIGN(struct stat original_a, syscalls::stat(a));
  ASSERT_OK_AND_ASSIGN(struct stat original_b, syscalls::stat(b));
  ASSERT_THAT(Probe(root, original_a, original_b, /*list=*/true), IsOk());

  // Exchange keeps b present in both directions. Ordinary moves back would
  // themselves remove b; hard-linked no-op renames never reach FUSE because
  // Linux fs/namei.c:vfs_rename returns early when source == target.
  // Negating Rename's exchange || same_inode condition records the old name
  // negative. Put b first so even a failed reverse exchange cannot conceal
  // that observer-visible defect. Either original object is legal at b.
  // C++20 barrier::arrive_and_wait separates concurrent and post-writer probes;
  // it does not serialize the concurrent probe against either rename.
  constexpr int kParticipants = 3;             // one writer and two observers
  constexpr unsigned int kExchange = 1U << 1;  // renameat2(2): RENAME_EXCHANGE
  std::barrier phase(kParticipants);
  absl::Status writer_result;
  absl::Status first_result;
  absl::Status second_result;
  std::thread writer([&] {
    for (int round = 0; round < kRounds; ++round) {
      phase.arrive_and_wait();
      Remember(writer_result,
               backing::Renameat2(DirFd::Cwd(), b, DirFd::Cwd(), a, kExchange));
      Remember(writer_result,
               backing::Renameat2(DirFd::Cwd(), a, DirFd::Cwd(), b, kExchange));
      phase.arrive_and_wait();
      phase.arrive_and_wait();
    }
  });
  std::thread first([&] {
    Observe(side, 1, root, original_a, original_b, phase, first_result);
  });
  std::thread second([&] {
    Observe(side, 2, root, original_a, original_b, phase, second_result);
  });
  writer.join();
  first.join();
  second.join();
  EXPECT_THAT(writer_result, IsOk()) << side << " writer";
}

TEST(RenameObserverTest, BothObserversAlwaysFindTheOriginalObjectAtB) {
  std::string src = absl::StrCat(TestTmp(), "/src");
  std::string twin = absl::StrCat(TestTmp(), "/twin");
  ASSERT_THAT(Mkdir(src), IsOk());
  ASSERT_THAT(Mkdir(twin), IsOk());
  ASSERT_OK_AND_ASSIGN(
      std::unique_ptr<DcfsMount> mount,
      DcfsMount::Start(
          {.source = src, .mountpoint = "/mnt", .cache_db = "/cache/dcfs.db"}));
  // The twin is beside, never inside, the directory served by dcfs.
  RunScenario("native (failure means broken fixture)",
              absl::StrCat(twin, "/case"));
  ASSERT_FALSE(::testing::Test::HasFailure()) << "broken native fixture";
  RunScenario("dcfs", "/mnt/case");
  EXPECT_THAT(mount->Unmount(), IsOk());
  ASSERT_OK_AND_ASSIGN(std::string log, mount->Log());
  // Abseil stderr severity prefixes, as guest/rename.sh:error_lines checks.
  for (std::string_view line : absl::StrSplit(log, '\n')) {
    EXPECT_THAT(line, ::testing::Not(::testing::StartsWith("E"))) << log;
  }
}

}  // namespace
}  // namespace dcfs
