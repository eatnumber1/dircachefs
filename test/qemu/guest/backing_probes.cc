// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
#include "test/qemu/guest/backing_probes.h"

#include <fcntl.h>
#include <sys/mman.h>

#include <cstddef>
#include <cstdlib>
#include <span>
#include <string>
#include <string_view>

#include "absl/cleanup/cleanup.h"
#include "absl/container/fixed_array.h"
#include "absl/status/status_macros.h"
#include "absl/status/statusor.h"
#include "absl/strings/str_cat.h"
#include "bedrock/backing_syscalls.h"
#include "bedrock/fd.h"
#include "bedrock/span_of.h"
#include "bedrock/syscalls.h"
#include "test/qemu/guest/guest.h"

namespace dcfs {

std::string Path(std::string_view dir, std::string_view name) {
  return absl::StrCat(dir, "/", name);
}

std::string YesNo(bool b) { return b ? "yes" : "no"; }

AlignedBuffer MakeAlignedBuffer(size_t size) {
  // chosen: the letters a to z, so that the pattern repeats every 26 bytes.
  constexpr size_t kLetters = 26;
  // aligned_alloc takes a size that is a multiple of its alignment: the
  // allocation is rounded up to whole pages, the buffer's `size` bytes are
  // the first of them.
  size_t allocation = (size + kPage - 1) / kPage * kPage;
  AlignedBuffer buf(static_cast<char *>(std::aligned_alloc(kPage, allocation)),
                    &std::free);
  std::span<char> bytes = SpanOf(buf.get(), size);
  for (size_t i = 0; i < size; ++i) {
    bytes[i] = static_cast<char>('a' + (i % kLetters));
  }
  return buf;
}

absl::StatusOr<size_t> ResidentPages(std::string_view path, size_t length) {
  ASSIGN_OR_RETURN(FileDescriptor fd, syscalls::open(path, O_RDONLY));
  ASSIGN_OR_RETURN(
      void *map, syscalls::mmap(nullptr, length, PROT_READ, MAP_SHARED, fd, 0));
  absl::Cleanup unmap = [&] { syscalls::munmap(map, length).IgnoreError(); };
  absl::FixedArray<unsigned char> vec(length / kPage);
  RETURN_IF_ERROR(syscalls::mincore(map, length, vec.data()));
  size_t resident = 0;
  for (unsigned char page : vec) resident += page & 1;
  return resident;
}

absl::StatusOr<std::string> Overlay(std::string_view root,
                                    std::string_view name,
                                    std::string_view lower) {
  std::string upper = absl::StrCat(root, "/", name, "_upper");
  std::string work = absl::StrCat(root, "/", name, "_work");
  std::string merged = absl::StrCat(root, "/", name);
  RETURN_IF_ERROR(Mkdir(upper));
  RETURN_IF_ERROR(Mkdir(work));
  RETURN_IF_ERROR(Mkdir(merged));
  std::string options =
      absl::StrCat("lowerdir=", lower, ",upperdir=", upper, ",workdir=", work,
                   ",index=on,nfs_export=on");
  RETURN_IF_ERROR(
      BackingMount("overlay", merged, "overlay", 0, options.c_str()));
  return merged;
}

}  // namespace dcfs
