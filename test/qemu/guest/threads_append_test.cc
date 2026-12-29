// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
// Concurrent O_APPEND writes from multiple threads checking exact final size
// and untorn records on both of dcfs's write paths (kernel passthrough and
// declined/served-by-dcfs), compared against a native twin directory (row
// F4115; idea from OpenZFS tests/zfs-tests/cmd/threadsappend.c and
// tests/functional/append/threadsappend_001_pos.ksh, rewritten from scratch).
//
// Verdict soundness: no timers or sleeps; every assertion holds under any
// thread schedule or host load. Barriers align rounds across threads, and the
// verifier checks exact byte length, every record byte, exact-once delivery
// and per-thread ordering independently of which interleaving occurred.

// No proof: tried tools/kernel_proof/harness_io_calls.cc and
// tools/parser_proof/proof_only/harness_io_change.cc (both prove a single
// write without concurrent writers or kernel FUSE/passthrough interleavings);
// concurrent O_APPEND atomicity crosses the kernel VFS, FUSE passthrough and
// dcfs's daemon concurrently across threads.

#include <fcntl.h>
#include <sys/stat.h>  // IWYU pragma: keep (struct stat)

#include <barrier>
#include <cstddef>
#include <memory>
#include <string>
#include <string_view>
#include <thread>
#include <vector>

#include "absl/status/status.h"
#include "absl/status/status_macros.h"
#include "absl/status/status_matchers.h"
#include "absl/status/statusor.h"
#include "absl/strings/numbers.h"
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
#include "test/qemu/guest/backing_probes.h"
#include "test/qemu/guest/dcfs_mount.h"
#include "test/qemu/guest/guest.h"

