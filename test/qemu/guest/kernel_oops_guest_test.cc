// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
// /bin/kernel_oops, the binary guest/init and guest/lib.sh run, reads the
// kernel ring buffer of a clean boot and prints nothing: no failure, so no
// KERNEL-OOPS: or KERNEL-LOG: line (a bare boot's log has none, or the
// host's verdict would already fail every guest). Its output on a log with a
// failure is checked on the text in //test/qemu:kernel_oops_test; no test
// provokes a kernel warning on purpose.
#include <sys/wait.h>

#include <string>
#include <string_view>
#include <vector>

#include "absl/status/status_matchers.h"
#include "absl/strings/str_cat.h"
#include "bedrock/subprocess.h"
#include "bedrock/testonly/assert_ok_and_assign.h"
#include "bedrock/testonly/files.h"
#include "gmock/gmock.h"
#include "gtest/gtest.h"
#include "test/qemu/guest/kernel_log.h"

namespace dcfs {
namespace {

using ::absl_testing::IsOk;
using ::testing::HasSubstr;
using ::testing::Not;

TEST(KernelOopsGuestTest, ACleanBootPrintsNothingAndExitsZero) {
  std::vector<std::string> argv = {"kernel_oops"};
  ASSERT_OK_AND_ASSIGN(ProgramRun run,
                       RunProgram("/bin/kernel_oops", argv, Capture::kOutput));
  ASSERT_TRUE(WIFEXITED(run.wait_status)) << run.wait_status;
  EXPECT_EQ(WEXITSTATUS(run.wait_status), 0) << run.output;
  EXPECT_EQ(run.output, "");
}

// KernelLog reads the ring buffer as dmesg prints it: a line written to
// /dev/kmsg (one write is one record, Documentation/ABI/testing/dev-kmsg)
// is in it, with no "<level>" prefix.
TEST(KernelLogGuestTest, ALineWrittenToKmsgIsInTheLogWithoutItsLevel) {
  constexpr std::string_view kLine = "dcfs-kernel-log-test 5f3a9c";
  ASSERT_THAT(WriteStringToFile("/dev/kmsg", absl::StrCat("<6>", kLine, "\n")),
              IsOk());
  ASSERT_OK_AND_ASSIGN(std::string log, KernelLog());
  EXPECT_THAT(log, HasSubstr(kLine));
  EXPECT_THAT(log, Not(HasSubstr(absl::StrCat("<6>", kLine))));
}

}  // namespace
}  // namespace dcfs
