// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
// include-cleaner attributes struct iovec to this header, not <sys/uio.h>.
#include <bits/types/struct_iovec.h>
#include <fcntl.h>
#include <sys/stat.h>
#include <sys/sysmacros.h>
#include <unistd.h>

#include <cerrno>
#include <cstdint>
#include <cstdlib>
#include <string>
#include <string_view>
#include <vector>

#include "absl/cleanup/cleanup.h"
#include "absl/container/flat_hash_set.h"
#include "absl/status/status_macros.h"
#include "absl/status/status_matchers.h"
#include "absl/strings/ascii.h"
#include "absl/strings/match.h"
#include "absl/strings/numbers.h"
#include "absl/strings/str_cat.h"
#include "absl/strings/str_split.h"
#include "dcfs/backing_syscalls.h"
#include "dcfs/status.h"
#include "dcfs/testonly/assert_ok_and_assign.h"
#include "dcfs/testonly/files.h"
#include "dcfs/testonly/process.h"
#include "gmock/gmock.h"
#include "gtest/gtest.h"

namespace {

using ::absl_testing::IsOk;
using ::testing::AllOf;
using ::testing::Contains;
using ::testing::HasSubstr;
constexpr char kInstance[] = "/sys/kernel/tracing/instances/dcfs_cost";
constexpr char kHelper[] = "/test/data/cost_attribution";

absl::Status CheckTraceStats(std::string_view stats) {
  // Documentation/trace/ftrace.rst: per_cpu/cpu*/stats loss counters.
  absl::flat_hash_set<std::string_view> required = {"overrun", "commit overrun",
                                                    "dropped events"};
  for (std::string_view line : absl::StrSplit(stats, '\n')) {
    const size_t colon = line.find(':');
    if (colon == std::string_view::npos) continue;
    const auto key = absl::StripAsciiWhitespace(line.substr(0, colon));
    if (!required.erase(key)) continue;
    uint64_t value = 0;
    if (!absl::SimpleAtoi(absl::StripAsciiWhitespace(line.substr(colon + 1)),
                          &value))
      return dcfs::InvalidArgumentErrorBuilder() << "invalid ring loss counter";
    if (value != 0)
      return absl::StatusBuilder(absl::StatusCode::kDataLoss) << "ring overran";
  }
  if (!required.empty())
    return dcfs::InvalidArgumentErrorBuilder() << "missing ring loss counters";
  return absl::OkStatus();
}

TEST(CostCollectionGuestTest, ReadsRingLossCounters) {
  constexpr std::string_view kClean =
      "entries: 123\noverrun: 0\ncommit overrun: 0\ndropped events: 0\n";
  EXPECT_THAT(CheckTraceStats(kClean), IsOk());
  for (std::string_view invalid : {"overrun: 0", "overrun: invalid"})
    EXPECT_THAT(CheckTraceStats(invalid),
                absl_testing::StatusIs(absl::StatusCode::kInvalidArgument));
  for (std::string_view field : {"overrun", "commit overrun", "dropped events"})
    EXPECT_THAT(CheckTraceStats(absl::StrCat(field, ": 1\n", kClean)),
                absl_testing::StatusIs(absl::StatusCode::kDataLoss));
}

TEST(CostCollectionGuestTest, OrdinaryDiskGuestHasNoAttribution) {
  const char *cgroup = std::getenv("COST_CGROUP");
  ASSERT_NE(cgroup, nullptr);
  EXPECT_THAT(dcfs::testonly::RunCommand(
                  {"/bin/cost_report", "counts", cgroup, "", ""}),
              IsOk());
  EXPECT_THAT(dcfs::testonly::RunCommand(
                  {"/bin/cost_report", "report", cgroup, "", "", "0 0 0 0 0"}),
              IsOk());
  EXPECT_THAT(
      dcfs::backing::Fstatat(dcfs::DirFd::Cwd(), "/bin/cost_attribution")
          .status(),
      absl_testing::StatusIs(absl::StatusCode::kNotFound));
  EXPECT_THAT(dcfs::backing::Fstatat(dcfs::DirFd::Cwd(), kInstance).status(),
              absl_testing::StatusIs(absl::StatusCode::kNotFound));
  EXPECT_THAT(
      dcfs::backing::Fstatat(dcfs::DirFd::Cwd(), "/tmp/cost-attribution.sock")
          .status(),
      absl_testing::StatusIs(absl::StatusCode::kNotFound));
  ASSERT_OK_AND_ASSIGN(auto mounts,
                       dcfs::testonly::ReadFileToString("/proc/mounts"));
  EXPECT_FALSE(absl::StrContains(mounts, " tracefs "));
}

TEST(CostCollectionGuestTest, DuplicateAndStaleStartsFail) {
  ASSERT_OK_AND_ASSIGN(auto device,
                       dcfs::testonly::ReadFileToString("/sys/block/vdb/dev"));
  ASSERT_OK_AND_ASSIGN(
      auto st,
      dcfs::backing::Fstatat(dcfs::DirFd::Cwd(), std::getenv("COST_CGROUP")));
  const std::vector<std::string> start = {
      kHelper, "start", std::string(absl::StripAsciiWhitespace(device)),
      absl::StrCat(st.st_ino)};
  ASSERT_THAT(dcfs::testonly::RunCommand(start), IsOk());
  EXPECT_THAT(dcfs::testonly::RunCommand(start),
              absl_testing::StatusIs(absl::StatusCode::kInternal));
  ASSERT_THAT(dcfs::testonly::RunCommand({kHelper, "finish"}), IsOk());
  ASSERT_OK_AND_ASSIGN(
      auto stale,
      dcfs::backing::Openat(dcfs::DirFd::Cwd(), "/tmp/cost-attribution.sock",
                            O_WRONLY | O_CREAT | O_EXCL, 0600));
  EXPECT_THAT(dcfs::testonly::RunCommand(start),
              absl_testing::StatusIs(absl::StatusCode::kInternal));
  EXPECT_THAT(dcfs::backing::Unlinkat(dcfs::DirFd::Cwd(),
                                      "/tmp/cost-attribution.sock", 0),
              IsOk());
}

TEST(CostCollectionGuestTest, FailedStartCleansUpBeforeAnotherStart) {
  ASSERT_OK_AND_ASSIGN(auto device,
                       dcfs::testonly::ReadFileToString("/sys/block/vdb/dev"));
  ASSERT_OK_AND_ASSIGN(
      auto st,
      dcfs::backing::Fstatat(dcfs::DirFd::Cwd(), std::getenv("COST_CGROUP")));
  device = std::string(absl::StripAsciiWhitespace(device));
  for (const bool early : {true, false}) {
    // Invalid cgroup fails after mount; invalid buffer size fails after both
    // probes and the instance exist. These are real command validation paths.
    EXPECT_THAT(
        dcfs::testonly::RunCommand({kHelper, "start", device,
                                    early ? "invalid" : absl::StrCat(st.st_ino),
                                    early ? "1" : "invalid"}),
        absl_testing::StatusIs(absl::StatusCode::kInternal));
    EXPECT_THAT(
        dcfs::backing::Fstatat(dcfs::DirFd::Cwd(), "/tmp/cost-attribution.sock")
            .status(),
        absl_testing::StatusIs(absl::StatusCode::kNotFound));
    EXPECT_THAT(dcfs::backing::Fstatat(dcfs::DirFd::Cwd(), kInstance).status(),
                absl_testing::StatusIs(absl::StatusCode::kNotFound));
    ASSERT_THAT(dcfs::testonly::RunCommand(
                    {kHelper, "start", device, absl::StrCat(st.st_ino)}),
                IsOk());
    ASSERT_THAT(dcfs::testonly::RunCommand({kHelper, "finish"}), IsOk());
  }
}

void WriteControl(const std::string &path, const std::string &value) {
  ASSERT_OK_AND_ASSIGN(
      auto fd, dcfs::backing::Openat(dcfs::DirFd::Cwd(), path, O_WRONLY));
  ASSERT_OK_AND_ASSIGN(auto n,
                       dcfs::backing::Write(fd, value.data(), value.size()));
  ASSERT_EQ(n, value.size());
}

TEST(CostCollectionGuestTest, ReportsNamedAndUnnamedFileReads) {
  ASSERT_OK_AND_ASSIGN(auto device,
                       dcfs::testonly::ReadFileToString("/sys/block/vdb/dev"));
  ASSERT_OK_AND_ASSIGN(
      auto st,
      dcfs::backing::Fstatat(dcfs::DirFd::Cwd(), std::getenv("COST_CGROUP")));
  std::string root = std::getenv("TEST_TMPDIR");
  std::string page(4096, 'r');
  for (std::string_view name : {"named-read", "unnamed-read"}) {
    ASSERT_OK_AND_ASSIGN(
        auto fd,
        dcfs::backing::Openat(dcfs::DirFd::Cwd(), absl::StrCat(root, "/", name),
                              O_RDWR | O_CREAT | O_TRUNC, 0600));
    ASSERT_OK_AND_ASSIGN(auto n,
                         dcfs::backing::Write(fd, page.data(), page.size()));
    ASSERT_EQ(n, page.size());
    EXPECT_THAT(dcfs::backing::Fsync(fd), IsOk());
  }
  // Open before collection so the probe sees the inode but no basename.
  ASSERT_OK_AND_ASSIGN(
      auto unnamed,
      dcfs::backing::Openat(dcfs::DirFd::Cwd(),
                            absl::StrCat(root, "/unnamed-read"), O_RDONLY));
  WriteControl("/proc/sys/vm/drop_caches", "3");
  ASSERT_THAT(
      dcfs::testonly::RunCommand(
          {kHelper, "start", std::string(absl::StripAsciiWhitespace(device)),
           absl::StrCat(st.st_ino)}),
      IsOk());
  ASSERT_OK_AND_ASSIGN(
      auto named,
      dcfs::backing::Openat(dcfs::DirFd::Cwd(),
                            absl::StrCat(root, "/named-read"), O_RDONLY));
  for (const auto *fd : {&named, &unnamed}) {
    ASSERT_OK_AND_ASSIGN(
        auto n, dcfs::backing::Pread(*fd, page.data(), page.size(), 0));
    EXPECT_EQ(n, page.size());
  }
  ASSERT_THAT(dcfs::testonly::RunCommand({kHelper, "finish"}), IsOk());
  ASSERT_OK_AND_ASSIGN(
      auto report, dcfs::testonly::ReadFileToString("/tmp/cost-file-reads"));
  for (std::string_view name : {"named-read", "unnamed-read"}) {
    ASSERT_OK_AND_ASSIGN(auto info,
                         dcfs::backing::Fstatat(dcfs::DirFd::Cwd(),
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
      auto fd, dcfs::backing::Openat(dcfs::DirFd::Cwd(), ballast, O_RDWR));
  struct iovec in = {.iov_base = scratch.data(), .iov_len = scratch.size()};
  struct iovec out = {.iov_base = page.data(), .iov_len = page.size()};
  ASSERT_OK_AND_ASSIGN(auto got, dcfs::backing::Readv(fd, &in, 1));
  EXPECT_EQ(got, 4096u);
  ASSERT_OK_AND_ASSIGN(auto put, dcfs::backing::Writev(fd, &out, 1));
  EXPECT_EQ(put, 4096u);
  ASSERT_OK_AND_ASSIGN(auto gotv, dcfs::backing::Preadv(fd, &in, 1, 0));
  EXPECT_EQ(gotv, 4096u);
  ASSERT_OK_AND_ASSIGN(auto putv, dcfs::backing::Pwritev(fd, &out, 1, 0));
  EXPECT_EQ(putv, 4096u);
  ASSERT_OK_AND_ASSIGN(
      auto n, dcfs::backing::Pread(fd, scratch.data(), scratch.size(), 0));
  EXPECT_EQ(n, scratch.size());
  ASSERT_OK_AND_ASSIGN(auto w,
                       dcfs::backing::Pwrite(fd, page.data(), page.size(), 0));
  EXPECT_EQ(w, page.size());
  EXPECT_THAT(dcfs::backing::Fsync(fd), IsOk());
}

// The meter is never left armed: `finish` runs when `VfsWindow` returns, an
// ASSERT_ inside it or not, so the next window's start is not refused as
// a duplicate (DuplicateAndStaleStartsFail).
void VfsWindow(const std::string &device, uint64_t cgroup_ino,
               const std::string &target, const std::string &ballast,
               std::string &page, std::string &scratch, bool read) {
  EXPECT_THAT(dcfs::testonly::RunCommand(
                  {kHelper, "start", device, absl::StrCat(cgroup_ino)}),
              IsOk());
  auto finish = absl::Cleanup([] {
    EXPECT_THAT(dcfs::testonly::RunCommand({kHelper, "finish"}), IsOk());
  });
  ASSERT_OK_AND_ASSIGN(auto fd,
                       dcfs::backing::Openat(dcfs::DirFd::Cwd(), target,
                                             read ? O_RDONLY : O_WRONLY));
  for (int i = 0; i < 8; ++i) {
    if (read) {
      ASSERT_OK_AND_ASSIGN(auto n,
                           dcfs::backing::Pread(fd, scratch.data(), page.size(),
                                                i * page.size()));
      EXPECT_EQ(n, page.size());
    } else {
      ASSERT_OK_AND_ASSIGN(
          auto n,
          dcfs::backing::Pwrite(fd, page.data(), page.size(), i * page.size()));
      EXPECT_EQ(n, page.size());
    }
  }
  if (read) {
    // A pread across EOF: 4096 requested at offset 30720 of the 32768-byte
    // target returns the 2048 bytes that remain. The meter counts the bytes
    // the syscall actually returned, not the count it asked for.
    ASSERT_OK_AND_ASSIGN(auto n,
                         dcfs::backing::Pread(fd, scratch.data(), page.size(),
                                              7 * page.size() + 2048));
    EXPECT_EQ(n, 2048);
  } else {
    // A read on the O_WRONLY fd fails with EBADF. The meter still counts the
    // returned call: count + 1 with zero bytes (vfs_add's max(ret, 0)), so a
    // failed read is a read that moved nothing, not a read that is skipped.
    EXPECT_EQ(
        dcfs::StatusToErrno(
            dcfs::backing::Read(fd, scratch.data(), page.size()).status()),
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
  EXPECT_THAT(
      absl::StrSplit(report, '\n'),
      Contains(AllOf(HasSubstr("COST-FILE-VFS-READ " + ballast_identity),
                     HasSubstr("/vfs-ballast bytes=12288 count=3"))))
      << report;
  EXPECT_THAT(
      absl::StrSplit(report, '\n'),
      Contains(AllOf(HasSubstr("COST-FILE-VFS-WRITE " + ballast_identity),
                     HasSubstr("/vfs-ballast bytes=12288 count=3"))))
      << report;
}

// The header totals are a whole-cgroup sum: the target plus the ballast,
// plus the collector's own startup reads (its BPF object and its /proc and
// /sys lookups), which the window cannot keep out of the cgroup. So the test
// asserts them as a lower bound, at least the target plus the ballast; the
// per-file rows above pin the exact per-file counts and are what catch a
// missing or inlined vfs_readv/vfs_writev return probe.
void ExpectHeaderAtLeast(const std::string &report, int reads, int read_bytes,
                         int writes, int write_bytes) {
  int got_reads = 0;
  int got_read_bytes = 0;
  int got_writes = 0;
  int got_write_bytes = 0;
  for (std::string_view line : absl::StrSplit(report, '\n')) {
    if (!absl::StartsWith(line, "vfs_reads=")) continue;
    for (std::string_view kv : absl::StrSplit(line, ' ')) {
      size_t eq = kv.find('=');
      if (eq == std::string_view::npos) continue;
      int n = 0;
      if (!absl::SimpleAtoi(kv.substr(eq + 1), &n)) continue;
      std::string_view key = kv.substr(0, eq);
      if (key == "vfs_reads")
        got_reads = n;
      else if (key == "vfs_read_bytes")
        got_read_bytes = n;
      else if (key == "vfs_writes")
        got_writes = n;
      else if (key == "vfs_write_bytes")
        got_write_bytes = n;
    }
  }
  EXPECT_THAT(report, HasSubstr("vfs_reads=")) << report;
  EXPECT_GE(got_reads, reads) << report;
  EXPECT_GE(got_read_bytes, read_bytes) << report;
  EXPECT_GE(got_writes, writes) << report;
  EXPECT_GE(got_write_bytes, write_bytes) << report;
}

TEST(CostCollectionGuestTest, VfsMeterCountsReturnedBytesWarmAndCold) {
  const char *cgroup = std::getenv("COST_CGROUP");
  ASSERT_NE(cgroup, nullptr) << "COST_CGROUP is not set";
  const char *tmpdir = std::getenv("TEST_TMPDIR");
  ASSERT_NE(tmpdir, nullptr) << "TEST_TMPDIR is not set";
  ASSERT_OK_AND_ASSIGN(auto device,
                       dcfs::testonly::ReadFileToString("/sys/block/vdb/dev"));
  device = std::string(absl::StripAsciiWhitespace(device));
  ASSERT_OK_AND_ASSIGN(auto cgroup_st,
                       dcfs::backing::Fstatat(dcfs::DirFd::Cwd(), cgroup));
  std::string root = tmpdir;
  std::string target = absl::StrCat(root, "/vfs-target");
  std::string ballast = absl::StrCat(root, "/vfs-ballast");
  std::string page(4096, 'v');
  std::string scratch(4096, '\0');
  // Eight pages so the window's target transfer is 32768 bytes in either
  // direction; the ballast carries the vectored calls the target never
  // issues.
  {
    ASSERT_OK_AND_ASSIGN(
        auto fd, dcfs::backing::Openat(dcfs::DirFd::Cwd(), target,
                                       O_RDWR | O_CREAT | O_TRUNC, 0600));
    for (int i = 0; i < 8; ++i) {
      ASSERT_OK_AND_ASSIGN(
          auto n,
          dcfs::backing::Pwrite(fd, page.data(), page.size(), i * page.size()));
      ASSERT_EQ(n, page.size());
    }
    EXPECT_THAT(dcfs::backing::Fsync(fd), IsOk());
  }
  {
    ASSERT_OK_AND_ASSIGN(
        auto fd, dcfs::backing::Openat(dcfs::DirFd::Cwd(), ballast,
                                       O_RDWR | O_CREAT | O_TRUNC, 0600));
    ASSERT_OK_AND_ASSIGN(auto n,
                         dcfs::backing::Write(fd, page.data(), page.size()));
    ASSERT_EQ(n, page.size());
    EXPECT_THAT(dcfs::backing::Fsync(fd), IsOk());
  }
  ASSERT_OK_AND_ASSIGN(auto target_st,
                       dcfs::backing::Fstatat(dcfs::DirFd::Cwd(), target));
  std::string identity =
      absl::StrCat("file=", major(target_st.st_dev), ":",
                   minor(target_st.st_dev), "/", target_st.st_ino, "/");
  // The ballast's own (dev, inode) identity, so its per-file rows can be
  // asserted: it is the only file that issues readv, writev, preadv or
  // pwritev, so a missing or inlined vfs_readv/vfs_writev return probe would
  // show up here.
  ASSERT_OK_AND_ASSIGN(auto ballast_st,
                       dcfs::backing::Fstatat(dcfs::DirFd::Cwd(), ballast));
  std::string ballast_identity =
      absl::StrCat("file=", major(ballast_st.st_dev), ":",
                   minor(ballast_st.st_dev), "/", ballast_st.st_ino, "/");
  std::string warm;
  std::string cold;
  std::string wrote;
  VfsWindow(device, cgroup_st.st_ino, target, ballast, page, scratch,
            /*read=*/true);
  ASSERT_OK_AND_ASSIGN(warm,
                       dcfs::testonly::ReadFileToString("/tmp/cost-file-vfs"));
  WriteControl("/proc/sys/vm/drop_caches", "3");
  VfsWindow(device, cgroup_st.st_ino, target, ballast, page, scratch,
            /*read=*/true);
  ASSERT_OK_AND_ASSIGN(cold,
                       dcfs::testonly::ReadFileToString("/tmp/cost-file-vfs"));
  VfsWindow(device, cgroup_st.st_ino, target, ballast, page, scratch,
            /*read=*/false);
  ASSERT_OK_AND_ASSIGN(wrote,
                       dcfs::testonly::ReadFileToString("/tmp/cost-file-vfs"));
  // Read window: the target's 8 full preads (32768) plus the 2048-byte pread
  // across EOF are 34816 bytes in 9 reads; the ballast adds 3 reads (12288)
  // and 3 writes (12288).
  for (const std::string &report : {warm, cold}) {
    EXPECT_THAT(absl::StrSplit(report, '\n'),
                Contains(AllOf(HasSubstr("COST-FILE-VFS-READ " + identity),
                               HasSubstr("/vfs-target bytes=34816 count=9"))))
        << report;
    ExpectBallastRows(report, ballast_identity);
    ExpectHeaderAtLeast(report, 12, 47104, 3, 12288);
  }
  // Write window: the target's O_WRONLY fd's read fails (count + 1, bytes 0)
  // and its 8 pwrites are 32768 bytes in 8 writes; the ballast adds the same
  // 3 reads and 3 writes as the read window.
  EXPECT_THAT(absl::StrSplit(wrote, '\n'),
              Contains(AllOf(HasSubstr("COST-FILE-VFS-READ " + identity),
                             HasSubstr("/vfs-target bytes=0 count=1"))))
      << wrote;
  EXPECT_THAT(absl::StrSplit(wrote, '\n'),
              Contains(AllOf(HasSubstr("COST-FILE-VFS-WRITE " + identity),
                             HasSubstr("/vfs-target bytes=32768 count=8"))))
      << wrote;
  ExpectBallastRows(wrote, ballast_identity);
  ExpectHeaderAtLeast(wrote, 4, 12288, 11, 45056);
}

// Each pipe is a fresh pipefs inode that no process ever opened by name, so a
// per-file row for every one would grow with the number of pipes a workload
// makes (a shell pipeline's, in the guest scripts) and fill any map. The
// per-file rows are for regular files, as the bio meter's are; the total
// counts every write. 200 pipes exceed the 64 rows the map holds.
TEST(CostCollectionGuestTest, PipeWritesDoNotFillThePerFileRows) {
  ASSERT_OK_AND_ASSIGN(auto device,
                       dcfs::testonly::ReadFileToString("/sys/block/vdb/dev"));
  ASSERT_OK_AND_ASSIGN(
      auto st,
      dcfs::backing::Fstatat(dcfs::DirFd::Cwd(), std::getenv("COST_CGROUP")));
  ASSERT_THAT(
      dcfs::testonly::RunCommand(
          {kHelper, "start", std::string(absl::StripAsciiWhitespace(device)),
           absl::StrCat(st.st_ino), "8192", "64"}),
      IsOk());
  auto finish = absl::Cleanup([] {
    EXPECT_THAT(dcfs::testonly::RunCommand({kHelper, "finish"}), IsOk());
  });
  for (int i = 0; i < 200; ++i) {
    int ends[2];
    ASSERT_EQ(::pipe2(ends, O_CLOEXEC), 0);
    EXPECT_EQ(::write(ends[1], "x", 1), 1);
    ::close(ends[0]);
    ::close(ends[1]);
  }
  std::move(finish).Invoke();
  ASSERT_OK_AND_ASSIGN(auto report,
                       dcfs::testonly::ReadFileToString("/tmp/cost-file-vfs"));
  ExpectHeaderAtLeast(report, 0, 0, 200, 200);
}

// A file on tmpfs (the guest's /tmp) is one the reports never keep a row for
// (SumVfsFiles: it has no device of its own), and
// the testonly daemon makes a new one at each write of its counters file
// (dcfs/testonly/cost_counter.cc), tens of thousands in a long guest: a name
// and a per-file row for each would fill any map. The total counts every
// write. 200 files exceed the 64 rows the map holds.
TEST(CostCollectionGuestTest, WritesToTmpfsFilesDoNotFillThePerFileRows) {
  ASSERT_OK_AND_ASSIGN(auto device,
                       dcfs::testonly::ReadFileToString("/sys/block/vdb/dev"));
  ASSERT_OK_AND_ASSIGN(
      auto st,
      dcfs::backing::Fstatat(dcfs::DirFd::Cwd(), std::getenv("COST_CGROUP")));
  ASSERT_THAT(
      dcfs::testonly::RunCommand(
          {kHelper, "start", std::string(absl::StripAsciiWhitespace(device)),
           absl::StrCat(st.st_ino), "8192", "64"}),
      IsOk());
  auto finish = absl::Cleanup([] {
    EXPECT_THAT(dcfs::testonly::RunCommand({kHelper, "finish"}), IsOk());
  });
  for (int i = 0; i < 200; ++i) {
    ASSERT_THAT(dcfs::testonly::WriteStringToFile(
                    absl::StrCat("/tmp/no-device-", i), "x"),
                IsOk());
  }
  std::move(finish).Invoke();
  ASSERT_OK_AND_ASSIGN(auto report,
                       dcfs::testonly::ReadFileToString("/tmp/cost-file-vfs"));
  ExpectHeaderAtLeast(report, 0, 0, 200, 200);
}

// Only tmpfs is left out: a file of another filesystem with an anonymous
// device number (btrfs is one; procfs is the one every guest has) keeps its
// per-file row, with its name.
TEST(CostCollectionGuestTest,
     WritesToAnAnonymousDeviceFileOtherThanTmpfsHaveARow) {
  ASSERT_OK_AND_ASSIGN(auto device,
                       dcfs::testonly::ReadFileToString("/sys/block/vdb/dev"));
  ASSERT_OK_AND_ASSIGN(
      auto st,
      dcfs::backing::Fstatat(dcfs::DirFd::Cwd(), std::getenv("COST_CGROUP")));
  ASSERT_THAT(
      dcfs::testonly::RunCommand(
          {kHelper, "start", std::string(absl::StripAsciiWhitespace(device)),
           absl::StrCat(st.st_ino), "8192", "64"}),
      IsOk());
  auto finish = absl::Cleanup([] {
    EXPECT_THAT(dcfs::testonly::RunCommand({kHelper, "finish"}), IsOk());
  });
  WriteControl("/proc/sys/vm/drop_caches", "1");
  std::move(finish).Invoke();
  ASSERT_OK_AND_ASSIGN(auto report,
                       dcfs::testonly::ReadFileToString("/tmp/cost-file-vfs"));
  EXPECT_THAT(absl::StrSplit(report, '\n'),
              Contains(AllOf(HasSubstr("COST-FILE-VFS-WRITE file=0:"),
                             HasSubstr("/drop_caches bytes=1 count=1"))))
      << report;
}

TEST(CostCollectionGuestTest, StalledReaderAndMinimumBufferPreserveCount) {
  const char *cgroup = std::getenv("COST_CGROUP");
  ASSERT_NE(cgroup, nullptr);
  ASSERT_OK_AND_ASSIGN(auto st,
                       dcfs::backing::Fstatat(dcfs::DirFd::Cwd(), cgroup));
  ASSERT_OK_AND_ASSIGN(auto device,
                       dcfs::testonly::ReadFileToString("/sys/block/vdb/dev"));
  device = std::string(absl::StripAsciiWhitespace(device));
  // ftrace.rst buffer_size_kb: 1 requests the minimum sub-buffer allocation.
  // No trace reader is ever opened. Enabling bio events deliberately fills
  // the tiny ring, while BPF maps must continue counting independently.
  for (const std::string size : {"8192", "1"}) {
    ASSERT_THAT(dcfs::testonly::RunCommand(
                    {kHelper, "start", device, absl::StrCat(st.st_ino), size}),
                IsOk());
    WriteControl(absl::StrCat(kInstance, "/events/dcfs_cost/bio_queue/enable"),
                 "1");
    const std::string path =
        absl::StrCat(std::getenv("TEST_TMPDIR"), "/buffer-", size, "-shm");
    ASSERT_OK_AND_ASSIGN(
        auto fd, dcfs::backing::Openat(dcfs::DirFd::Cwd(), path,
                                       O_RDWR | O_CREAT | O_TRUNC, 0600));
    // Repeated page-zero writeback, the budget's original regression.
    const std::string page(4096, 'x');
    for (int i = 0; i < 128; ++i) {
      ASSERT_OK_AND_ASSIGN(
          auto n, dcfs::backing::Pwrite(fd, page.data(), page.size(), 0));
      ASSERT_EQ(n, page.size());
      EXPECT_THAT(dcfs::backing::Fsync(fd), IsOk());
    }
    for (const std::string name :
         {"db", "db-wal", "db-shm-suffix", "odd\n\xff-shm-suffix"}) {
      ASSERT_OK_AND_ASSIGN(
          auto counted, dcfs::backing::Openat(
                            dcfs::DirFd::Cwd(),
                            absl::StrCat(std::getenv("TEST_TMPDIR"), "/", name),
                            O_RDWR | O_CREAT | O_TRUNC, 0600));
      ASSERT_OK_AND_ASSIGN(
          auto n, dcfs::backing::Pwrite(counted, page.data(), page.size(), 0));
      ASSERT_EQ(n, page.size());
      EXPECT_THAT(dcfs::backing::Fsync(counted), IsOk());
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
          dcfs::backing::Openat(
              dcfs::DirFd::Cwd(),
              absl::StrCat(std::getenv("TEST_TMPDIR"), "/filler-", size),
              O_RDWR | O_CREAT | O_TRUNC, 0600));
      for (int i = 0; i < 400; ++i) {
        ASSERT_OK_AND_ASSIGN(
            auto n, dcfs::backing::Pwrite(filler, page.data(), page.size(), 0));
        ASSERT_EQ(n, page.size());
        EXPECT_THAT(dcfs::backing::Fsync(filler), IsOk());
      }
    }
    ASSERT_OK_AND_ASSIGN(auto stats,
                         dcfs::testonly::ReadFileToString(
                             absl::StrCat(kInstance, "/per_cpu/cpu0/stats")));
    if (size == "1") {
      EXPECT_THAT(CheckTraceStats(stats),
                  absl_testing::StatusIs(absl::StatusCode::kDataLoss));
    } else {
      EXPECT_THAT(CheckTraceStats(stats), IsOk());
    }
    ASSERT_THAT(dcfs::testonly::RunCommand(
                    {kHelper, "finish", device, absl::StrCat(st.st_ino)}),
                IsOk());
    ASSERT_OK_AND_ASSIGN(
        auto ledger, dcfs::testonly::ReadFileToString("/tmp/cost-file-writes"));
    EXPECT_NE(ledger.find("excluded_bytes=524288\n"), std::string::npos)
        << ledger;
  }
}

TEST(CostCollectionGuestTest, FullKernelMapFailsClosed) {
  ASSERT_OK_AND_ASSIGN(auto device,
                       dcfs::testonly::ReadFileToString("/sys/block/vdb/dev"));
  ASSERT_OK_AND_ASSIGN(
      auto st,
      dcfs::backing::Fstatat(dcfs::DirFd::Cwd(), std::getenv("COST_CGROUP")));
  // One raw device key and one file key cannot fit in a one-entry sum map.
  ASSERT_THAT(
      dcfs::testonly::RunCommand(
          {kHelper, "start", std::string(absl::StripAsciiWhitespace(device)),
           absl::StrCat(st.st_ino), "1", "1"}),
      IsOk());
  ASSERT_OK_AND_ASSIGN(
      auto fd, dcfs::backing::Openat(
                   dcfs::DirFd::Cwd(),
                   absl::StrCat(std::getenv("TEST_TMPDIR"), "/full-shm"),
                   O_WRONLY | O_CREAT | O_TRUNC, 0600));
  const std::string page(4096, 'x');
  ASSERT_OK_AND_ASSIGN(auto n,
                       dcfs::backing::Write(fd, page.data(), page.size()));
  ASSERT_EQ(n, page.size());
  EXPECT_THAT(dcfs::backing::Fsync(fd), IsOk());
  EXPECT_THAT(dcfs::testonly::RunCommand({kHelper, "finish"}),
              absl_testing::StatusIs(absl::StatusCode::kInternal));
}

}  // namespace
