// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
// A file handle as name_to_handle_at(2) gives it, with its bytes readable and
// writable by offset, for the tests that pin what the handle of each file
// system holds and what open_by_handle_at(2) does with a handle whose
// generation is changed (kernel_facts_handle_bytes_test,
// kernel_facts_xfs_bulkstat_test, kernel_facts_fuse_handles_test).
#ifndef TEST_QEMU_GUEST_EXPORTED_HANDLE_H_
#define TEST_QEMU_GUEST_EXPORTED_HANDLE_H_

#include <fcntl.h>

#include <array>
#include <cstddef>
#include <cstdint>
#include <string_view>

#include "absl/status/status.h"
#include "absl/status/status_macros.h"
#include "absl/status/statusor.h"
#include "bedrock/backing_syscalls.h"
#include "bedrock/fd.h"

namespace dcfs {

// The most bytes a handle has (MAX_HANDLE_SZ, name_to_handle_at(2)).
inline constexpr size_t kMaxHandleBytes = 128;
inline constexpr size_t kBitsPerByte = 8;

class ExportedHandle {
 public:
  // The handle of `path` (relative to the working directory) as the kernel
  // gives it; `flags` as name_to_handle_at's.
  static absl::StatusOr<ExportedHandle> Of(std::string_view path,
                                           int flags = 0) {
    ExportedHandle handle;
    handle.get().handle_bytes = kMaxHandleBytes;
    int mount_id = 0;
    RETURN_IF_ERROR(BackingNameToHandleAt(DirFd::kCwd, path, handle.get(),
                                          mount_id, flags));
    return handle;
  }

  const file_handle &get() const {
    return *reinterpret_cast<const file_handle *>(&buffer_.front());
  }
  file_handle &get() {
    return *reinterpret_cast<file_handle *>(&buffer_.front());
  }

  int type() const { return get().handle_type; }
  size_t bytes() const { return get().handle_bytes; }

  // The little-endian number of `width` bytes (4 or 8) at `offset` of the
  // handle's own bytes: every file system here writes its fields in the
  // machine's order, and the guests are little-endian.
  uint64_t Field(size_t offset, size_t width) const {
    uint64_t value = 0;
    for (size_t i = 0; i < width; ++i) {
      value |= uint64_t{buffer_.at(sizeof(file_handle) + offset + i)}
               << (kBitsPerByte * i);
    }
    return value;
  }
  void SetField(size_t offset, size_t width, uint64_t value) {
    for (size_t i = 0; i < width; ++i) {
      buffer_.at(sizeof(file_handle) + offset + i) =
          static_cast<unsigned char>(value >> (kBitsPerByte * i));
    }
  }

 private:
  alignas(file_handle)
      std::array<unsigned char, sizeof(file_handle) + kMaxHandleBytes> buffer_ =
          {};
};

}  // namespace dcfs

#endif  // TEST_QEMU_GUEST_EXPORTED_HANDLE_H_
