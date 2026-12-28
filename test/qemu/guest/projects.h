// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
// The project (quota) of a file or a directory, on the server's file system
// itself: an NFS client has none.
#ifndef DCFS_TEST_QEMU_GUEST_PROJECTS_H_
#define DCFS_TEST_QEMU_GUEST_PROJECTS_H_

#include <cstdint>
#include <string>

#include "absl/status/status.h"
#include "absl/status/statusor.h"

namespace dcfs {

// Whether what is made in a directory gets its project.
enum class Inherited : bool { kNo, kYes };

absl::Status SetProject(const std::string &directory, uint32_t project,
                        Inherited inherited = Inherited::kYes);

absl::StatusOr<uint32_t> ProjectOf(const std::string &path);

}  // namespace dcfs

#endif  // DCFS_TEST_QEMU_GUEST_PROJECTS_H_
