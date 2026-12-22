// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
// include-cleaner attributes struct iovec to this header, not <sys/uio.h>.
#include <bits/types/struct_iovec.h>
#include <fcntl.h>
#include <sched.h>
#include <sys/sysmacros.h>
#include <unistd.h>

#include <cerrno>
#include <cstddef>
#include <cstdint>
#include <optional>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

#include "absl/cleanup/cleanup.h"
#include "absl/container/flat_hash_set.h"
#include "absl/status/status.h"
#include "absl/status/status_macros.h"
#include "absl/status/status_matchers.h"
#include "absl/status/statusor.h"
#include "absl/strings/ascii.h"
#include "absl/strings/match.h"
#include "absl/strings/numbers.h"
#include "absl/strings/str_cat.h"
#include "absl/strings/str_split.h"
#include "dcfs/backing_syscalls.h"
#include "dcfs/fd.h"
#include "dcfs/status.h"
#include "dcfs/syscalls_process.h"
#include "dcfs/testonly/assert_ok_and_assign.h"
#include "dcfs/testonly/files.h"
#include "dcfs/testonly/process.h"
#include "gmock/gmock.h"
#include "gtest/gtest.h"
#include "test/qemu/environment_of_this_process.h"

namespace {

using ::absl_testing::IsOk;
using ::testing::AllOf;
using ::testing::Contains;
using ::testing::HasSubstr;
constexpr char kInstance[] = "/sys/kernel/tracing/instances/dcfs_cost";
constexpr char kHelper[] = "/test/data/cost_attribution";

// x86-64 base page: PAGE_SHIFT 12 (arch/x86/include/asm/page_types.h).
constexpr size_t kPageSize = 4096;
// chosen: a window writes or reads eight whole pages of its target.
constexpr size_t kWindowPages = 8;
constexpr size_t kWindowBytes = kWindowPages * kPageSize;
// chosen: each ballast mix issues three reads and three writes of one page.
constexpr size_t kBallastCalls = 3;
constexpr size_t kBallastBytes = kBallastCalls * kPageSize;
// chosen: half a page, so a pread at the last page of the target crosses EOF.
constexpr size_t kEofReadBytes = 2048;
// chosen: more than the 64 per-file rows the map holds.
constexpr size_t kManyFiles = 200;
// chosen: the 128 shm writes of the stalled-reader test, one page each.
constexpr size_t kShmWrites = 128;
// chosen: the 400 synced writes that, with the shm writes, overrun the
// minimum ring (see the comment in StalledReaderAndMinimumBufferPreserveCount).
constexpr size_t kFillerWrites = 400;
// chosen: owner read and write only, as the test's scratch files are.
constexpr mode_t kOwnerReadWrite = 0600;

// The guest test's environment, read by EnvironmentOfThisProcess rather than
// getenv(3), which is not thread-safe.
absl::StatusOr<std::string> EnvValue(std::string_view name) {
  ASSIGN_OR_RETURN(auto env, dcfs::EnvironmentOfThisProcess());
  std::optional<std::string> value = env.Get(name);
  if (!value.has_value()) {
    return absl::NotFoundError(absl::StrCat(name, " is not set"));
  }
  return *std::move(value);
}

// The cgroup the test meters: the one COST_CGROUP names.
absl::StatusOr<struct stat> CgroupStat() {
  ASSIGN_OR_RETURN(std::string cgroup, EnvValue("COST_CGROUP"));
  return dcfs::BackingFstatat(dcfs::DirFd::Cwd(), cgroup);
}

absl::Status CheckTraceStats(std::string_view stats) {
  // Documentation/trace/ftrace.rst: per_cpu/cpu*/stats loss counters.
  absl::flat_hash_set<std::string_view> required = {"overrun", "commit overrun",
                                                    "dropped events"};
  for (std::string_view line : absl::StrSplit(stats, '\n')) {
    size_t colon = line.find(':');
    if (colon == std::string_view::npos) continue;
    auto key = absl::StripAsciiWhitespace(line.substr(0, colon));
    if (required.erase(key) == 0u) continue;
    uint64_t value = 0;
    if (!absl::SimpleAtoi(absl::StripAsciiWhitespace(line.substr(colon + 1)),
                          &value)) {
      return dcfs::InvalidArgumentErrorBuilder() << "invalid ring loss counter";
    }
    if (value != 0) {
      return absl::StatusBuilder(absl::StatusCode::kDataLoss) << "ring overran";
    }
  }
  if (!required.empty()) {
    return dcfs::InvalidArgumentErrorBuilder() << "missing ring loss counters";
  }
  return absl::OkStatus();
}

TEST(CostCollectionGuestTest, ReadsRingLossCounters) {
  constexpr std::string_view kClean =
      "entries: 123\noverrun: 0\ncommit overrun: 0\ndropped events: 0\n";
  EXPECT_THAT(CheckTraceStats(kClean), IsOk());
  for (std::string_view invalid : {"overrun: 0", "overrun: invalid"}) {
    EXPECT_THAT(CheckTraceStats(invalid),
                absl_testing::StatusIs(absl::StatusCode::kInvalidArgument));
  }
  for (std::string_view field :
       {"overrun", "commit overrun", "dropped events"}) {
    EXPECT_THAT(CheckTraceStats(absl::StrCat(field, ": 1\n", kClean)),
                absl_testing::StatusIs(absl::StatusCode::kDataLoss));
  }
}

TEST(CostCollectionGuestTest, OrdinaryDiskGuestHasNoAttribution) {
  ASSERT_OK_AND_ASSIGN(std::string cgroup, EnvValue("COST_CGROUP"));
  EXPECT_THAT(dcfs::RunCommand({"/bin/cost_report", "counts", cgroup, "", ""}),
              IsOk());
  EXPECT_THAT(dcfs::RunCommand(
                  {"/bin/cost_report", "report", cgroup, "", "", "0 0 0 0 0"}),
              IsOk());
  EXPECT_THAT(dcfs::BackingFstatat(dcfs::DirFd::Cwd(), "/bin/cost_attribution")
                  .status(),
              absl_testing::StatusIs(absl::StatusCode::kNotFound));
  EXPECT_THAT(dcfs::BackingFstatat(dcfs::DirFd::Cwd(), kInstance).status(),
              absl_testing::StatusIs(absl::StatusCode::kNotFound));
  EXPECT_THAT(
      dcfs::BackingFstatat(dcfs::DirFd::Cwd(), "/tmp/cost-attribution.sock")
          .status(),
      absl_testing::StatusIs(absl::StatusCode::kNotFound));
  ASSERT_OK_AND_ASSIGN(auto mounts, dcfs::ReadFileToString("/proc/mounts"));
  EXPECT_FALSE(absl::StrContains(mounts, " tracefs "));
}

TEST(CostCollectionGuestTest, DuplicateAndStaleStartsFail) {
  ASSERT_OK_AND_ASSIGN(auto device,
                       dcfs::ReadFileToString("/sys/block/vdb/dev"));
  ASSERT_OK_AND_ASSIGN(auto st, CgroupStat());
  std::vector<std::string> start = {
      kHelper, "start", std::string(absl::StripAsciiWhitespace(device)),
      absl::StrCat(st.st_ino)};
  ASSERT_THAT(dcfs::RunCommand(start), IsOk());
  EXPECT_THAT(dcfs::RunCommand(start),
              absl_testing::StatusIs(absl::StatusCode::kInternal));
  ASSERT_THAT(dcfs::RunCommand({kHelper, "finish"}), IsOk());
  ASSERT_OK_AND_ASSIGN(
      auto stale,
      dcfs::BackingOpenat(dcfs::DirFd::Cwd(), "/tmp/cost-attribution.sock",
                          O_WRONLY | O_CREAT | O_EXCL, kOwnerReadWrite));
  EXPECT_THAT(dcfs::RunCommand(start),
              absl_testing::StatusIs(absl::StatusCode::kInternal));
  EXPECT_THAT(dcfs::BackingUnlinkat(dcfs::DirFd::Cwd(),
                                    "/tmp/cost-attribution.sock", 0),
              IsOk());
}

TEST(CostCollectionGuestTest, FailedStartCleansUpBeforeAnotherStart) {
  ASSERT_OK_AND_ASSIGN(auto device,
                       dcfs::ReadFileToString("/sys/block/vdb/dev"));
  ASSERT_OK_AND_ASSIGN(auto st, CgroupStat());
  device = std::string(absl::StripAsciiWhitespace(device));
  for (bool early : {true, false}) {
    // Invalid cgroup fails after mount; invalid buffer size fails after both
    // probes and the instance exist. These are real command validation paths.
    EXPECT_THAT(dcfs::RunCommand({kHelper, "start", device,
                                  early ? "invalid" : absl::StrCat(st.st_ino),
                                  early ? "1" : "invalid"}),
                absl_testing::StatusIs(absl::StatusCode::kInternal));
    EXPECT_THAT(
        dcfs::BackingFstatat(dcfs::DirFd::Cwd(), "/tmp/cost-attribution.sock")
            .status(),
        absl_testing::StatusIs(absl::StatusCode::kNotFound));
    EXPECT_THAT(dcfs::BackingFstatat(dcfs::DirFd::Cwd(), kInstance).status(),
                absl_testing::StatusIs(absl::StatusCode::kNotFound));
    ASSERT_THAT(
        dcfs::RunCommand({kHelper, "start", device, absl::StrCat(st.st_ino)}),
        IsOk());
    ASSERT_THAT(dcfs::RunCommand({kHelper, "finish"}), IsOk());
  }
}

void WriteControl(const std::string &path, const std::string &value) {
  ASSERT_OK_AND_ASSIGN(auto fd,
                       dcfs::BackingOpenat(dcfs::DirFd::Cwd(), path, O_WRONLY));
  ASSERT_OK_AND_ASSIGN(auto n,
                       dcfs::BackingWrite(fd, value.data(), value.size()));
  ASSERT_EQ(n, value.size());
}

TEST(CostCollectionGuestTest, ReportsNamedAndUnnamedFileReads) {
  ASSERT_OK_AND_ASSIGN(auto device,
                       dcfs::ReadFileToString("/sys/block/vdb/dev"));
  ASSERT_OK_AND_ASSIGN(auto st, CgroupStat());
  ASSERT_OK_AND_ASSIGN(std::string root, EnvValue("TEST_TMPDIR"));
  std::string page(kPageSize, 'r');
  for (std::string_view name : {"named-read", "unnamed-read"}) {
    ASSERT_OK_AND_ASSIGN(
        auto fd,
        dcfs::BackingOpenat(dcfs::DirFd::Cwd(), absl::StrCat(root, "/", name),
                            O_RDWR | O_CREAT | O_TRUNC, kOwnerReadWrite));
    ASSERT_OK_AND_ASSIGN(auto n,
                         dcfs::BackingWrite(fd, page.data(), page.size()));
    ASSERT_EQ(n, page.size());
    EXPECT_THAT(dcfs::BackingFsync(fd), IsOk());
  }
  // Open before collection so the probe sees the inode but no basename.
  ASSERT_OK_AND_ASSIGN(
      auto unnamed,
      dcfs::BackingOpenat(dcfs::DirFd::Cwd(),
                          absl::StrCat(root, "/unnamed-read"), O_RDONLY));
  WriteControl("/proc/sys/vm/drop_caches", "3");
  ASSERT_THAT(dcfs::RunCommand({kHelper, "start",
                                std::string(absl::StripAsciiWhitespace(device)),
                                absl::StrCat(st.st_ino)}),
              IsOk());
  ASSERT_OK_AND_ASSIGN(
      auto named,
      dcfs::BackingOpenat(dcfs::DirFd::Cwd(), absl::StrCat(root, "/named-read"),
                          O_RDONLY));
  for (const auto *fd : {&named, &unnamed}) {
    ASSERT_OK_AND_ASSIGN(auto n,
                         dcfs::BackingPread(*fd, page.data(), page.size(), 0));
    EXPECT_EQ(n, page.size());
  }
  ASSERT_THAT(dcfs::RunCommand({kHelper, "finish"}), IsOk());
  ASSERT_OK_AND_ASSIGN(auto report,
                       dcfs::ReadFileToString("/tmp/cost-file-reads"));
  for (std::string_view name : {"named-read", "unnamed-read"}) {
    ASSERT_OK_AND_ASSIGN(auto info,
                         dcfs::BackingFstatat(dcfs::DirFd::Cwd(),
                                              absl::StrCat(root, "/", name)));
    std::string identity =
        absl::StrCat("file=", major(info.st_dev), ":", minor(info.st_dev), "/",
                     info.st_ino, "/");
    EXPECT_THAT(
        absl::StrSplit(report, '\n'),
        Contains(AllOf(HasSubstr(identity),
                       HasSubstr(absl::StrCat(
                           "/", name == "named-read" ? name : "<unknown>",
                           " bytes=4096 count=1")))));
  }
}

// A bio whose first page is a tail page of a large folio must still be
// attributed, whichever way this kernel's struct page names the head (6.18
// compound_head, 7.x compound_info mask). A hole before a data block in a
// large folio sends ext4_mpage_readpages to block_read_full_folio ("hole ->
// non-hole", fs/ext4/readpage.c, Linux v7.3.9), one bio per block at
// bh_offset, and bio_add_folio starts that bvec at folio_page(folio, off /
// PAGE_SIZE) (block/bio.c). 6.12 has no large folios in ext4 and passes too.
TEST(CostCollectionGuestTest, AttributesReadsThatStartOnATailPage) {
  // Chosen: a unit is a hole page then a data page; 1024 units are a 8 MiB
  // file with 4 MiB of data, whose cold sequential read grows large folios
  // past the first few readahead rounds. The reads are 1 MiB.
  constexpr size_t kUnits = 1024;
  constexpr size_t kUnitBytes = 2 * kPageSize;
  constexpr size_t kReadBytes = 1 << 20;
  ASSERT_OK_AND_ASSIGN(auto device,
                       dcfs::ReadFileToString("/sys/block/vdb/dev"));
  ASSERT_OK_AND_ASSIGN(auto st, CgroupStat());
  ASSERT_OK_AND_ASSIGN(std::string root, EnvValue("TEST_TMPDIR"));
  std::string path = absl::StrCat(root, "/holey-read");
  std::string page(kPageSize, 'h');
  {
    ASSERT_OK_AND_ASSIGN(
        auto fd,
        dcfs::BackingOpenat(dcfs::DirFd::Cwd(), path,
                            O_RDWR | O_CREAT | O_TRUNC, kOwnerReadWrite));
    for (size_t unit = 0; unit < kUnits; ++unit) {
      ASSERT_OK_AND_ASSIGN(
          auto n, dcfs::BackingPwrite(fd, page.data(), page.size(),
                                      (unit * kUnitBytes) + kPageSize));
      ASSERT_EQ(n, page.size());
    }
    ASSERT_THAT(dcfs::BackingFsync(fd), IsOk());
  }
  WriteControl("/proc/sys/vm/drop_caches", "3");
  ASSERT_THAT(dcfs::RunCommand({kHelper, "start",
                                std::string(absl::StripAsciiWhitespace(device)),
                                absl::StrCat(st.st_ino)}),
              IsOk());
  {
    ASSERT_OK_AND_ASSIGN(
        auto fd, dcfs::BackingOpenat(dcfs::DirFd::Cwd(), path, O_RDONLY));
    std::string buffer(kReadBytes, '\0');
    size_t total = 0;
    while (true) {
      ASSERT_OK_AND_ASSIGN(auto n,
                           dcfs::BackingRead(fd, buffer.data(), buffer.size()));
      if (n == 0) break;
      total += n;
    }
    ASSERT_EQ(total, kUnits * kUnitBytes);
  }
  ASSERT_THAT(dcfs::RunCommand({kHelper, "finish"}), IsOk());
  ASSERT_OK_AND_ASSIGN(auto report,
                       dcfs::ReadFileToString("/tmp/cost-file-reads"));
  ASSERT_OK_AND_ASSIGN(auto info,
                       dcfs::BackingFstatat(dcfs::DirFd::Cwd(), path));
  std::string identity =
      absl::StrCat("file=", major(info.st_dev), ":", minor(info.st_dev), "/",
                   info.st_ino, "/");
  // Every data byte is the file's and none is left unattributed to it.
  EXPECT_THAT(absl::StrSplit(report, '\n'),
              Contains(AllOf(
                  HasSubstr(identity),
                  HasSubstr(absl::StrCat(
                      "/holey-read bytes=", kUnits * kPageSize, " count=")))))
      << report;
}

// readv(2), writev(2), preadv(2) and pwritev(2) are syscalls no other test
// in this binary issues; the ballast carries all four, and its writeback
// fires the bio probe even when the target's warm reads never reach the
// block layer.
// vfs_readv and vfs_writev are static with a second caller each, do_preadv
// and do_pwritev beside do_readv and do_writev (fs/read_write.c,
// Linux v6.18), so the return probe sits on the one copy the compiler kept
// and a caller it inlined the static into is not counted through it: the
// ballast issues both callers of each and the rows below pin the exact
// per-file count, so either inlining split fails here.
void BallastMix(const std::string &ballast, std::string &page,
                std::string &scratch) {
  ASSERT_OK_AND_ASSIGN(
      auto fd, dcfs::BackingOpenat(dcfs::DirFd::Cwd(), ballast, O_RDWR));
  struct iovec in = {.iov_base = scratch.data(), .iov_len = scratch.size()};
  struct iovec out = {.iov_base = page.data(), .iov_len = page.size()};
  ASSERT_OK_AND_ASSIGN(auto got, dcfs::BackingReadv(fd, &in, 1));
  EXPECT_EQ(got, kPageSize);
  ASSERT_OK_AND_ASSIGN(auto put, dcfs::BackingWritev(fd, &out, 1));
  EXPECT_EQ(put, kPageSize);
  ASSERT_OK_AND_ASSIGN(auto gotv, dcfs::BackingPreadv(fd, &in, 1, 0));
  EXPECT_EQ(gotv, kPageSize);
  ASSERT_OK_AND_ASSIGN(auto putv, dcfs::BackingPwritev(fd, &out, 1, 0));
  EXPECT_EQ(putv, kPageSize);
  ASSERT_OK_AND_ASSIGN(
      auto n, dcfs::BackingPread(fd, scratch.data(), scratch.size(), 0));
  EXPECT_EQ(n, scratch.size());
  ASSERT_OK_AND_ASSIGN(auto w,
                       dcfs::BackingPwrite(fd, page.data(), page.size(), 0));
  EXPECT_EQ(w, page.size());
  EXPECT_THAT(dcfs::BackingFsync(fd), IsOk());
}

// The meter is never left armed: `finish` runs when `VfsWindow` returns, an
// ASSERT_ inside it or not, so the next window's start is not refused as
// a duplicate (DuplicateAndStaleStartsFail).
void VfsWindow(const std::string &device, uint64_t cgroup_ino,
               const std::string &target, const std::string &ballast,
               std::string &page, std::string &scratch, bool read) {
  EXPECT_THAT(
      dcfs::RunCommand({kHelper, "start", device, absl::StrCat(cgroup_ino)}),
      IsOk());
  auto finish = absl::Cleanup(
      [] { EXPECT_THAT(dcfs::RunCommand({kHelper, "finish"}), IsOk()); });
  ASSERT_OK_AND_ASSIGN(auto fd,
                       dcfs::BackingOpenat(dcfs::DirFd::Cwd(), target,
                                           read ? O_RDONLY : O_WRONLY));
  for (size_t i = 0; i < kWindowPages; ++i) {
    if (read) {
      ASSERT_OK_AND_ASSIGN(
          auto n,
          dcfs::BackingPread(fd, scratch.data(), page.size(), i * page.size()));
      EXPECT_EQ(n, page.size());
    } else {
      ASSERT_OK_AND_ASSIGN(
          auto n,
          dcfs::BackingPwrite(fd, page.data(), page.size(), i * page.size()));
      EXPECT_EQ(n, page.size());
    }
  }
  if (read) {
    // A pread across EOF: a page requested at the start of the target's last
    // page returns the kEofReadBytes that remain. The meter counts the bytes
    // the syscall actually returned, not the count it asked for.
    ASSERT_OK_AND_ASSIGN(
        auto n,
        dcfs::BackingPread(fd, scratch.data(), page.size(),
                           ((kWindowPages - 1) * page.size()) + kEofReadBytes));
    EXPECT_EQ(n, kEofReadBytes);
  } else {
    // A read on the O_WRONLY fd fails with EBADF. The meter still counts the
    // returned call: count + 1 with zero bytes (vfs_add's max(ret, 0)), so a
    // failed read is a read that moved nothing, not a read that is skipped.
    EXPECT_EQ(dcfs::StatusToErrno(
                  dcfs::BackingRead(fd, scratch.data(), page.size()).status()),
              EBADF);
  }
  BallastMix(ballast, page, scratch);
}

// The ballast issues the same readv+preadv+pread (12288 bytes, 3 reads) and
// writev+pwritev+pwrite (12288 bytes, 3 writes) in every window, so its
// per-file rows are identical across all three. They are the vectored
// probes' canary: no other file issues those syscalls, so a probe that
// cannot attach or is inlined away would drop one of these counts.
void ExpectBallastRows(const std::string &report,
                       const std::string &ballast_identity) {
  EXPECT_THAT(absl::StrSplit(report, '\n'),
              Contains(AllOf(
                  HasSubstr("COST-FILE-VFS-READ " + ballast_identity),
                  HasSubstr(absl::StrCat("/vfs-ballast bytes=", kBallastBytes,
                                         " count=", kBallastCalls)))))
      << report;
  EXPECT_THAT(absl::StrSplit(report, '\n'),
              Contains(AllOf(
                  HasSubstr("COST-FILE-VFS-WRITE " + ballast_identity),
                  HasSubstr(absl::StrCat("/vfs-ballast bytes=", kBallastBytes,
                                         " count=", kBallastCalls)))))
      << report;
}

// The totals of a report's vfs_reads= header line.
struct VfsTotals {
  size_t reads = 0;
  size_t read_bytes = 0;
  size_t writes = 0;
  size_t write_bytes = 0;
};

// Stores the header total that `key` names, if it names one.
void StoreVfsTotal(std::string_view key, size_t value, VfsTotals &totals) {
  if (key == "vfs_reads") {
    totals.reads = value;
  } else if (key == "vfs_read_bytes") {
    totals.read_bytes = value;
  } else if (key == "vfs_writes") {
    totals.writes = value;
  } else if (key == "vfs_write_bytes") {
    totals.write_bytes = value;
  }
}

// Stores one "key=value" field of a header line, if its value is a number.
void StoreVfsField(std::string_view field, VfsTotals &totals) {
  size_t eq = field.find('=');
  if (eq == std::string_view::npos) return;
  size_t n = 0;
  if (!absl::SimpleAtoi(field.substr(eq + 1), &n)) return;
  StoreVfsTotal(field.substr(0, eq), n, totals);
}

// The header totals are a whole-cgroup sum: the target plus the ballast,
// plus the collector's own startup reads (its BPF object and its /proc and
// /sys lookups), which the window cannot keep out of the cgroup. So the test
// asserts them as a lower bound, at least the target plus the ballast; the
// per-file rows above pin the exact per-file counts and are what catch a
// missing or inlined vfs_readv/vfs_writev return probe.
void ExpectHeaderAtLeast(const std::string &report, size_t reads,
                         size_t read_bytes, size_t writes, size_t write_bytes) {
  VfsTotals got;
  for (std::string_view line : absl::StrSplit(report, '\n')) {
    if (!absl::StartsWith(line, "vfs_reads=")) continue;
    for (std::string_view kv : absl::StrSplit(line, ' ')) {
      StoreVfsField(kv, got);
    }
  }
  EXPECT_THAT(report, HasSubstr("vfs_reads=")) << report;
  EXPECT_GE(got.reads, reads) << report;
  EXPECT_GE(got.read_bytes, read_bytes) << report;
  EXPECT_GE(got.writes, writes) << report;
  EXPECT_GE(got.write_bytes, write_bytes) << report;
}

TEST(CostCollectionGuestTest, VfsMeterCountsReturnedBytesWarmAndCold) {
  ASSERT_OK_AND_ASSIGN(std::string cgroup, EnvValue("COST_CGROUP"));
  ASSERT_OK_AND_ASSIGN(std::string tmpdir, EnvValue("TEST_TMPDIR"));
  ASSERT_OK_AND_ASSIGN(auto device,
                       dcfs::ReadFileToString("/sys/block/vdb/dev"));
  device = std::string(absl::StripAsciiWhitespace(device));
  ASSERT_OK_AND_ASSIGN(auto cgroup_st,
                       dcfs::BackingFstatat(dcfs::DirFd::Cwd(), cgroup));
  const std::string &root = tmpdir;
  std::string target = absl::StrCat(root, "/vfs-target");
  std::string ballast = absl::StrCat(root, "/vfs-ballast");
  std::string page(kPageSize, 'v');
  std::string scratch(kPageSize, '\0');
  // Eight pages so the window's target transfer is 32768 bytes in either
  // direction; the ballast carries the vectored calls the target never
  // issues.
  {
    ASSERT_OK_AND_ASSIGN(
        auto fd,
        dcfs::BackingOpenat(dcfs::DirFd::Cwd(), target,
                            O_RDWR | O_CREAT | O_TRUNC, kOwnerReadWrite));
    for (size_t i = 0; i < kWindowPages; ++i) {
      ASSERT_OK_AND_ASSIGN(
          auto n,
          dcfs::BackingPwrite(fd, page.data(), page.size(), i * page.size()));
      ASSERT_EQ(n, page.size());
    }
    EXPECT_THAT(dcfs::BackingFsync(fd), IsOk());
  }
  {
    ASSERT_OK_AND_ASSIGN(
        auto fd,
        dcfs::BackingOpenat(dcfs::DirFd::Cwd(), ballast,
                            O_RDWR | O_CREAT | O_TRUNC, kOwnerReadWrite));
    ASSERT_OK_AND_ASSIGN(auto n,
                         dcfs::BackingWrite(fd, page.data(), page.size()));
    ASSERT_EQ(n, page.size());
    EXPECT_THAT(dcfs::BackingFsync(fd), IsOk());
  }
  ASSERT_OK_AND_ASSIGN(auto target_st,
                       dcfs::BackingFstatat(dcfs::DirFd::Cwd(), target));
  std::string identity =
      absl::StrCat("file=", major(target_st.st_dev), ":",
                   minor(target_st.st_dev), "/", target_st.st_ino, "/");
  // The ballast's own (dev, inode) identity, so its per-file rows can be
  // asserted: it is the only file that issues readv, writev, preadv or
  // pwritev, so a missing or inlined vfs_readv/vfs_writev return probe would
  // show up here.
  ASSERT_OK_AND_ASSIGN(auto ballast_st,
                       dcfs::BackingFstatat(dcfs::DirFd::Cwd(), ballast));
  std::string ballast_identity =
      absl::StrCat("file=", major(ballast_st.st_dev), ":",
                   minor(ballast_st.st_dev), "/", ballast_st.st_ino, "/");
  std::string warm;
  std::string cold;
  std::string wrote;
  VfsWindow(device, cgroup_st.st_ino, target, ballast, page, scratch,
            /*read=*/true);
  ASSERT_OK_AND_ASSIGN(warm, dcfs::ReadFileToString("/tmp/cost-file-vfs"));
  WriteControl("/proc/sys/vm/drop_caches", "3");
  VfsWindow(device, cgroup_st.st_ino, target, ballast, page, scratch,
            /*read=*/true);
  ASSERT_OK_AND_ASSIGN(cold, dcfs::ReadFileToString("/tmp/cost-file-vfs"));
  VfsWindow(device, cgroup_st.st_ino, target, ballast, page, scratch,
            /*read=*/false);
  ASSERT_OK_AND_ASSIGN(wrote, dcfs::ReadFileToString("/tmp/cost-file-vfs"));
  // Read window: the target's 8 full preads (32768) plus the 2048-byte pread
  // across EOF are 34816 bytes in 9 reads; the ballast adds 3 reads (12288)
  // and 3 writes (12288).
  for (const std::string &report : {warm, cold}) {
    EXPECT_THAT(
        absl::StrSplit(report, '\n'),
        Contains(AllOf(HasSubstr("COST-FILE-VFS-READ " + identity),
                       HasSubstr(absl::StrCat(
                           "/vfs-target bytes=", kWindowBytes + kEofReadBytes,
                           " count=", kWindowPages + 1)))))
        << report;
    ExpectBallastRows(report, ballast_identity);
    ExpectHeaderAtLeast(report, (kWindowPages + 1) + kBallastCalls,
                        kWindowBytes + kEofReadBytes + kBallastBytes,
                        kBallastCalls, kBallastBytes);
  }
  // Write window: the target's O_WRONLY fd's read fails (count + 1, bytes 0)
  // and its 8 pwrites are 32768 bytes in 8 writes; the ballast adds the same
  // 3 reads and 3 writes as the read window.
  EXPECT_THAT(absl::StrSplit(wrote, '\n'),
              Contains(AllOf(HasSubstr("COST-FILE-VFS-READ " + identity),
                             HasSubstr("/vfs-target bytes=0 count=1"))))
      << wrote;
  EXPECT_THAT(
      absl::StrSplit(wrote, '\n'),
      Contains(AllOf(HasSubstr("COST-FILE-VFS-WRITE " + identity),
                     HasSubstr(absl::StrCat("/vfs-target bytes=", kWindowBytes,
                                            " count=", kWindowPages)))))
      << wrote;
  ExpectBallastRows(wrote, ballast_identity);
  ExpectHeaderAtLeast(wrote, 1 + kBallastCalls, kBallastBytes,
                      kWindowPages + kBallastCalls,
                      kWindowBytes + kBallastBytes);
}

// Each pipe is a fresh pipefs inode that no process ever opened by name, so a
// per-file row for every one would grow with the number of pipes a workload
// makes (a shell pipeline's, in the guest scripts) and fill any map. The
// per-file rows are for regular files, as the bio meter's are; the total
// counts every write. 200 pipes exceed the 64 rows the map holds.
TEST(CostCollectionGuestTest, PipeWritesDoNotFillThePerFileRows) {
  ASSERT_OK_AND_ASSIGN(auto device,
                       dcfs::ReadFileToString("/sys/block/vdb/dev"));
  ASSERT_OK_AND_ASSIGN(auto st, CgroupStat());
  ASSERT_THAT(dcfs::RunCommand({kHelper, "start",
                                std::string(absl::StripAsciiWhitespace(device)),
                                absl::StrCat(st.st_ino), "8192", "64"}),
              IsOk());
  auto finish = absl::Cleanup(
      [] { EXPECT_THAT(dcfs::RunCommand({kHelper, "finish"}), IsOk()); });
  for (size_t i = 0; i < kManyFiles; ++i) {
    int ends[2];
    ASSERT_EQ(::pipe2(ends, O_CLOEXEC), 0);
    EXPECT_EQ(::write(ends[1], "x", 1), 1);
    ::close(ends[0]);
    ::close(ends[1]);
  }
  std::move(finish).Invoke();
  ASSERT_OK_AND_ASSIGN(auto report,
                       dcfs::ReadFileToString("/tmp/cost-file-vfs"));
  ExpectHeaderAtLeast(report, 0, 0, kManyFiles, kManyFiles);
}

// A file on tmpfs (the guest's /tmp) is one the reports never keep a row for
// (SumVfsFiles: it has no device of its own), and
// the testonly daemon makes a new one at each write of its counters file
// (dcfs/testonly/cost_counter.cc), tens of thousands in a long guest: a name
// and a per-file row for each would fill any map. The total counts every
// write. 200 files exceed the 64 rows the map holds.
TEST(CostCollectionGuestTest, WritesToTmpfsFilesDoNotFillThePerFileRows) {
  ASSERT_OK_AND_ASSIGN(auto device,
                       dcfs::ReadFileToString("/sys/block/vdb/dev"));
  ASSERT_OK_AND_ASSIGN(auto st, CgroupStat());
  ASSERT_THAT(dcfs::RunCommand({kHelper, "start",
                                std::string(absl::StripAsciiWhitespace(device)),
                                absl::StrCat(st.st_ino), "8192", "64"}),
              IsOk());
  auto finish = absl::Cleanup(
      [] { EXPECT_THAT(dcfs::RunCommand({kHelper, "finish"}), IsOk()); });
  for (size_t i = 0; i < kManyFiles; ++i) {
    ASSERT_THAT(
        dcfs::WriteStringToFile(absl::StrCat("/tmp/no-device-", i), "x"),
        IsOk());
  }
  std::move(finish).Invoke();
  ASSERT_OK_AND_ASSIGN(auto report,
                       dcfs::ReadFileToString("/tmp/cost-file-vfs"));
  ExpectHeaderAtLeast(report, 0, 0, kManyFiles, kManyFiles);
}

// Only tmpfs is left out: a file of another filesystem with an anonymous
// device number (btrfs is one; procfs is the one every guest has) keeps its
// per-file row, with its name.
TEST(CostCollectionGuestTest,
     WritesToAnAnonymousDeviceFileOtherThanTmpfsHaveARow) {
  ASSERT_OK_AND_ASSIGN(auto device,
                       dcfs::ReadFileToString("/sys/block/vdb/dev"));
  ASSERT_OK_AND_ASSIGN(auto st, CgroupStat());
  ASSERT_THAT(dcfs::RunCommand({kHelper, "start",
                                std::string(absl::StripAsciiWhitespace(device)),
                                absl::StrCat(st.st_ino), "8192", "64"}),
              IsOk());
  auto finish = absl::Cleanup(
      [] { EXPECT_THAT(dcfs::RunCommand({kHelper, "finish"}), IsOk()); });
  WriteControl("/proc/sys/vm/drop_caches", "1");
  std::move(finish).Invoke();
  ASSERT_OK_AND_ASSIGN(auto report,
                       dcfs::ReadFileToString("/tmp/cost-file-vfs"));
  EXPECT_THAT(absl::StrSplit(report, '\n'),
              Contains(AllOf(HasSubstr("COST-FILE-VFS-WRITE file=0:"),
                             HasSubstr("/drop_caches bytes=1 count=1"))))
      << report;
}

// Nothing but the loop's own fsync may write the pages it dirties: a bio is
// charged to the cgroup of the task that submits it (the guest has no
// CONFIG_MEMCG), so a page a flusher thread writes first is charged to the
// root cgroup, and its fsync finds nothing to write. On Linux 6.12.122 the
// flusher did (10 of 420 runs), while the disk's share of the background
// threshold was 0; the disk's min_ratio is added to the share, and stays
// below 100 (docs/design.md, "Whose cgroup a write is charged to").
constexpr char kWritebackShare[] = "50";
constexpr char kNoWritebackShare[] = "0";

// The ring is per CPU: this thread runs on `cpu` for the writes below, every
// fsync of which submits its data bio from it, so they all land in that
// CPU's ring, and its stats are the ones read.
void StalledReaderAndMinimumBufferPreserveCountOn(int cpu) {
  cpu_set_t only;
  CPU_ZERO(&only);
  CPU_SET(cpu, &only);
  ASSERT_THAT(dcfs::syscalls::sched_setaffinity(0, only), IsOk());
  ASSERT_OK_AND_ASSIGN(std::string cgroup, EnvValue("COST_CGROUP"));
  ASSERT_OK_AND_ASSIGN(std::string tmpdir, EnvValue("TEST_TMPDIR"));
  ASSERT_OK_AND_ASSIGN(auto st,
                       dcfs::BackingFstatat(dcfs::DirFd::Cwd(), cgroup));
  ASSERT_OK_AND_ASSIGN(auto device,
                       dcfs::ReadFileToString("/sys/block/vdb/dev"));
  device = std::string(absl::StripAsciiWhitespace(device));
  std::string min_ratio = absl::StrCat("/sys/class/bdi/", device, "/min_ratio");
  WriteControl(min_ratio, kWritebackShare);
  absl::Cleanup release([&] { WriteControl(min_ratio, kNoWritebackShare); });
  // ftrace.rst buffer_size_kb: 1 requests the minimum sub-buffer allocation.
  // No trace reader is ever opened. Enabling bio events deliberately fills
  // the tiny ring, while BPF maps must continue counting independently.
  for (std::string size : {"8192", "1"}) {
    ASSERT_THAT(dcfs::RunCommand(
                    {kHelper, "start", device, absl::StrCat(st.st_ino), size}),
                IsOk());
    WriteControl(absl::StrCat(kInstance, "/events/dcfs_cost/bio_queue/enable"),
                 "1");
    std::string path = absl::StrCat(tmpdir, "/buffer-", size, "-shm");
    ASSERT_OK_AND_ASSIGN(
        auto fd,
        dcfs::BackingOpenat(dcfs::DirFd::Cwd(), path,
                            O_RDWR | O_CREAT | O_TRUNC, kOwnerReadWrite));
    // Repeated page-zero writeback, the budget's original regression.
    std::string page(kPageSize, 'x');
    for (size_t i = 0; i < kShmWrites; ++i) {
      ASSERT_OK_AND_ASSIGN(
          auto n, dcfs::BackingPwrite(fd, page.data(), page.size(), 0));
      ASSERT_EQ(n, page.size());
      EXPECT_THAT(dcfs::BackingFsync(fd), IsOk());
    }
    for (std::string name :
         {"db", "db-wal", "db-shm-suffix", "odd\n\xff-shm-suffix"}) {
      ASSERT_OK_AND_ASSIGN(
          auto counted, dcfs::BackingOpenat(
                            dcfs::DirFd::Cwd(), absl::StrCat(tmpdir, "/", name),
                            O_RDWR | O_CREAT | O_TRUNC, kOwnerReadWrite));
      ASSERT_OK_AND_ASSIGN(
          auto n, dcfs::BackingPwrite(counted, page.data(), page.size(), 0));
      ASSERT_EQ(n, page.size());
      EXPECT_THAT(dcfs::BackingFsync(counted), IsOk());
    }
    // The minimum ring is two sub-buffers of one page, at most 8192 bytes,
    // and a bio_queue event is at least 20 bytes (the ring's 4-byte header,
    // a trace_entry and the probe's ip), so it holds at most 409 events
    // (kernel/trace/ring_buffer.c, ring_buffer_resize: "a minimum of two
    // pages"). Every fsync of a freshly dirtied page submits at least one
    // bio, and every bio is an event, so the 128 shm writes above and 400
    // further synced writes (of a file whose name is not "-shm", so they
    // stay out of the excluded bytes) overrun the ring however the
    // journal's or writeback's extra bios fall.
    {
      ASSERT_OK_AND_ASSIGN(
          auto filler,
          dcfs::BackingOpenat(dcfs::DirFd::Cwd(),
                              absl::StrCat(tmpdir, "/filler-", size),
                              O_RDWR | O_CREAT | O_TRUNC, kOwnerReadWrite));
      for (size_t i = 0; i < kFillerWrites; ++i) {
        ASSERT_OK_AND_ASSIGN(
            auto n, dcfs::BackingPwrite(filler, page.data(), page.size(), 0));
        ASSERT_EQ(n, page.size());
        EXPECT_THAT(dcfs::BackingFsync(filler), IsOk());
      }
    }
    ASSERT_OK_AND_ASSIGN(auto stats,
                         dcfs::ReadFileToString(absl::StrCat(
                             kInstance, "/per_cpu/cpu", cpu, "/stats")));
    if (size == "1") {
      EXPECT_THAT(CheckTraceStats(stats),
                  absl_testing::StatusIs(absl::StatusCode::kDataLoss));
    } else {
      EXPECT_THAT(CheckTraceStats(stats), IsOk());
    }
    ASSERT_THAT(
        dcfs::RunCommand({kHelper, "finish", device, absl::StrCat(st.st_ino)}),
        IsOk());
    ASSERT_OK_AND_ASSIGN(auto ledger,
                         dcfs::ReadFileToString("/tmp/cost-file-writes"));
    std::string excluded =
        absl::StrCat("excluded_bytes=", kShmWrites * kPageSize, "\n");
    EXPECT_NE(ledger.find(excluded), std::string::npos) << ledger;
  }
}

// The program was attached once, and counts on every CPU.
TEST(CostCollectionGuestTest, StalledReaderAndMinimumBufferPreserveCount) {
  auto cpus = sysconf(_SC_NPROCESSORS_ONLN);
  ASSERT_GT(cpus, 0);
  for (int cpu = 0; cpu < cpus; ++cpu) {
    StalledReaderAndMinimumBufferPreserveCountOn(cpu);
    if (HasFatalFailure()) return;
  }
}

TEST(CostCollectionGuestTest, FullKernelMapFailsClosed) {
  ASSERT_OK_AND_ASSIGN(auto device,
                       dcfs::ReadFileToString("/sys/block/vdb/dev"));
  ASSERT_OK_AND_ASSIGN(auto st, CgroupStat());
  ASSERT_OK_AND_ASSIGN(std::string tmpdir, EnvValue("TEST_TMPDIR"));
  // One raw device key and one file key cannot fit in a one-entry sum map.
  ASSERT_THAT(dcfs::RunCommand({kHelper, "start",
                                std::string(absl::StripAsciiWhitespace(device)),
                                absl::StrCat(st.st_ino), "1", "1"}),
              IsOk());
  ASSERT_OK_AND_ASSIGN(
      auto fd,
      dcfs::BackingOpenat(dcfs::DirFd::Cwd(), absl::StrCat(tmpdir, "/full-shm"),
                          O_WRONLY | O_CREAT | O_TRUNC, kOwnerReadWrite));
  std::string page(kPageSize, 'x');
  ASSERT_OK_AND_ASSIGN(auto n,
                       dcfs::BackingWrite(fd, page.data(), page.size()));
  ASSERT_EQ(n, page.size());
  EXPECT_THAT(dcfs::BackingFsync(fd), IsOk());
  EXPECT_THAT(dcfs::RunCommand({kHelper, "finish"}),
              absl_testing::StatusIs(absl::StatusCode::kInternal));
}

}  // namespace
