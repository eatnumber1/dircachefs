// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
#include "dcfs/testonly/syscalls_extra.h"

#include <linux/mman.h>
#include <sys/reboot.h>
#include <sys/syscall.h>
#include <unistd.h>

#include <cerrno>
#include <cstdint>
#include <string>
#include <string_view>

#include "absl/status/status.h"
#include "absl/status/statusor.h"
#include "absl/strings/str_cat.h"
#include "dcfs/escape.h"
#include "dcfs/fd.h"
#include "dcfs/status.h"
#include "dcfs/testonly/files.h"

namespace dcfs {

absl::Status Access(std::string_view path, int mode) {
  std::string path_str(path);
  if (::access(path_str.c_str(), mode) == -1) {
    return ErrnoToStatus(errno,
                         absl::StrCat("access(", EscapeBytes(path), ")"));
  }
  return absl::OkStatus();
}

absl::Status Cachestat(const FileDescriptor &fd,
                       const struct cachestat_range &range,
                       struct cachestat &cstat, unsigned int flags) {
  if (::syscall(SYS_cachestat, testonly::DescriptorNumber(fd), &range, &cstat,
                flags) == -1) {
    return ErrnoToStatus(errno, "cachestat");
  }
  return absl::OkStatus();
}

absl::StatusOr<uint64_t> IoSetup(unsigned events) {
  uint64_t context = 0;
  if (::syscall(SYS_io_setup, events, &context) == -1) {
    return ErrnoToStatus(errno, "io_setup");
  }
  return context;
}

absl::Status IoDestroy(uint64_t context) {
  if (::syscall(SYS_io_destroy, context) == -1) {
    return ErrnoToStatus(errno, "io_destroy");
  }
  return absl::OkStatus();
}

absl::Status Rseq(void *area, uint32_t length, int flags, uint32_t signature) {
  if (::syscall(SYS_rseq, area, length, flags, signature) == -1) {
    return ErrnoToStatus(errno, "rseq");
  }
  return absl::OkStatus();
}

absl::StatusOr<int> Bpf(int command, void *attr, unsigned size) {
  auto result = ::syscall(SYS_bpf, command, attr, size);
  if (result == -1) return ErrnoToStatus(errno, "bpf");
  return static_cast<int>(result);
}

absl::Status Reboot(int command) {
  if (::reboot(command) == -1) return ErrnoToStatus(errno, "reboot");
  return absl::OkStatus();
}

}  // namespace dcfs
