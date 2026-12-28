// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
#ifndef TEST_QEMU_GUEST_DCFS_CTHON04_H_
#define TEST_QEMU_GUEST_DCFS_CTHON04_H_

// The fixture of the Connectathon lock tests, and of the tests that share its
// NFS setup, with dcfs as the file system under test.

#include <memory>
#include <string>

#include "absl/base/nullability.h"
#include "absl/status/statusor.h"
#include "test/qemu/guest/cthon04_test.h"  // IWYU pragma: export
#include "test/qemu/guest/dcfs_mount.h"    // IWYU pragma: export

namespace dcfs {

class DcfsCthon04Test : public Cthon04Test {
 protected:
  absl::StatusOr<std::unique_ptr<DaemonMount> absl_nonnull> StartFileSystem(
      const std::string &source, const std::string &mount) const override;
};

}  // namespace dcfs

#endif  // TEST_QEMU_GUEST_DCFS_CTHON04_H_
