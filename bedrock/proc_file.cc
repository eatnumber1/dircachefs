// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
#include "bedrock/proc_file.h"

#include <fcntl.h>
#include <sys/types.h>

#include <cstddef>
#include <span>
#include <string>
#include <string_view>

#include "absl/functional/function_ref.h"
#include "absl/status/status_macros.h"
#include "absl/status/statusor.h"
#include "bedrock/fd.h"
#include "bedrock/syscalls.h"

namespace bedrock {

namespace {

// What `read` reads up to the end. It is given a place for the next bytes, and
// how many there are before them.
absl::StatusOr<std::string> ReadToEnd(
    absl::FunctionRef<absl::StatusOr<size_t>(std::span<char>, size_t)> read) {
  std::string contents;
  constexpr size_t kBufferSize = 65536;
  char buf[kBufferSize];
  while (true) {
    ASSIGN_OR_RETURN(size_t n, read(buf, contents.size()));
    if (n == 0) return contents;
    contents.append(buf, n);
  }
}

}  // namespace

absl::StatusOr<std::string> ReadProcFile(std::string_view path) {
  // procfs is not the backing filesystem, so the open and the read are
  // syscalls.h's.
  ASSIGN_OR_RETURN(FileDescriptor fd, syscalls::open(path, O_RDONLY));
  // By read(2): a pread(2) is counted as one of a backing file
  // (dcfs/testonly/io_counts.h).
  return ReadToEnd([&fd](std::span<char> into, size_t /*offset*/) {
    return syscalls::read(fd, into.data(), into.size());
  });
}

absl::StatusOr<std::string> ReadProcFile(const FileDescriptor &file) {
  return ReadToEnd([&file](std::span<char> into, size_t offset) {
    return syscalls::pread(file, into.data(), into.size(),
                           static_cast<off_t>(offset));
  });
}

absl::StatusOr<std::string> ReadMountinfo() {
  return ReadProcFile("/proc/self/mountinfo");
}

}  // namespace bedrock
