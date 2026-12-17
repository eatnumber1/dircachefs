// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
#include "test/qemu/vhost_user_blk_io.h"

#include <sys/mman.h>
#include <sys/stat.h>
#include <sys/types.h>

#include <cstddef>
#include <cstdint>
#include <memory>
#include <span>
#include <utility>

#include "absl/status/status.h"
#include "absl/status/status_macros.h"
#include "absl/status/statusor.h"
#include "absl/strings/str_cat.h"
#include "dcfs/backing_syscalls.h"
#include "dcfs/fd.h"
#include "dcfs/syscalls.h"

namespace dcfs {

MappedGuestMemory::~MappedGuestMemory() {
  for (std::span<std::byte> mapping : mappings_) {
    syscalls::munmap(mapping.data(), mapping.size()).IgnoreError();
  }
}

absl::StatusOr<std::span<std::byte>> MappedGuestMemory::Map(
    int fd, std::uint64_t offset, std::uint64_t size) {
  if (size == 0) return absl::InvalidArgumentError("an empty region");
  BorrowedFd region(fd);
  // A shared mapping past the end of the file maps but faults (SIGBUS) on
  // first access, so it is refused here.
  ASSIGN_OR_RETURN(struct stat info, backing::BackingFstat(region.get()));
  auto file_bytes = static_cast<std::uint64_t>(info.st_size);
  if (offset > file_bytes || size > file_bytes - offset) {
    return absl::InvalidArgumentError(
        absl::StrCat("region [", offset, ", +", size,
                     ") is past the end of the ", file_bytes, "-byte file"));
  }
  ASSIGN_OR_RETURN(
      void *address,
      syscalls::mmap(nullptr, size, PROT_READ | PROT_WRITE, MAP_SHARED,
                     region.get(), static_cast<off_t>(offset)));
  std::span<std::byte> mapping(static_cast<std::byte *>(address), size);
  mappings_.push_back(mapping);
  return mapping;
}

absl::StatusOr<std::unique_ptr<FileBlockStore>> FileBlockStore::Create(
    FileDescriptor image) {
  if (!image.valid()) return absl::InvalidArgumentError("no image");
  ASSIGN_OR_RETURN(struct stat info, backing::BackingFstat(image));
  return std::unique_ptr<FileBlockStore>(new FileBlockStore(
      std::move(image), static_cast<std::uint64_t>(info.st_size)));
}

FileBlockStore::FileBlockStore(FileDescriptor image, std::uint64_t size_bytes)
    : image_(std::move(image)), size_bytes_(size_bytes) {}

absl::Status FileBlockStore::Read(std::uint64_t offset,
                                  std::span<std::byte> out) {
  std::size_t have = 0;
  while (have < out.size()) {
    ASSIGN_OR_RETURN(std::size_t count,
                     backing::BackingPread(image_, out.data() + have,
                                           out.size() - have, offset + have));
    if (count == 0) {
      return absl::OutOfRangeError(
          absl::StrCat("the image ends ", out.size() - have,
                       " bytes short of the read at ", offset));
    }
    have += count;
  }
  return absl::OkStatus();
}

absl::Status FileBlockStore::Write(std::uint64_t offset,
                                   std::span<const std::byte> data) {
  std::size_t done = 0;
  while (done < data.size()) {
    ASSIGN_OR_RETURN(std::size_t count,
                     backing::BackingPwrite(image_, data.data() + done,
                                            data.size() - done, offset + done));
    if (count == 0) return absl::DataLossError("the image took no bytes");
    done += count;
  }
  return absl::OkStatus();
}

absl::Status FileBlockStore::Flush() { return backing::BackingFsync(image_); }

}  // namespace dcfs
