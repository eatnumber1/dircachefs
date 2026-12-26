// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
#include "test/qemu/guest/kernel_log.h"

#include <cstddef>
#include <string>

#include "absl/status/status_macros.h"
#include "absl/status/statusor.h"
#include "bedrock/testonly/syscalls_extra.h"
#include "test/qemu/guest/kernel_oops.h"

namespace dcfs {
namespace {

// <linux/syslog.h>'s SYSLOG_ACTION_READ_ALL and SYSLOG_ACTION_SIZE_BUFFER.
constexpr int kReadAll = 3;
constexpr int kSizeBuffer = 10;

}  // namespace

absl::StatusOr<std::string> KernelLog() {
  ASSIGN_OR_RETURN(int size, Klogctl(kSizeBuffer, {}));
  std::string log(static_cast<std::size_t>(size), '\0');
  ASSIGN_OR_RETURN(int read, Klogctl(kReadAll, log));
  log.resize(static_cast<std::size_t>(read));
  return StripLogLevels(log);
}

}  // namespace dcfs
