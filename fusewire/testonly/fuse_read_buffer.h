// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
// The buffer that a FUSE server of a test's own reads /dev/fuse into.
#ifndef FUSEWIRE_TESTONLY_FUSE_READ_BUFFER_H_
#define FUSEWIRE_TESTONLY_FUSE_READ_BUFFER_H_

#include <cstddef>
#include <span>

#include "absl/status/statusor.h"
#include "bedrock/fd.h"

namespace dcfs {

// A shared mapping, so that another thread of the test may fork (InChild) while
// the server is inside its read. A fork makes private memory copy-on-write, and
// fs/fuse/dev.c:fuse_copy_fill takes the reader's page with
// iov_iter_get_pages2, which does not pin it (Linux v7.3.9). If this process
// writes to the page between the two, it goes on with a copy, the kernel fills
// the old page, and the read returns the length of a request that is not in the
// buffer. Read, not pinned: the moment is inside the kernel's copy; if a later
// kernel pins the page, a private buffer does as well.
class FuseReadBuffer {
 public:
  static absl::StatusOr<FuseReadBuffer> OfSize(size_t size);

  FuseReadBuffer(FuseReadBuffer &&other) noexcept;
  FuseReadBuffer &operator=(FuseReadBuffer &&) = delete;
  FuseReadBuffer(const FuseReadBuffer &) = delete;
  FuseReadBuffer &operator=(const FuseReadBuffer &) = delete;
  ~FuseReadBuffer();

  // read(2) of `device`: the request's bytes, which stay until the next Read.
  absl::StatusOr<std::span<const char>> Read(const FileDescriptor &device);

 private:
  explicit FuseReadBuffer(std::span<char> mapped) : mapped_(mapped) {}

  // Empty once moved from.
  std::span<char> mapped_;
};

}  // namespace dcfs

#endif  // FUSEWIRE_TESTONLY_FUSE_READ_BUFFER_H_
