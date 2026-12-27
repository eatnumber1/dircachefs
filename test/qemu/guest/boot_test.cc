// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
// What a guest stands on before any test runs: its busybox, a test disk made
// like a real one, the counters of the COST line on each kind of disk, and
// testutil's waits. A wait has no timeout and no interval, so each is right in
// whichever order the waiter and the event come; a hang is the failure.
#include <fcntl.h>
// include-cleaner looks for WEXITSTATUS in <stdlib.h>, not <cstdlib>.
// NOLINTNEXTLINE(modernize-deprecated-headers): the macro's header
#include <stdlib.h>
#include <sys/stat.h>
#include <sys/statfs.h>
#include <sys/types.h>

#include <cstddef>
#include <cstdint>
#include <future>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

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
#include "bedrock/subprocess.h"
#include "bedrock/syscalls.h"
#include "bedrock/testonly/assert_ok_and_assign.h"
#include "bedrock/testonly/files.h"
#include "bedrock/testonly/process.h"
#include "gmock/gmock.h"
#include "gtest/gtest.h"
#include "test/qemu/guest/aligned_buffer.h"

namespace dcfs {
namespace {

using ::absl_testing::IsOk;
using ::absl_testing::IsOkAndHolds;
using ::testing::StartsWith;

constexpr size_t kWritten = size_t{1} << 20;
constexpr uint64_t kSectorBytes = 512;
constexpr std::string_view kCostReport = "/bin/cost_report";
constexpr mode_t kFileMode = 0600;

absl::StatusOr<std::string> Output(const std::vector<std::string> &command) {
  ASSIGN_OR_RETURN(ProgramRun run,
                   RunProgram(command.front(), command, Capture::kOutput));
  if (run.wait_status != 0) {
    return InternalErrorBuilder()
           << command.front() << " " << DescribeWaitStatus(run.wait_status)
           << ": " << run.output;
  }
  return std::move(run).output;
}

TEST(BootTest, BusyboxIsDebiansOfThePinnedSeries) {
  EXPECT_THAT(Output({"/bin/busybox"}),
              IsOkAndHolds(StartsWith("BusyBox v1.37.0 (Debian ")));
}

// mke2fs's own choice for a disk this small is 1 KiB; the checked-in
// mke2fs.conf has the block size of a real disk.
TEST(BootTest, ASmallTestDiskHasTheBlocksOfARealOne) {
  constexpr size_t kBlock = 4096;
  ASSERT_OK_AND_ASSIGN(struct statfs disk,
                       syscalls::statfs(::testing::TempDir()));
  EXPECT_EQ(disk.f_bsize, kBlock);
}

// What the COST line of guest/init counts. As a member of the cost cgroup,
// this test writes 1 MiB with direct I/O, so that the write is the writer's
// own, and the disks' counters and the cgroup's have to rise by it: counters
// that see nothing print a plausible 0.
class CostReportTest : public ::testing::Test {
 protected:
  struct Counts {
    uint64_t writes = 0;
    uint64_t sectors_written = 0;
    uint64_t cgroup_writes = 0;
    uint64_t cgroup_bytes = 0;
  };

  void SetUp() override { ASSERT_OK_AND_ASSIGN(before_, Report()); }

  static absl::StatusOr<Counts> Report() {
    ASSIGN_OR_RETURN(std::string line,
                     Output({std::string(kCostReport), "report",
                             "/sys/fs/cgroup/dcfs", "", "", "0 0 0 0 0"}));
    Counts counts;
    ASSIGN_OR_RETURN(counts.writes, Field(line, "writes="));
    ASSIGN_OR_RETURN(counts.sectors_written, Field(line, "sectors_written="));
    ASSIGN_OR_RETURN(counts.cgroup_writes, Field(line, "dcfs_writes="));
    ASSIGN_OR_RETURN(counts.cgroup_bytes, Field(line, "dcfs_write_bytes="));
    return counts;
  }

  static absl::StatusOr<uint64_t> Field(std::string_view line,
                                        std::string_view name) {
    for (std::string_view word : absl::StrSplit(line, absl::ByAnyChar(" \n"))) {
      uint64_t value = 0;
      if (absl::ConsumePrefix(&word, name) && absl::SimpleAtoi(word, &value)) {
        return value;
      }
    }
    return NotFoundErrorBuilder() << "no " << name << " in: " << line;
  }

  static absl::Status Write(std::string_view path) {
    ASSIGN_OR_RETURN(
        FileDescriptor file,
        syscalls::open(path, O_WRONLY | O_CREAT | O_DIRECT, kFileMode));
    AlignedBuffer buffer = MakeAlignedBuffer(kWritten);
    return BackingPwrite(file, buffer.get(), kWritten, 0).status();
  }

