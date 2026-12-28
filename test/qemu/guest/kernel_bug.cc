// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
#include "test/qemu/guest/kernel_bug.h"

// include-cleaner looks for WIFEXITED in <stdlib.h>, not <cstdlib>.
// NOLINTNEXTLINE(modernize-deprecated-headers)
#include <stdlib.h>

#include <array>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

#include "absl/status/status_macros.h"
#include "absl/status/statusor.h"
#include "absl/strings/str_cat.h"
#include "absl/strings/str_format.h"
#include "absl/strings/str_split.h"
#include "absl/strings/strip.h"
#include "bedrock/status.h"
#include "bedrock/subprocess.h"
#include "bedrock/testonly/files.h"
#include "bedrock/testonly/process.h"

namespace dcfs {
namespace {

constexpr std::string_view kData = "/test/data/";

// The exit statuses of a reproducer; any other is that it could not work.
constexpr int kBugDidNotShow = 0;
constexpr int kKernelLoggedTheBug = 1;

}  // namespace

absl::StatusOr<std::string> ReproduceKernelBug(std::string_view helper) {
  // A kernel that prints an oops does not wait for the serial port's lock
  // (serial8250_console_write, drivers/tty/serial/8250/8250_port.c, 6.18). With
  // two CPUs it can undo the other's switching on of the transmit interrupt,
  // which stops the guest's output for good. An oops raises the console's level
  // unless it is 0 (console_verbose, kernel/printk/printk.c).
  RETURN_IF_ERROR(WriteStringToFile("/proc/sys/kernel/printk", "0"));
  std::array environment = {
      std::pair<std::string, std::string>("MKFS", "0"),
      std::pair<std::string, std::string>("HELPER",
                                          absl::StrCat(kData, helper)),
      std::pair<std::string, std::string>("DMSETUP", "/usr/sbin/dmsetup"),
  };
  std::vector<std::string> command = {"sh", absl::StrCat(kData, "reproduce.sh"),
                                      "/dev/vdb"};
  ASSIGN_OR_RETURN(ProgramRun run,
                   RunProgram("/bin/sh", command, Capture::kOutput,
                              {.environment = environment}));
  absl::PrintF("%s", run.output);
  std::string line;
  for (std::string_view printed : absl::StrSplit(run.output, '\n')) {
    if (absl::ConsumePrefix(&printed, "kernel: ")) line = printed;
  }
  if (WIFEXITED(run.wait_status)) {
    int status = WEXITSTATUS(run.wait_status);
    if (status == kBugDidNotShow) return std::string();
    if (status == kKernelLoggedTheBug && !line.empty()) {
      absl::PrintF("  would FAIL (kernel: %s)\n", line);
      return line;
    }
  }
  return InternalErrorBuilder()
         << "reproduce.sh " << DescribeWaitStatus(run.wait_status);
}

}  // namespace dcfs
