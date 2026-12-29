// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
#include "test/qemu/guest/backing_probes.h"

#include <fcntl.h>
#include <sys/mman.h>

#include <cstddef>
#include <string>
#include <string_view>

#include "absl/container/fixed_array.h"
#include "absl/status/status.h"
#include "absl/status/status_macros.h"
#include "absl/status/statusor.h"
#include "absl/strings/str_cat.h"
#include "bedrock/backing_syscalls.h"
#include "bedrock/fd.h"
#include "bedrock/syscalls.h"
#include "test/qemu/guest/guest.h"

namespace dcfs {

std::string Path(std::string_view dir, std::string_view name) {
  return absl::StrCat(dir, "/", name);
}

std::string_view YesNo(bool b) { return b ? "yes" : "no"; }

absl::StatusOr<size_t> ResidentPages(std::string_view path, size_t length) {
  ASSIGN_OR_RETURN(FileDescriptor fd, syscalls::open(path, O_RDONLY));
  ASSIGN_OR_RETURN(
      void *map, syscalls::mmap(nullptr, length, PROT_READ, MAP_SHARED, fd, 0));
  absl::FixedArray<unsigned char> vec(length / kPage);
  absl::Status probed = syscalls::mincore(map, length, vec.data());
  absl::Status unmapped = syscalls::munmap(map, length);
  if (!probed.ok()) {
    if (!unmapped.ok()) {
      RETURN_IF_ERROR(probed) << " (and munmap: " << unmapped << ")";
    }
    return probed;
  }
  RETURN_IF_ERROR(unmapped);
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
