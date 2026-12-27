// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
#include "fusewire/testonly/fuse_read_buffer.h"

#include <fcntl.h>
#include <sys/mman.h>

#include <cstddef>
#include <span>
#include <utility>

#include "absl/status/status_macros.h"
#include "absl/status/status_matchers.h"
#include "absl/status/statusor.h"
#include "bedrock/backing_syscalls.h"
#include "bedrock/fd.h"
#include "bedrock/span_of.h"
#include "bedrock/syscalls.h"
#include "gmock/gmock.h"

namespace dcfs {

absl::StatusOr<FuseReadBuffer> FuseReadBuffer::OfSize(size_t size) {
  ASSIGN_OR_RETURN(FileDescriptor zero, syscalls::open("/dev/zero", O_RDWR));
  ASSIGN_OR_RETURN(void *map,
                   syscalls::mmap(nullptr, size, PROT_READ | PROT_WRITE,
                                  MAP_SHARED, zero, 0));
  return FuseReadBuffer(SpanOf(static_cast<char *>(map), size));
}

FuseReadBuffer::FuseReadBuffer(FuseReadBuffer &&other) noexcept
    : mapped_(std::exchange(other.mapped_, {})) {}

FuseReadBuffer::~FuseReadBuffer() {
  if (mapped_.empty()) return;
  EXPECT_THAT(syscalls::munmap(mapped_.data(), mapped_.size()),
              ::absl_testing::IsOk());
}

absl::StatusOr<std::span<const char>> FuseReadBuffer::Read(
    const FileDescriptor &device) {
  ASSIGN_OR_RETURN(size_t n,
                   BackingRead(device, mapped_.data(), mapped_.size()));
  return mapped_.first(n);
}

}  // namespace dcfs
