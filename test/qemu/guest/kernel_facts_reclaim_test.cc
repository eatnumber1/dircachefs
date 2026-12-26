// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
// The reclaim check sees reclaim, on each guest kernel. lib.sh's
// require_no_reclaim and guest/init's MEM line read the counters through
// `testutil reclaim-check` (tools/base/testutil.c), and for a long time a
// guest kernel without CONFIG_VM_EVENT_COUNTERS printed no pgscan_* line: the
// sum was 0 and every check that nothing was reclaimed passed on any amount
// of reclaim. This guest reclaims on purpose: it reads a sparse file of twice
// its memory off its disk (a read of a hole fills the page cache with zero
// pages, and the cache cannot hold them), and the check must then fail,
// naming the pages. Before the read it passes: the base is the guest's own.
#include <fcntl.h>

#include <cstddef>
#include <cstdint>
#include <string>
#include <string_view>
#include <vector>

#include "absl/status/status_macros.h"
#include "absl/status/status_matchers.h"
#include "absl/status/statusor.h"
#include "absl/strings/ascii.h"
#include "absl/strings/numbers.h"
#include "absl/strings/str_cat.h"
#include "absl/strings/str_split.h"
#include "absl/strings/strip.h"
#include "bedrock/backing_syscalls.h"
#include "bedrock/fd.h"
#include "bedrock/status.h"
#include "bedrock/subprocess.h"
#include "bedrock/testonly/assert_ok_and_assign.h"
#include "bedrock/testonly/files.h"
#include "gmock/gmock.h"
#include "gtest/gtest.h"
#include "test/qemu/guest/guest.h"

namespace dcfs {
namespace {

using ::testing::HasSubstr;

constexpr char kTestutil[] = "/test/data/testutil";
constexpr uint64_t kBytesPerKb = 1024;
// How many times the memory the file is: the page cache cannot hold it.
constexpr uint64_t kTimesTheMemory = 2;
// chosen: 1 MiB per read; the pages read do not depend on it.
constexpr size_t kChunkBytes = 1 << 20;

absl::StatusOr<ProgramRun> Testutil(std::vector<std::string> args) {
  args.insert(args.begin(), kTestutil);
  return RunProgram(kTestutil, args, Capture::kStdout);
}

// The kilobytes of /proc/meminfo's MemTotal line.
absl::StatusOr<uint64_t> MemTotalKb() {
  ASSIGN_OR_RETURN(std::string meminfo, ReadFileToString("/proc/meminfo"));
  for (std::string_view line : absl::StrSplit(meminfo, '\n')) {
    if (absl::ConsumePrefix(&line, "MemTotal:")) {
      uint64_t kb = 0;
      line = absl::StripAsciiWhitespace(line);
      if (absl::ConsumeSuffix(&line, " kB") && absl::SimpleAtoi(line, &kb)) {
        return kb;
      }
    }
  }
  return NotFoundErrorBuilder() << "no MemTotal line in /proc/meminfo";
}

TEST(ReclaimCheckFactsTest,
     PassesBeforeReclaimAndFailsAfterReadingTwiceTheMemory) {
  ASSERT_OK_AND_ASSIGN(ProgramRun counters, Testutil({"reclaim-counters"}));
  ASSERT_EQ(counters.wait_status, 0) << counters.output;
  std::vector<std::string> readings = absl::StrSplit(counters.output, ' ');
  ASSERT_EQ(readings.size(), 2u) << counters.output;
  const std::string &base = readings[0];

  ASSERT_OK_AND_ASSIGN(ProgramRun fresh, Testutil({"reclaim-check", base}));
  EXPECT_EQ(fresh.wait_status, 0) << fresh.output;
  EXPECT_THAT(fresh.output, HasSubstr(absl::StrCat("base ", base)));

  ASSERT_OK_AND_ASSIGN(uint64_t mem_kb, MemTotalKb());
  uint64_t size = mem_kb * kBytesPerKb * kTimesTheMemory;
  std::string path = absl::StrCat(TestTmp(), "/big");
  ASSERT_THAT(WriteStringToFile(path, ""), absl_testing::IsOk());
  ASSERT_THAT(BackingTruncate(path, static_cast<off_t>(size)),
              absl_testing::IsOk());
  {
    ASSERT_OK_AND_ASSIGN(FileDescriptor fd,
                         BackingOpenat(DirFd::kCwd, path, O_RDONLY));
    std::vector<char> chunk(kChunkBytes);
    uint64_t read = 0;
    while (true) {
      ASSERT_OK_AND_ASSIGN(size_t n,
                           BackingRead(fd, chunk.data(), chunk.size()));
      if (n == 0) break;
      read += n;
    }
    ASSERT_EQ(read, size);
  }

  ASSERT_OK_AND_ASSIGN(ProgramRun after, Testutil({"reclaim-check", base}));
  EXPECT_NE(after.wait_status, 0)
      << "reading " << size << " bytes in a guest of " << mem_kb
      << " kB did not fail the check: " << after.output;
  EXPECT_THAT(after.output, HasSubstr("pages reclaimed (pgscan "));
}

}  // namespace
}  // namespace dcfs
