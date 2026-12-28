// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
// The Connectathon suite's lock test on the loopback file system: on the mount
// itself, and by an NFS client of an export of it.

#include "test/qemu/guest/cthon04_test.h"

#include <memory>
#include <optional>
#include <string>

#include "absl/base/nullability.h"
#include "absl/status/statusor.h"
#include "gtest/gtest.h"
#include "test/qemu/guest/daemon_mount.h"
#include "test/qemu/guest/nfs_server.h"

namespace loopback {
namespace {

using ::dcfs::DaemonMount;
using ::dcfs::NfsVersion;

class LoopbackCthon04Test : public dcfs::Cthon04Test {
 protected:
  absl::StatusOr<std::unique_ptr<DaemonMount> absl_nonnull> StartFileSystem(
      const std::string &source, const std::string &mount) const override {
    return DaemonMount::Start({.program = "/test/data/loopback",
                               .argv = {"loopback", source, mount},
                               .type = "fuse.loopback",
                               .mountpoint = mount});
  }
};

// A guest runs one of these, as the Debian image is set up once.
TEST_F(LoopbackCthon04Test, Tlock1PassesLocally) { RunCell(1, std::nullopt); }

TEST_F(LoopbackCthon04Test, Tlock1PassesOverNfs3) {
  RunCell(1, NfsVersion::kV3);
}

TEST_F(LoopbackCthon04Test, Tlock1PassesOverNfs4) {
  RunCell(1, NfsVersion::kV4);
}

}  // namespace
}  // namespace loopback
