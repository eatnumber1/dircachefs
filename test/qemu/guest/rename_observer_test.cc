// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
// The same-directory RenameObservedAtomic observer oracle in
// docs/plan/notes/p6-rename-tests-design-2026-10-31.md (T2).

#include <fcntl.h>
// include-cleaner looks for RENAME_EXCHANGE in <stdio.h>, not <cstdio>.
// NOLINTNEXTLINE(modernize-deprecated-headers): the macro's header
#include <stdio.h>
#include <sys/stat.h>  // IWYU pragma: keep (struct stat)

#include <barrier>
#include <memory>
#include <string>
#include <string_view>
#include <thread>
#include <vector>

#include "absl/algorithm/container.h"
#include "absl/status/status.h"
#include "absl/status/status_macros.h"
#include "absl/status/status_matchers.h"
#include "absl/strings/str_cat.h"
#include "absl/strings/str_split.h"
#include "dcfs/backing_syscalls.h"
#include "dcfs/fd.h"
#include "dcfs/syscalls.h"
#include "dcfs/testonly/assert_ok_and_assign.h"
#include "dcfs/testonly/files.h"
#include "gmock/gmock.h"
#include "gtest/gtest.h"
#include "test/qemu/guest/guest.h"

namespace dcfs {
namespace {

using ::absl_testing::IsOk;

// 32 round trips and two probes per observer per round. Dropping dentries on
// every fourth round keeps lookups reaching dcfs without making each round a
// cold-cache one.
constexpr int kRounds = 32;
constexpr int kDropEvery = 4;

// `list` adds the directory listing, which is only checked once the writer is
// idle: a readdir racing a rename may miss either name on the native btrfs, so
// it cannot be an oracle then.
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
  if (!absl::c_linear_search(names, "b")) {
    return absl::InternalError("list: ENOENT for b (missing directory entry)");
  }
  return absl::OkStatus();
}

// A failure is kept in `result`, not returned: every thread must reach every
// barrier, or the others wait forever.
void Observe(std::string_view side, int observer, std::string_view root,
             const struct stat &a, const struct stat &b, std::barrier<> &phase,
             absl::Status &result) {
  for (int round = 0; round < kRounds; ++round) {
    phase.arrive_and_wait();
    result.Update(Probe(root, a, b, /*list=*/false));
    phase.arrive_and_wait();
    // Only dentries/inodes: unlike DropCachesQuiesced, do not freeze or sync
    // a filesystem while the writer is active. All probe fds are closed here.
    if (round % kDropEvery == 0) {
      result.Update(WriteFile("/proc/sys/vm/drop_caches", "2\n"));
    }
    result.Update(Probe(root, a, b, /*list=*/true));
    phase.arrive_and_wait();
  }
  EXPECT_THAT(result, IsOk()) << side << " observer " << observer << ": b";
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
  // the kernel answers a rename of a name onto another name of the same inode
  // itself. Put b first so even a failed reverse exchange cannot conceal
  // an observer-visible defect. Either original object is legal at b. The
  // barriers split the concurrent probe from the post-writer probe.
  constexpr int kParticipants = 3;  // one writer and two observers
  std::barrier phase(kParticipants);
  absl::Status writer_result;
  absl::Status first_result;
  absl::Status second_result;
  std::thread writer([&] {
    for (int round = 0; round < kRounds; ++round) {
      phase.arrive_and_wait();
      writer_result.Update(backing::Renameat2(DirFd::Cwd(), b, DirFd::Cwd(), a,
                                              RENAME_EXCHANGE));
      writer_result.Update(backing::Renameat2(DirFd::Cwd(), a, DirFd::Cwd(), b,
                                              RENAME_EXCHANGE));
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
  RunScenario("native", absl::StrCat(twin, "/case"));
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