namespace dcfs {
namespace {

using ::absl_testing::IsOk;
using ::testing::HasSubstr;
using ::testing::Not;
using ::testing::StartsWith;

// chosen: regular file mode for the appended files.
constexpr mode_t kFileMode = 0644;
// chosen: four concurrent writers over 16 barrier-aligned rounds x 16 records
// (1024 records x 64 B = 64 KiB per file), crossing multiple page boundaries
// while finishing quickly under software emulation (TCG).
constexpr int kThreads = 4;
constexpr int kRounds = 16;
constexpr int kWritesPerRound = 16;
constexpr int kWritesPerThread = kRounds * kWritesPerRound;
constexpr int kTotalRecords = kThreads * kWritesPerThread;
constexpr size_t kRecordBytes = 64;
constexpr off_t kExpectedBytes =
    static_cast<off_t>(kTotalRecords) * static_cast<off_t>(kRecordBytes);

// Fixed ASCII record layout: "T%02d-R%04d-S%04d:" (16 B) + 47 fill B + "\n".
constexpr size_t kHeaderBytes = 16;
constexpr size_t kFillBytes = kRecordBytes - kHeaderBytes - 1;
constexpr size_t kTidOffset = 1;
constexpr size_t kTidWidth = 2;
constexpr size_t kRoundOffset = 5;
constexpr size_t kRoundWidth = 4;
constexpr size_t kOpOffset = 11;
constexpr size_t kOpWidth = 4;

enum class IoPath { kPassthrough, kDeclined };

std::string_view PathLabel(IoPath path) {
  return path == IoPath::kDeclined ? "declined" : "passthrough";
}

std::string MakeRecord(int tid, int round, int op) {
  std::string rec = absl::StrFormat("T%02d-R%04d-S%04d:", tid, round, op);
  rec.append(kFillBytes, static_cast<char>('a' + tid));
  rec.push_back('\n');
  return rec;
}

absl::Status AppendRecords(const FileDescriptor &fd, int tid,
                           std::barrier<> &phase) {
  for (int round = 0; round < kRounds; ++round) {
    phase.arrive_and_wait();
    for (int op = 0; op < kWritesPerRound; ++op) {
      std::string rec = MakeRecord(tid, round, op);
      absl::StatusOr<size_t> wrote = BackingWrite(fd, rec.data(), rec.size());
      if (!wrote.ok()) {
        phase.arrive_and_drop();
        return wrote.status();
      }
      if (*wrote != rec.size()) {
        phase.arrive_and_drop();
        return InternalErrorBuilder()
               << "short append by thread " << tid << ": " << *wrote;
      }
    }
    phase.arrive_and_wait();
  }
  return absl::OkStatus();
}

void RunSeparateOpenWriter(const std::string &file, int tid,
                           std::barrier<> &phase, absl::Status &result) {
  absl::StatusOr<FileDescriptor> fd = syscalls::open(file, O_WRONLY | O_APPEND);
  if (!fd.ok()) {
    result = fd.status();
    phase.arrive_and_drop();
    return;
  }
  result.Update(AppendRecords(*fd, tid, phase));
  result.Update(fd->Close());
}

struct ParsedRecord {
  int tid = -1;
  int round = -1;
  int op = -1;
};

absl::StatusOr<ParsedRecord> ParseRecord(std::string_view slice, size_t index) {
  ParsedRecord parsed;
  if (!absl::SimpleAtoi(slice.substr(kTidOffset, kTidWidth), &parsed.tid) ||
      !absl::SimpleAtoi(slice.substr(kRoundOffset, kRoundWidth),
                        &parsed.round) ||
      !absl::SimpleAtoi(slice.substr(kOpOffset, kOpWidth), &parsed.op)) {
    return InternalErrorBuilder()
           << "torn record header at index " << index << ": " << slice;
  }
  if (parsed.tid < 0 || parsed.tid >= kThreads || parsed.round < 0 ||
      parsed.round >= kRounds || parsed.op < 0 ||
      parsed.op >= kWritesPerRound) {
    return InternalErrorBuilder()
           << "out-of-range record fields at index " << index << ": " << slice;
  }
  if (slice != MakeRecord(parsed.tid, parsed.round, parsed.op)) {
    return InternalErrorBuilder()
           << "torn record payload at index " << index << ": " << slice;
  }
  return parsed;
}

// Verifies exact size, every byte of every record, exact-once delivery and
// strict per-thread sequence order; returns the count of cross-thread switches.
absl::StatusOr<int> VerifyAppendedFile(const std::string &file) {
  ASSIGN_OR_RETURN(struct stat st, syscalls::stat(file));
  if (st.st_size != kExpectedBytes) {
    return InternalErrorBuilder() << file << " has st_size=" << st.st_size
                                  << ", expected " << kExpectedBytes;
  }
  ASSIGN_OR_RETURN(std::string data, ReadFileToString(file));
  if (data.size() != static_cast<size_t>(kExpectedBytes)) {
    return InternalErrorBuilder() << file << " read " << data.size()
                                  << " bytes, expected " << kExpectedBytes;
  }
  std::vector<bool> seen(static_cast<size_t>(kTotalRecords), false);
  std::vector<int> last_seq(static_cast<size_t>(kThreads), -1);
  int prev_tid = -1;
  int switches = 0;
  for (int i = 0; i < kTotalRecords; ++i) {
    std::string_view slice = std::string_view(data).substr(
        static_cast<size_t>(i) * kRecordBytes, kRecordBytes);
    ASSIGN_OR_RETURN(ParsedRecord rec,
                     ParseRecord(slice, static_cast<size_t>(i)));
    int seq = (rec.round * kWritesPerRound) + rec.op;
    size_t slot =
        (static_cast<size_t>(rec.tid) * static_cast<size_t>(kWritesPerThread)) +
        static_cast<size_t>(seq);
    if (seen[slot]) {
      return InternalErrorBuilder()
             << "duplicate record at index " << i << ": tid=" << rec.tid
             << " round=" << rec.round << " op=" << rec.op;
    }
    seen[slot] = true;
    if (seq <= last_seq[static_cast<size_t>(rec.tid)]) {
      return InternalErrorBuilder()
             << "out-of-order record for tid=" << rec.tid << " at index " << i;
    }
    last_seq[static_cast<size_t>(rec.tid)] = seq;
    if (prev_tid >= 0 && prev_tid != rec.tid) ++switches;
    prev_tid = rec.tid;
  }
  return switches;
}

void RunSeparateOpens(std::string_view label, const std::string &file) {
  ASSERT_OK_AND_ASSIGN(
      FileDescriptor init,
      syscalls::open(file, O_WRONLY | O_CREAT | O_EXCL, kFileMode));
  ASSERT_THAT(init.Close(), IsOk()) << label;

  std::barrier<> phase(kThreads);
  std::vector<absl::Status> results(static_cast<size_t>(kThreads),
                                    absl::OkStatus());
  std::vector<std::thread> workers;
  workers.reserve(static_cast<size_t>(kThreads));
  for (int tid = 0; tid < kThreads; ++tid) {
    workers.emplace_back([&, tid] {
      RunSeparateOpenWriter(file, tid, phase,
                            results[static_cast<size_t>(tid)]);
    });
  }
  for (std::thread &worker : workers) worker.join();
  for (int tid = 0; tid < kThreads; ++tid) {
    EXPECT_THAT(results[static_cast<size_t>(tid)], IsOk())
        << label << " separate tid=" << tid;
  }
  ASSERT_OK_AND_ASSIGN(int switches, VerifyAppendedFile(file));
  absl::PrintF("%s separate-open switches=%d\n", label, switches);
}

void RunSharedFd(std::string_view label, const std::string &file) {
  ASSERT_OK_AND_ASSIGN(
      FileDescriptor shared,
      syscalls::open(file, O_WRONLY | O_CREAT | O_EXCL | O_APPEND, kFileMode));

  std::barrier<> phase(kThreads);
  std::vector<absl::Status> results(static_cast<size_t>(kThreads),
                                    absl::OkStatus());
  std::vector<std::thread> workers;
  workers.reserve(static_cast<size_t>(kThreads));
  for (int tid = 0; tid < kThreads; ++tid) {
    workers.emplace_back([&, tid] {
      results[static_cast<size_t>(tid)].Update(
          AppendRecords(shared, tid, phase));
    });
  }
  for (std::thread &worker : workers) worker.join();
  ASSERT_THAT(shared.Close(), IsOk()) << label;
  for (int tid = 0; tid < kThreads; ++tid) {
    EXPECT_THAT(results[static_cast<size_t>(tid)], IsOk())
        << label << " shared tid=" << tid;
  }
  ASSERT_OK_AND_ASSIGN(int switches, VerifyAppendedFile(file));
  absl::PrintF("%s shared-fd switches=%d\n", label, switches);
}

void ExpectCleanLog(const std::string &log) {
  EXPECT_THAT(log, Not(HasSubstr("out-of-band")));
  for (std::string_view line : absl::StrSplit(log, '\n')) {
    EXPECT_THAT(line, Not(StartsWith("E"))) << log;
  }
}

void CheckSizesAndTrees(std::string_view stage, std::string_view backing,
                        std::string_view served) {
  SCOPED_TRACE(stage);
  for (std::string_view name : {"separate", "shared"}) {
    ASSERT_OK_AND_ASSIGN(struct stat st, syscalls::stat(Path(served, name)));
    EXPECT_EQ(st.st_size, kExpectedBytes) << name;
  }
  EXPECT_THAT(CompareTrees(backing, served), IsOk());
}

void RunPath(IoPath path) {
  std::string_view label = PathLabel(path);
  bool declined = path == IoPath::kDeclined;
  SCOPED_TRACE(label);

  std::string root = Path(TestTmp(), absl::StrCat("append_", label));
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

  RunSeparateOpens(absl::StrCat("native/", label),
                   Path(native_dir, "separate"));
  RunSharedFd(absl::StrCat("native/", label), Path(native_dir, "shared"));
  ASSERT_FALSE(::testing::Test::HasFailure()) << "broken native fixture";

  MountSpec spec = {.source = source,
                    .mountpoint = mnt,
                    .cache_db = absl::StrCat(root, ".db"),
                    .flags = {"stderrthreshold=0"}};
  ASSERT_OK_AND_ASSIGN(std::unique_ptr<DaemonMount> mount,
                       StartDcfsMount(spec));
  std::string served_dir = Path(mnt, "served");

  RunSeparateOpens(absl::StrCat("dcfs/", label), Path(served_dir, "separate"));
  RunSharedFd(absl::StrCat("dcfs/", label), Path(served_dir, "shared"));

  CheckSizesAndTrees("warm", backing_dir, served_dir);
  ASSERT_THAT(WriteFile("/proc/sys/vm/drop_caches", "2\n"), IsOk());
  CheckSizesAndTrees("after drop_caches", backing_dir, served_dir);

  EXPECT_THAT(mount->Unmount(), IsOk());
  ASSERT_OK_AND_ASSIGN(std::string first_log, mount->Log());
  ExpectCleanLog(first_log);
  EXPECT_EQ(first_log.find(kPassthroughOff) != std::string::npos, declined)
      << first_log;

  // Cold restart from the persisted cache database.
  ASSERT_OK_AND_ASSIGN(mount, StartDcfsMount(spec));
  CheckSizesAndTrees("after restart", backing_dir, served_dir);
  EXPECT_THAT(mount->Unmount(), IsOk());
  ASSERT_OK_AND_ASSIGN(std::string second_log, mount->Log());
  ExpectCleanLog(second_log);
}

TEST(ThreadsAppendTest, ConcurrentAppendsPreserveSizeAndRecordsOnBothPaths) {
  RunPath(IoPath::kPassthrough);
  RunPath(IoPath::kDeclined);
}

}  // namespace
}  // namespace dcfs
