// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
// Concurrent mmap loads/stores racing ftruncate on both of dcfs's mapping
// paths (kernel passthrough and declined/page-cache writeback through dcfs),
// compared against a native twin (row F4115; idea from OpenZFS
// tests/zfs-tests/cmd/mmap_ftruncate.c and mmap_read_truncate.c, rewritten
// from scratch).
//
// Kernel semantics (Linux v6.12 and v7.3-rc7): loads/stores past truncated EOF
// fault with VM_FAULT_SIGBUS (mm/filemap.c:filemap_fault), reported as EFAULT
// when driven by pread/pwrite on the mapped address; truncate zeroes the tail
// of a partial last page (mm/truncate.c:truncate_inode_partial_folio); FUSE
// serializes truncate with writeback via fuse_set_nowrite and
// truncate_pagecache (fs/fuse/dir.c:fuse_do_setattr), so late writeback must
// not extend a truncated file. Verdict holds under every thread schedule.

// No proof: tried formal/dcfs_atime.tla and formal/kcache.tla (model attribute
// invalidation, not page-fault vs ftruncate races), and tools/kernel_proof and
// tools/parser_proof (single requests without page cache or concurrent
// threads); this race crosses the kernel page cache, FUSE writeback and dcfs.

#include <fcntl.h>
#include <sys/mman.h>
#include <sys/stat.h>  // IWYU pragma: keep (struct stat)

#include <array>
#include <atomic>
#include <barrier>
#include <cerrno>
#include <cstddef>
#include <cstdint>
#include <memory>
#include <span>
#include <string>
#include <string_view>
#include <thread>
#include <utility>

#include "absl/base/dynamic_annotations.h"
#include "absl/cleanup/cleanup.h"
#include "absl/status/status.h"
#include "absl/status/status_macros.h"
#include "absl/status/status_matchers.h"
#include "absl/status/statusor.h"
#include "absl/strings/str_cat.h"
#include "absl/strings/str_format.h"
#include "absl/strings/str_split.h"
#include "bedrock/backing_syscalls.h"
#include "bedrock/fd.h"
#include "bedrock/span_of.h"
#include "bedrock/status.h"
#include "bedrock/syscalls.h"
#include "bedrock/testonly/assert_ok_and_assign.h"
#include "bedrock/testonly/files.h"
#include "gmock/gmock.h"
#include "gtest/gtest.h"
#include "test/qemu/guest/backing_probes.h"
#include "test/qemu/guest/dcfs_mount.h"
#include "test/qemu/guest/guest.h"

