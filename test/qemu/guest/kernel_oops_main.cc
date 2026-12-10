// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
// Prints KernelOopsReport (guest/kernel_oops.h) of the kernel's ring buffer,
// for guest/init's mem_report and the guests that are cut early. Exit
// status 0 whether or not the log has a failure (the host's verdict reads
// the KERNEL-OOPS: lines); 1 when the ring buffer cannot be read.
#include <sys/klog.h>

#include <cerrno>
#include <cstddef>
#include <cstdio>
#include <string>

#include "absl/status/status.h"
#include "absl/strings/str_format.h"
#include "dcfs/status.h"
#include "test/qemu/guest/kernel_oops.h"

namespace {
// <linux/syslog.h>'s SYSLOG_ACTION_READ_ALL and SYSLOG_ACTION_SIZE_BUFFER.
constexpr int kReadAll = 3;
constexpr int kSizeBuffer = 10;

int Fail(const absl::Status &status) {
  absl::FPrintF(stderr, "kernel_oops: %s\n", status.ToString());
  return 1;
}
}  // namespace

int main() {
  int size = klogctl(kSizeBuffer, nullptr, 0);
  if (size < 0) return Fail(dcfs::ErrnoToStatus(errno, "klogctl(SIZE_BUFFER)"));
  std::string log(static_cast<std::size_t>(size), '\0');
  int read = klogctl(kReadAll, log.data(), size);
  if (read < 0) return Fail(dcfs::ErrnoToStatus(errno, "klogctl(READ_ALL)"));
  log.resize(static_cast<std::size_t>(read));
  for (const std::string &line :
       dcfs::testonly::KernelOopsReport(dcfs::testonly::StripLogLevels(log))) {
    absl::FPrintF(stdout, "%s\n", line);
  }
  return 0;
}