  void ExpectTheWriteIsCounted() const {
    ASSERT_OK_AND_ASSIGN(Counts after, Report());
    EXPECT_GE(after.writes, before_.writes + 1);
    EXPECT_GE(after.sectors_written,
              before_.sectors_written + (kWritten / kSectorBytes));
    EXPECT_GE(after.cgroup_writes, before_.cgroup_writes + 1);
    EXPECT_GE(after.cgroup_bytes, before_.cgroup_bytes + kWritten);
  }

 private:
  Counts before_;
};

TEST_F(CostReportTest, CountsAWriteToAVirtioDisk) {
  ASSERT_THAT(Write(absl::StrCat(::testing::TempDir(), "written")), IsOk());
  ExpectTheWriteIsCounted();
}

TEST_F(CostReportTest, CountsAWriteToAScsiDisk) {
  ASSERT_THAT(Write("/dev/dcfs-scsi/sda"), IsOk());
  ExpectTheWriteIsCounted();
}

// testutil's waits, for scripts and for guest/init.
class TestutilWaitTest : public ::testing::Test {
 protected:
  using ExitStatus = std::future<absl::StatusOr<int>>;

  // `testutil arguments...`, running while the test goes on.
  static ExitStatus Start(std::vector<std::string> arguments) {
    arguments.insert(arguments.begin(), "testutil");
    return std::async(
        std::launch::async,
        [command = std::move(arguments)]() -> absl::StatusOr<int> {
          ASSIGN_OR_RETURN(ProgramRun run, RunProgram("/bin/testutil", command,
                                                      Capture::kNothing));
          return WEXITSTATUS(run.wait_status);
        });
  }

  // How `command` ends when the process it is told to watch, its last
  // argument, ends without the event.
  static absl::StatusOr<int> WhenTheProcessEnds(
      std::vector<std::string> command) {
    ASSIGN_OR_RETURN(pid_t pid, RunCopiedProgram(Path("watched")));
    command.push_back(absl::StrCat(pid));
    ExitStatus wait = Start(std::move(command));
    absl::Status ended = EndProgram(pid);
    ASSIGN_OR_RETURN(int status, wait.get());
    RETURN_IF_ERROR(ended);
    return status;
  }

  // TempDir ends in a slash, and /proc/mounts has each path in its shortest
  // form.
  static std::string Path(std::string_view name) {
    return absl::StrCat(::testing::TempDir(), name);
  }
};

TEST_F(TestutilWaitTest, WaitmountSeesAMountComeAndGo) {
  std::string directory = Path("mount");
  ASSERT_THAT(BackingMkdirat(DirFd::kCwd, directory, S_IRWXU), IsOk());
  ExitStatus present = Start({"waitmount", directory, "present"});
  EXPECT_THAT(BackingMount("tmpfs", directory, "tmpfs", 0, nullptr), IsOk());
  EXPECT_THAT(present.get(), IsOkAndHolds(0));
  ExitStatus absent = Start({"waitmount", directory, "absent"});
  EXPECT_THAT(BackingUmount2(directory, 0), IsOk());
  EXPECT_THAT(absent.get(), IsOkAndHolds(0));
  EXPECT_THAT(WhenTheProcessEnds({"waitmount", directory, "present"}),
              IsOkAndHolds(1));
}

TEST_F(TestutilWaitTest, WaitlineSeesTheText) {
  ExitStatus wait = Start({"waitline", Path("line"), "READY"});
  EXPECT_THAT(WriteStringToFile(Path("line"), "READY\n"), IsOk());
  EXPECT_THAT(wait.get(), IsOkAndHolds(0));
  EXPECT_THAT(WhenTheProcessEnds({"waitline", Path("no-line"), "READY"}),
              IsOkAndHolds(1));
}

TEST_F(TestutilWaitTest, WaitpathSeesThePath) {
  ExitStatus wait = Start({"waitpath", Path("path")});
  EXPECT_THAT(WriteStringToFile(Path("path"), ""), IsOk());
  EXPECT_THAT(wait.get(), IsOkAndHolds(0));
  EXPECT_THAT(Start({"waitpath", Path("path")}).get(), IsOkAndHolds(0));
  EXPECT_THAT(WhenTheProcessEnds({"waitpath", Path("no-path")}),
              IsOkAndHolds(1));
}

// The rest of waitexit is waitexit_test's, with a kernel of its own making.
TEST_F(TestutilWaitTest, WaitexitSeesTheProcessEnd) {
  EXPECT_THAT(WhenTheProcessEnds({"waitexit"}), IsOkAndHolds(0));
}

}  // namespace
}  // namespace dcfs
