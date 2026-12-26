// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
#include "examples/loopback/source_handles.h"

#include <fcntl.h>
#include <linux/magic.h>
#include <sys/statfs.h>

#include <array>
#include <bit>
#include <cstdint>
#include <limits>
#include <optional>
#include <span>
#include <string>
#include <string_view>
#include <utility>

#include "absl/algorithm/container.h"
#include "absl/container/fixed_array.h"
#include "absl/status/status_macros.h"
#include "absl/status/statusor.h"
#include "bedrock/fd.h"
#include "bedrock/ret_check.h"
#include "bedrock/span_of.h"
#include "bedrock/status.h"
#include "bedrock/syscalls.h"

namespace loopback {
namespace {

namespace syscalls = ::dcfs::syscalls;
using ::dcfs::FileDescriptor;

// The handle of an ext4 file (Linux 6.18 include/linux/exportfs.h,
// FILEID_INO32_GEN).
constexpr int kInodeAndGeneration = 1;
struct InodeAndGeneration {
  uint32_t inode = 0;
  uint32_t generation = 0;
};
using Bytes = std::array<uint8_t, sizeof(InodeAndGeneration)>;

}  // namespace

absl::StatusOr<FileHandle> FileHandle::Of(dcfs::DirFd directory,
                                          std::string_view path, int flags) {
  absl::FixedArray<uint8_t> buffer(sizeof(file_handle) + MAX_HANDLE_SZ);
  file_handle &handle = *reinterpret_cast<file_handle *>(buffer.data());
  handle.handle_bytes = MAX_HANDLE_SZ;
  int mount = 0;
  RETURN_IF_ERROR(
      syscalls::name_to_handle_at(directory, path, handle, mount, flags));
  std::span<const uint8_t> bytes =
      dcfs::SpanOf<const uint8_t>(handle.f_handle, handle.handle_bytes);
  return FileHandle{.type = handle.handle_type,
                    .bytes = {bytes.begin(), bytes.end()}};
}

absl::StatusOr<FileDescriptor> FileHandle::Open(const FileDescriptor &mount,
                                                int flags) const {
  absl::FixedArray<uint8_t> buffer(sizeof(file_handle) + bytes.size());
  file_handle &handle = *reinterpret_cast<file_handle *>(buffer.data());
  handle.handle_bytes = static_cast<unsigned int>(bytes.size());
  handle.handle_type = type;
  // f_handle has no length: the copy runs into the buffer past it.
  absl::c_copy(bytes, static_cast<uint8_t *>(handle.f_handle));
  return syscalls::open_by_handle_at(mount, handle, flags);
}

absl::StatusOr<std::optional<SourceHandles>> SourceHandles::Of(
    const std::string &source) {
  ASSIGN_OR_RETURN(FileDescriptor directory,
                   syscalls::open(source, O_RDONLY | O_DIRECTORY | O_CLOEXEC));
  ASSIGN_OR_RETURN(struct statfs st, syscalls::fstatfs(directory));
  if (st.f_type != EXT4_SUPER_MAGIC) return std::nullopt;
  return SourceHandles(std::move(directory));
}

absl::StatusOr<uint32_t> SourceHandles::Generation(
    const FileDescriptor &object) {
  ASSIGN_OR_RETURN(FileHandle handle,
                   FileHandle::Of(object, "", AT_EMPTY_PATH));
  Bytes bytes = {};
  RET_CHECK_EQ(handle.type, kInodeAndGeneration);
  RET_CHECK_EQ(handle.bytes.size(), bytes.size());
  absl::c_copy(handle.bytes, bytes.begin());
  return std::bit_cast<InodeAndGeneration>(bytes).generation;
}

absl::StatusOr<FileDescriptor> SourceHandles::Open(uint64_t inode) const {
  if (inode > std::numeric_limits<uint32_t>::max()) {
    return dcfs::NotFoundErrorBuilder() << "ext4 has no inode " << inode;
  }
  // A generation of 0 is any (fs/ext4/super.c, ext4_nfs_get_inode). The kernel
  // compares the one it is told with the handle's.
  Bytes bytes = std::bit_cast<Bytes>(InodeAndGeneration{
      .inode = static_cast<uint32_t>(inode), .generation = 0});
  return FileHandle{.type = kInodeAndGeneration,
                    .bytes = {bytes.begin(), bytes.end()}}
      .Open(directory_, O_PATH);
}

}  // namespace loopback
