// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
// dcfs's resident memory over a large tree: an inode that the kernel references
// costs it little, and what it allocates for inodes does not pile up as the
// kernel forgets them. It does not shrink then: its table of them is an Abseil
// flat_hash_map, which keeps its capacity, and SQLite and the allocator keep
// pages too. The table's own entry, about 16 bytes, is too small to be seen
// here if it stays: the tests that wait for lookup_nodes (WaitForForgets) see
// that. The daemon is the build that ships, whose memory is the claim. The
// comments name the checks of the shell script this replaced.
#include <fcntl.h>
// include-cleaner looks for setenv in <stdlib.h>, not <cstdlib>.
// NOLINTNEXTLINE(modernize-deprecated-headers): setenv's header
#include <stdlib.h>
#include <sys/stat.h>    // IWYU pragma: keep (struct stat)
#include <sys/statfs.h>  // IWYU pragma: keep (struct statfs)

#include <cstddef>
#include <cstdint>
#include <memory>
#include <string>
#include <string_view>
#include <vector>

#include "absl/base/config.h"  // IWYU pragma: keep (ABSL_HAVE_*)
#include "absl/base/nullability.h"
#include "absl/status/status.h"
#include "absl/status/status_macros.h"
#include "absl/status/status_matchers.h"
#include "absl/status/statusor.h"
#include "absl/strings/numbers.h"
#include "absl/strings/str_cat.h"
#include "absl/strings/str_split.h"
#include "absl/strings/strip.h"
#include "bedrock/backing_syscalls.h"
#include "bedrock/fd.h"
#include "bedrock/status.h"
#include "bedrock/syscalls.h"
#include "bedrock/testonly/assert_ok_and_assign.h"
#include "bedrock/testonly/files.h"
#include "gmock/gmock.h"
#include "gtest/gtest.h"
#include "test/qemu/guest/daemon_costs.h"
#include "test/qemu/guest/guest.h"
#include "test/qemu/guest/memory_verdicts.h"
#include "test/qemu/guest/reclaim.h"

namespace dcfs {
namespace {

using ::absl_testing::IsOk;

#if defined(ABSL_HAVE_ADDRESS_SANITIZER) || defined(ABSL_HAVE_MEMORY_SANITIZER)
constexpr bool kSanitizedMemory = true;
#else
constexpr bool kSanitizedMemory = false;
#endif

// 50,000 files: t0/00/00 to t4/99/99.
constexpr size_t kTops = 5;
constexpr size_t kDirectoriesOfEach = 100;
constexpr size_t kFilesOfEach = 100;
constexpr int64_t kEntries = kTops * kDirectoriesOfEach * kFilesOfEach;
constexpr size_t kFileBytes = 100;
// The most that a file may cost dcfs, in bytes.
constexpr int64_t kBytesPerInodeLimit = 256;
constexpr std::string_view kMnt = "/mnt";

std::string Top(std::string_view root, size_t i) {
  return absl::StrCat(root, "/t", i);
}

absl::Status MakeTree(std::string_view root) {
  std::string contents(kFileBytes, 'x');
  for (size_t i = 0; i < kTops; ++i) {
    std::string top = Top(root, i);
    RETURN_IF_ERROR(Mkdir(top));
    for (size_t j = 0; j < kDirectoriesOfEach; ++j) {
      std::string directory = absl::StrCat(top, "/", j);
      RETURN_IF_ERROR(Mkdir(directory));
      for (size_t k = 0; k < kFilesOfEach; ++k) {
        RETURN_IF_ERROR(WriteFile(absl::StrCat(directory, "/", k), contents));
      }
    }
  }
  return absl::OkStatus();
}

// ASan keeps up to 256 MiB of freed memory in quarantine instead of using it
// again, which would hide what FORGET frees: the daemons run without it.
absl::Status NoQuarantine() {
  // NOLINTNEXTLINE(concurrency-mt-unsafe): the test has one thread
  if (::setenv("ASAN_OPTIONS",
               "detect_leaks=0:quarantine_size_mb=0:"
               "thread_local_quarantine_size_kb=0",
               1) != 0) {
    return InternalErrorBuilder() << "setenv ASAN_OPTIONS";
  }
  return absl::OkStatus();
}

// find(1): every entry below `root`, looked up.
absl::Status Find(std::string_view root) {
  ASSIGN_OR_RETURN(std::vector<std::string> paths, ListTree(root));
  for (const std::string &path : paths) {
    RETURN_IF_ERROR(
        BackingFstatat(DirFd::kCwd, path, AT_SYMLINK_NOFOLLOW).status());
  }
  return absl::OkStatus();
}

// Drops the kernel's dentries and inodes, and returns once dcfs has read the
// FORGETs of them: this build writes no counters, and a STATFS, which the
// kernel never answers itself, is what QueuedForgetsRead's barrier sends.
absl::Status ForgetAll() {
  RETURN_IF_ERROR(WriteStringToFile("/proc/sys/vm/drop_caches", "2"));
  for (int i = 0; i < kForgetBarriers; ++i) {
    RETURN_IF_ERROR(syscalls::statfs(kMnt).status());
  }
  return absl::OkStatus();
}

class MemoryTest : public ::testing::Test {
 protected:
  static void SetUpTestSuite() {
    ASSERT_THAT(NoQuarantine(), IsOk());
    ASSERT_THAT(Mkdir(Source()), IsOk());
    ASSERT_THAT(MakeTree(Source()), IsOk());
    ASSERT_THAT(DropCaches(Source()), IsOk());
  }

