// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
// /bin/kernel_oops, the binary guest/init and guest/lib.sh run, reads the
// kernel ring buffer of a clean boot and prints nothing: no failure, so no
// KERNEL-OOPS: or KERNEL-LOG: line (a bare boot's log has none, or the
// host's verdict would already fail every guest). Its output on a log with a
// failure is checked on the text in //test/qemu:kernel_oops_test; no test
// provokes a kernel warning on purpose.
#include <sys/wait.h>

#include <string>
#include <vector>

#include "dcfs/subprocess.h"
#include "dcfs/testonly/assert_ok_and_assign.h"
#include "gtest/gtest.h"

namespace dcfs::testonly {
namespace {

TEST(KernelOopsGuestTest, ACleanBootPrintsNothingAndExitsZero) {
  std::vector<std::string> argv = {"kernel_oops"};
  ASSERT_OK_AND_ASSIGN(ProgramRun run,
                       RunProgram("/bin/kernel_oops", argv, Capture::kOutput));
  ASSERT_TRUE(WIFEXITED(run.wait_status)) << run.wait_status;
  EXPECT_EQ(WEXITSTATUS(run.wait_status), 0) << run.output;
  EXPECT_EQ(run.output, "");
}

}  // namespace
}  // namespace dcfs::testonly