namespace dcfs {
namespace {

using ::absl_testing::IsOk;
using ::testing::HasSubstr;
using ::testing::Not;
using ::testing::StartsWith;

// chosen: x86_64 guest page size (4 KiB) and a 4-page mapping (16 KiB) with a
// mid-page truncate target in page 1 (6 KiB) to cover both full-page eviction
// (pages 2..3) and partial-page tail zeroing (bytes 6144..8192).
constexpr size_t kPageBytes = 4096;
constexpr size_t kHalfPageBytes = kPageBytes / 2;
constexpr size_t kMapPages = 4;
constexpr size_t kMapBytes = kMapPages * kPageBytes;
constexpr off_t kMapOff = static_cast<off_t>(kMapBytes);
constexpr off_t kMidOff = static_cast<off_t>(kPageBytes + kHalfPageBytes);
// chosen: regular file mode and distinct non-zero byte written through mmap.
constexpr mode_t kFileMode = 0644;
constexpr char kFillChar = 'Z';
// chosen: enough barrier-aligned rounds and ops to collide page faults,
// writeback and ftruncate while finishing quickly under software emulation.
constexpr int kRounds = 24;
constexpr int kOpsPerRound = 12;
// chosen: upper bound on loader passes per round while truncator is active so
// the loader stays concurrent across slower FUSE round-trips without spinning.
constexpr int kMaxLoadOps = 128;
// chosen: drop kernel caches every 5 rounds (coprime with 3 end sizes) so
// subsequent stats/reads hit dcfs across all three end sizes.
constexpr int kDropEvery = 5;
// storer, loader and truncator.
constexpr int kParticipants = 3;
// End-of-round quiescent sizes cycling across 0, mid-page and full size.
constexpr std::array kEndSizes = {off_t{0}, kMidOff, kMapOff};
// Per-op truncate cycle exercising shrink to mid-page, shrink to 0 and extend.
constexpr std::array kTruncateCycle = {kMapOff, kMidOff, off_t{0}, kMapOff};

enum class IoPath { kPassthrough, kDeclined };

std::string_view PathLabel(IoPath path) {
  return path == IoPath::kDeclined ? "declined" : "passthrough";
}

struct RaceCounts {
  int64_t store_ok = 0;
  int64_t store_efault = 0;
  int64_t load_ok = 0;
  int64_t load_efault = 0;
  int64_t msyncs = 0;
  int64_t truncates = 0;
};

// Checks every byte in [0, expected_size) is either 0 or kFillChar, and every
// byte in [zero_from, expected_size) is 0.
absl::Status VerifyFileBytes(const std::string &file, off_t expected_size,
                             size_t zero_from) {
  ASSIGN_OR_RETURN(struct stat st, syscalls::stat(file));
  if (st.st_size != expected_size) {
    return InternalErrorBuilder() << file << " has st_size=" << st.st_size
                                  << ", expected " << expected_size;
  }
  ASSIGN_OR_RETURN(std::string data, ReadFileToString(file));
  if (data.size() != static_cast<size_t>(expected_size)) {
    return InternalErrorBuilder() << file << " read " << data.size()
                                  << " bytes, expected " << expected_size;
  }
  for (size_t i = 0; i < data.size(); ++i) {
    char c = data[i];
    if (i >= zero_from && c != '\0') {
      return InternalErrorBuilder()
             << file << " non-zero byte past truncated end at offset " << i
             << ": " << static_cast<int>(static_cast<unsigned char>(c));
    }
    if (c != '\0' && c != kFillChar) {
      return InternalErrorBuilder()
             << file << " unexpected byte at offset " << i << ": "
             << static_cast<int>(static_cast<unsigned char>(c));
    }
  }
  return absl::OkStatus();
}

// Deterministically verifies dirty-page discard on ftruncate, EFAULT (SIGBUS)
// past truncated EOF, and partial-page tail zeroing after re-extension.
void CheckDeterministicTruncate(std::string_view label, const std::string &file,
                                const FileDescriptor &fd,
                                const FileDescriptor &pattern_fd,
                                const FileDescriptor &sink_fd,
                                std::span<std::byte> pages) {
  SCOPED_TRACE(label);
  ASSERT_THAT(BackingFtruncate(fd, kMapOff), IsOk());
  ASSERT_OK_AND_ASSIGN(size_t dirtied,
                       BackingPread(pattern_fd, pages.data(), pages.size(), 0));
  ASSERT_EQ(dirtied, kMapBytes);

  // Truncate mid-page while all 4 pages are dirty, then flush: late writeback
  // must not re-extend past kMidOff.
  ASSERT_THAT(BackingFtruncate(fd, kMidOff), IsOk());
  ASSERT_THAT(syscalls::msync(pages.data(), pages.size(), MS_SYNC), IsOk());
  ASSERT_THAT(VerifyFileBytes(file, kMidOff, static_cast<size_t>(kMidOff)),
              IsOk());

  // Load and store past the truncated last page must fault (EFAULT).
  size_t past_off = 2 * kPageBytes;
  EXPECT_EQ(
      StatusToErrno(
          BackingPwrite(sink_fd, &pages[past_off], kPageBytes, 0).status()),
      EFAULT);
  EXPECT_EQ(
      StatusToErrno(
          BackingPread(pattern_fd, &pages[past_off], kPageBytes, 0).status()),
      EFAULT);
  ASSERT_THAT(VerifyFileBytes(file, kMidOff, static_cast<size_t>(kMidOff)),
              IsOk());

  // Re-extending must expose zeros from kMidOff through kMapBytes, including
  // the partial tail of page 1 (bytes 6144..8192).
  ASSERT_THAT(BackingFtruncate(fd, kMapOff), IsOk());
  ASSERT_THAT(VerifyFileBytes(file, kMapOff, static_cast<size_t>(kMidOff)),
              IsOk());

  // Dirty all pages again, truncate to 0, flush: size must remain 0.
  ASSERT_OK_AND_ASSIGN(dirtied,
                       BackingPread(pattern_fd, pages.data(), pages.size(), 0));
  ASSERT_EQ(dirtied, kMapBytes);
  ASSERT_THAT(BackingFtruncate(fd, 0), IsOk());
  ASSERT_THAT(syscalls::msync(pages.data(), pages.size(), MS_SYNC), IsOk());
  ASSERT_THAT(VerifyFileBytes(file, 0, 0), IsOk());

  ASSERT_THAT(BackingFtruncate(fd, kMapOff), IsOk());
}

absl::Status StorePageOnce(const FileDescriptor &pattern_fd,
                           std::span<std::byte> pages, size_t page_idx,
                           RaceCounts &counts) {
  size_t off = page_idx * kPageBytes;
  absl::StatusOr<size_t> wrote =
      BackingPread(pattern_fd, &pages[off], kPageBytes, 0);
  if (wrote.ok()) {
    ++counts.store_ok;
    return absl::OkStatus();
  }
  if (StatusToErrno(wrote.status()) == EFAULT) {
    ++counts.store_efault;
    return absl::OkStatus();
  }
  return wrote.status();
}

void RunStorer(const FileDescriptor &pattern_fd, std::span<std::byte> pages,
               std::barrier<> &phase, RaceCounts &counts,
               absl::Status &result) {
  for (int round = 0; round < kRounds; ++round) {
    phase.arrive_and_wait();
    for (int op = 0; op < kOpsPerRound; ++op) {
      for (size_t p = 0; p < kMapPages; ++p) {
        absl::Status status = StorePageOnce(pattern_fd, pages, p, counts);
        if (!status.ok()) {
          result = std::move(status);
          phase.arrive_and_drop();
          return;
        }
      }
      absl::Status synced =
          syscalls::msync(pages.data(), pages.size(), MS_SYNC);
      if (!synced.ok()) {
        result = std::move(synced);
        phase.arrive_and_drop();
        return;
      }
      ++counts.msyncs;
    }
    phase.arrive_and_wait();
    phase.arrive_and_wait();
  }
}

absl::Status LoadPageOnce(const FileDescriptor &sink_fd,
                          std::span<std::byte> pages, size_t page_idx,
                          RaceCounts &counts) {
  size_t off = page_idx * kPageBytes;
  absl::StatusOr<size_t> read =
      BackingPwrite(sink_fd, &pages[off], kPageBytes, 0);
  if (read.ok()) {
    ++counts.load_ok;
    return absl::OkStatus();
  }
  if (StatusToErrno(read.status()) == EFAULT) {
    ++counts.load_efault;
    return absl::OkStatus();
  }
  return read.status();
}

void RunLoader(const FileDescriptor &sink_fd, std::span<std::byte> pages,
               std::barrier<> &phase, const std::atomic<bool> &round_done,
               RaceCounts &counts, absl::Status &result) {
  for (int round = 0; round < kRounds; ++round) {
    phase.arrive_and_wait();
    for (int op = 0; op < kMaxLoadOps &&
                     (op == 0 || !round_done.load(std::memory_order_relaxed));
         ++op) {
      for (size_t p = 0; p < kMapPages; ++p) {
        absl::Status status = LoadPageOnce(sink_fd, pages, p, counts);
        if (!status.ok()) {
          result = std::move(status);
          phase.arrive_and_drop();
          return;
        }
      }
    }
    phase.arrive_and_wait();
    phase.arrive_and_wait();
  }
}

absl::Status CheckQuiescentRound(int round, const std::string &file,
                                 std::string_view backing_dir,
                                 std::string_view served_dir,
                                 const FileDescriptor &fd,
                                 std::span<std::byte> pages, off_t end_size) {
  RETURN_IF_ERROR(syscalls::msync(pages.data(), pages.size(), MS_SYNC));
  RETURN_IF_ERROR(BackingFsync(fd));
  RETURN_IF_ERROR(
      VerifyFileBytes(file, end_size, static_cast<size_t>(end_size)));
  if (round % kDropEvery == 0) {
    RETURN_IF_ERROR(WriteFile("/proc/sys/vm/drop_caches", "3\n"));
    if (!backing_dir.empty()) {
      RETURN_IF_ERROR(CompareTrees(backing_dir, served_dir));
    }
  }
  if (end_size < kMapOff) {
    RETURN_IF_ERROR(BackingFtruncate(fd, kMapOff));
    // Any store to a page strictly beyond end_size after ftruncate(end_size)
    // faults with EFAULT, so full pages past end_size must read as zero in
    // every schedule. A concurrent store into the partial tail [6144, 8192)
    // after ftruncate(6144) may remain in the page cache across an extension.
    size_t full_page_zero_from =
        ((static_cast<size_t>(end_size) + kPageBytes - 1) / kPageBytes) *
        kPageBytes;
    RETURN_IF_ERROR(VerifyFileBytes(file, kMapOff, full_page_zero_from));
  }
  return absl::OkStatus();
}

void RunTruncator(const std::string &file, std::string_view backing_dir,
                  std::string_view served_dir, const FileDescriptor &fd,
                  std::span<std::byte> pages, std::barrier<> &phase,
                  std::atomic<bool> &round_done, RaceCounts &counts,
                  absl::Status &result) {
  for (int round = 0; round < kRounds; ++round) {
    round_done.store(false, std::memory_order_relaxed);
    phase.arrive_and_wait();
    for (int op = 0; op < kOpsPerRound; ++op) {
      for (off_t target : kTruncateCycle) {
        absl::Status status = BackingFtruncate(fd, target);
        if (!status.ok()) {
          result = std::move(status);
          round_done.store(true, std::memory_order_relaxed);
          phase.arrive_and_drop();
          return;
        }
        ++counts.truncates;
      }
    }
    off_t end_size = kEndSizes[static_cast<size_t>(round) % kEndSizes.size()];
    absl::Status set_end = BackingFtruncate(fd, end_size);
    if (!set_end.ok()) {
      result = std::move(set_end);
      round_done.store(true, std::memory_order_relaxed);
      phase.arrive_and_drop();
      return;
    }
    ++counts.truncates;
    round_done.store(true, std::memory_order_relaxed);
    phase.arrive_and_wait();
    absl::Status checked = CheckQuiescentRound(round, file, backing_dir,
                                               served_dir, fd, pages, end_size);
    if (!checked.ok()) {
      result = std::move(checked);
      phase.arrive_and_drop();
      return;
    }
    phase.arrive_and_wait();
  }
}

void RunScenario(std::string_view label, std::string_view dir,
                 std::string_view backing_dir, const FileDescriptor &pattern_fd,
                 const FileDescriptor &sink_fd) {
  std::string file = Path(dir, "mapped");
  ASSERT_OK_AND_ASSIGN(
      FileDescriptor fd,
      syscalls::open(file, O_RDWR | O_CREAT | O_EXCL, kFileMode));
  ASSERT_THAT(BackingFtruncate(fd, kMapOff), IsOk()) << label;
  ASSERT_OK_AND_ASSIGN(
      void *addr, syscalls::mmap(nullptr, kMapBytes, PROT_READ | PROT_WRITE,
                                 MAP_SHARED, fd, 0));
  // The storer and the loader race on these pages on purpose: the kernel
  // copies the bytes, and no byte is read as a C++ object.
  ABSL_ANNOTATE_BENIGN_RACE_SIZED(addr, kMapBytes, "mmap store vs load");
  absl::Cleanup unmap = [&] {
    EXPECT_THAT(syscalls::munmap(addr, kMapBytes), IsOk()) << label;
  };
  std::span<std::byte> pages =
      SpanOf(static_cast<std::byte *>(addr), kMapBytes);

  CheckDeterministicTruncate(label, file, fd, pattern_fd, sink_fd, pages);

  std::barrier<> phase(kParticipants);
  std::atomic<bool> round_done{false};
  RaceCounts counts;
  absl::Status store_status = absl::OkStatus();
  absl::Status load_status = absl::OkStatus();
  absl::Status trunc_status = absl::OkStatus();

  std::thread storer(
      [&] { RunStorer(pattern_fd, pages, phase, counts, store_status); });
  std::thread loader([&] {
    RunLoader(sink_fd, pages, phase, round_done, counts, load_status);
  });
  std::thread truncator([&] {
    RunTruncator(file, backing_dir, dir, fd, pages, phase, round_done, counts,
                 trunc_status);
  });
  storer.join();
  loader.join();
  truncator.join();

  absl::PrintF(
      "%s race counts: store_ok=%d store_efault=%d load_ok=%d load_efault=%d "
      "msyncs=%d truncates=%d\n",
      label, counts.store_ok, counts.store_efault, counts.load_ok,
      counts.load_efault, counts.msyncs, counts.truncates);

  EXPECT_THAT(store_status, IsOk()) << label << " storer";
  EXPECT_THAT(load_status, IsOk()) << label << " loader";
  EXPECT_THAT(trunc_status, IsOk()) << label << " truncator";

  // Schedule-independent progress totals.
  constexpr int64_t kExpectedPageOps = static_cast<int64_t>(kRounds) *
                                       kOpsPerRound *
                                       static_cast<int64_t>(kMapPages);
  constexpr int64_t kMinLoadOps =
      static_cast<int64_t>(kRounds) * static_cast<int64_t>(kMapPages);
  constexpr int64_t kTruncatesPerOp =
      static_cast<int64_t>(kTruncateCycle.size());
  EXPECT_EQ(counts.store_ok + counts.store_efault, kExpectedPageOps) << label;
  EXPECT_GE(counts.load_ok + counts.load_efault, kMinLoadOps) << label;
  EXPECT_EQ(counts.msyncs, kRounds * kOpsPerRound) << label;
  EXPECT_EQ(counts.truncates, kRounds * ((kOpsPerRound * kTruncatesPerOp) + 1))
      << label;

  EXPECT_THAT(fd.Close(), IsOk()) << label;
}

void ExpectCleanLog(const std::string &log) {
  EXPECT_THAT(log, Not(HasSubstr("out-of-band")));
  for (std::string_view line : absl::StrSplit(log, '\n')) {
    EXPECT_THAT(line, Not(StartsWith("E"))) << log;
  }
}

void RunPath(IoPath path, const FileDescriptor &pattern_fd,
             const FileDescriptor &sink_fd) {
  std::string_view label = PathLabel(path);
  bool declined = path == IoPath::kDeclined;
  SCOPED_TRACE(label);

  std::string root = Path(TestTmp(), absl::StrCat("mmap_trunc_", label));
  ASSERT_THAT(Mkdir(root), IsOk());
  std::string source = Path(root, "base");
  ASSERT_THAT(Mkdir(source), IsOk());
  if (declined) {
    ASSERT_OK_AND_ASSIGN(std::string one, Overlay(root, "one", source));
    ASSERT_OK_AND_ASSIGN(source, Overlay(root, "two", one));
  }
  std::string native_dir = Path(source, "native");
  std::string backing_dir = Path(source, "served");
  std::string mnt = absl::StrCat(root, "_mnt");
  ASSERT_THAT(Mkdir(native_dir), IsOk());
  ASSERT_THAT(Mkdir(backing_dir), IsOk());
  ASSERT_THAT(Mkdir(mnt), IsOk());

  RunScenario(absl::StrCat("native/", label), native_dir, "", pattern_fd,
              sink_fd);
  ASSERT_FALSE(::testing::Test::HasFailure()) << "broken native fixture";

  MountSpec spec = {.source = source,
                    .mountpoint = mnt,
                    .cache_db = absl::StrCat(root, ".db"),
                    .flags = {"stderrthreshold=0"}};
  ASSERT_OK_AND_ASSIGN(std::unique_ptr<DaemonMount> mount,
                       StartDcfsMount(spec));
  std::string served_dir = Path(mnt, "served");

  RunScenario(absl::StrCat("dcfs/", label), served_dir, backing_dir, pattern_fd,
              sink_fd);

  EXPECT_THAT(CompareTrees(backing_dir, served_dir), IsOk()) << "warm";
  ASSERT_THAT(WriteFile("/proc/sys/vm/drop_caches", "3\n"), IsOk());
  EXPECT_THAT(CompareTrees(backing_dir, served_dir), IsOk())
      << "after drop_caches";

  EXPECT_THAT(mount->Unmount(), IsOk());
  ASSERT_OK_AND_ASSIGN(std::string first_log, mount->Log());
  ExpectCleanLog(first_log);
  EXPECT_EQ(first_log.find(kPassthroughOff) != std::string::npos, declined)
      << first_log;

  // Cold restart from the persisted cache database.
  ASSERT_OK_AND_ASSIGN(mount, StartDcfsMount(spec));
  EXPECT_THAT(CompareTrees(backing_dir, served_dir), IsOk()) << "after restart";
  EXPECT_THAT(mount->Unmount(), IsOk());
  ASSERT_OK_AND_ASSIGN(std::string second_log, mount->Log());
  ExpectCleanLog(second_log);
}

TEST(MmapTruncateRaceTest, MmapLoadsAndStoresAgainstFtruncateOnBothPaths) {
  // Unnamed tmpfs files on /tmp rather than on the tested block filesystem
  // (TestTmp()) or /dev/null: write_null never reads the user buffer, whereas
  // pread/pwrite on tmpfs fault on the mapped pages (returning EFAULT past
  // truncated EOF) without nesting tested-filesystem write/read I/O inside
  // page faults of the same superblock.
  ASSERT_OK_AND_ASSIGN(FileDescriptor pattern_fd,
                       syscalls::open("/tmp", O_RDWR | O_TMPFILE, kFileMode));
  std::string pattern(kMapBytes, kFillChar);
  ASSERT_OK_AND_ASSIGN(size_t written, BackingPwrite(pattern_fd, pattern.data(),
                                                     pattern.size(), 0));
  ASSERT_EQ(written, kMapBytes);
  ASSERT_OK_AND_ASSIGN(FileDescriptor sink_fd,
                       syscalls::open("/tmp", O_RDWR | O_TMPFILE, kFileMode));

  RunPath(IoPath::kPassthrough, pattern_fd, sink_fd);
  RunPath(IoPath::kDeclined, pattern_fd, sink_fd);
}

}  // namespace
}  // namespace dcfs