  // mount, restart.
  void SetUp() override {
    ASSERT_OK_AND_ASSIGN(mount_,
                         DcfsMount::Start({.source = Source(),
                                           .mountpoint = std::string(kMnt),
                                           .cache_db = "/cache/memory.db"}));
  }

  // no-reclaim: the kernel's own reclaim sends FORGETs that no test asked for.
  void TearDown() override {
    EXPECT_THAT(NothingReclaimed(), IsOk());
    if (mount_ != nullptr) EXPECT_THAT(mount_->Unmount(), IsOk());
  }

  static std::string Source() { return absl::StrCat(TestTmp(), "/src"); }

  // dcfs's resident memory, in KiB.
  absl::StatusOr<int64_t> Rss() const {
    ASSIGN_OR_RETURN(pid_t pid, mount_->Running());
    ASSIGN_OR_RETURN(std::string status,
                     ReadFileToString(absl::StrCat("/proc/", pid, "/status")));
    for (std::string_view line : absl::StrSplit(status, '\n')) {
      int64_t kib = 0;
      if (absl::ConsumePrefix(&line, "VmRSS:") &&
          absl::ConsumeSuffix(&line, " kB") && absl::SimpleAtoi(line, &kib)) {
        return kib;
      }
    }
    return NotFoundErrorBuilder() << "no VmRSS in " << status;
  }

  // Finds the tops from `first` up to `end`.
  static absl::Status FindTops(size_t first, size_t end) {
    for (size_t i = first; i < end; ++i) {
      RETURN_IF_ERROR(Find(Top(kMnt, i)));
    }
    return absl::OkStatus();
  }

  std::unique_ptr<DcfsMount> absl_nullable mount_;
};

// The verdict `name` of `measures`.
void Judge(const MemoryMeasures &measures, std::string_view name) {
  for (const MemoryVerdict &verdict : MemoryVerdicts(measures)) {
    if (verdict.name != name) continue;
    if (verdict.kind == MemoryVerdict::Kind::kSkip) {
      GTEST_SKIP() << verdict.reason;
    }
    EXPECT_EQ(verdict.kind, MemoryVerdict::Kind::kPass) << verdict.reason;
    return;
  }
  ADD_FAILURE() << "no verdict " << name;
}

// find-grows-rss, bytes-per-inode.
TEST_F(MemoryTest, AFileThatTheKernelReferencesCostsLittle) {
  ASSERT_OK_AND_ASSIGN(int64_t before, Rss());
  ASSERT_THAT(FindTops(0, kTops), IsOk());
  ASSERT_OK_AND_ASSIGN(int64_t after, Rss());
  MemoryMeasures measures = {.asan = kSanitizedMemory,
                             .entries = kEntries,
                             .grew_kib = after - before,
                             .bytes_per_inode_limit = kBytesPerInodeLimit};
  RecordProperty("bytes_per_inode", absl::StrCat(BytesPerInode(measures)));
  Judge(measures, "find-grows-rss");
  Judge(measures, "bytes-per-inode");
}

// second-tree. On a daemon of its own, so that the capacity of a map that held
// the whole tree hides nothing.
TEST_F(MemoryTest, TheMemoryOfForgottenFilesIsUsedAgain) {
  constexpr size_t kHalf = kTops / 2;
  MemoryMeasures measures = {.asan = kSanitizedMemory, .entries = kEntries};
  ASSERT_OK_AND_ASSIGN(measures.rss_fresh, Rss());
  ASSERT_THAT(FindTops(0, kHalf), IsOk());
  ASSERT_OK_AND_ASSIGN(measures.rss_first_half, Rss());
  ASSERT_THAT(ForgetAll(), IsOk());
  ASSERT_OK_AND_ASSIGN(measures.rss_first_dropped, Rss());
  ASSERT_THAT(FindTops(kHalf, kTops), IsOk());
  ASSERT_THAT(ForgetAll(), IsOk());
  ASSERT_OK_AND_ASSIGN(measures.rss_second_dropped, Rss());
  RecordProperty("first_half_kib",
                 absl::StrCat(measures.rss_first_half - measures.rss_fresh));
  RecordProperty("second_half_kib", absl::StrCat(measures.rss_second_dropped -
                                                 measures.rss_first_dropped));
  Judge(measures, "second-tree");
}

}  // namespace
}  // namespace dcfs
