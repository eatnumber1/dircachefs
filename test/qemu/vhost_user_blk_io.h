// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
// The device's real guest memory and image (row F1540, step 7a): the guest's
// memfd mapped shared, and the image as a file.
#ifndef TEST_QEMU_VHOST_USER_BLK_IO_H_
#define TEST_QEMU_VHOST_USER_BLK_IO_H_

#include <cstddef>
#include <cstdint>
#include <memory>
#include <span>
#include <vector>

#include "absl/status/status.h"
#include "absl/status/statusor.h"
#include "dcfs/fd.h"
#include "test/qemu/vhost_user_blk.h"

namespace dcfs {

// Each Map is an mmap(MAP_SHARED) of the region's descriptor, so the guest's
// writes and the device's are one memory; all are unmapped when this is
// destroyed.
class MappedGuestMemory : public GuestMemory {
 public:
  MappedGuestMemory() = default;
  MappedGuestMemory(const MappedGuestMemory &) = delete;
  MappedGuestMemory &operator=(const MappedGuestMemory &) = delete;
  MappedGuestMemory(MappedGuestMemory &&) = delete;
  MappedGuestMemory &operator=(MappedGuestMemory &&) = delete;
  ~MappedGuestMemory() override;

  // InvalidArgument for a zero `size`; the kernel's error for an `offset`
  // that is not a page multiple or a descriptor that cannot be mapped.
  absl::StatusOr<std::span<std::byte>> Map(int fd, std::uint64_t offset,
                                           std::uint64_t size) override;

 private:
  std::vector<std::span<std::byte>> mappings_;
};

class FileBlockStore : public BlockStore {
 public:
  // `image` is open for reading and writing.
  static absl::StatusOr<std::unique_ptr<FileBlockStore>> Create(
      FileDescriptor image);

  std::uint64_t size_bytes() const override { return size_bytes_; }
  // OutOfRange for a read that reaches past the end of the file.
  absl::Status Read(std::uint64_t offset, std::span<std::byte> out) override;
  absl::Status Write(std::uint64_t offset,
                     std::span<const std::byte> data) override;
  // fsync(2) of the image.
  absl::Status Flush() override;

 private:
  FileBlockStore(FileDescriptor image, std::uint64_t size_bytes);

  FileDescriptor image_;
  std::uint64_t size_bytes_;
};

}  // namespace dcfs

#endif  // TEST_QEMU_VHOST_USER_BLK_IO_H_
