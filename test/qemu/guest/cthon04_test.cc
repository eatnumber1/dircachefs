// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
#include "test/qemu/guest/cthon04_test.h"

#include <optional>

#include "gtest/gtest.h"
#include "test/qemu/guest/nfs_server.h"

namespace dcfs::testonly {
namespace {

// Each target runs its lock test on the plain backing and through dcfs.
TEST_F(Cthon04Test, Tlock1PassesOnBothVariantsLocally) {
  RunCell(1, std::nullopt);
}

TEST_F(Cthon04Test, Tlock1PassesOnBothVariantsOverNfs3) {
  RunCell(1, NfsVersion::kV3);
}

TEST_F(Cthon04Test, Tlock1PassesOnBothVariantsOverNfs4) {
  RunCell(1, NfsVersion::kV4);
}

}  // namespace
}  // namespace dcfs::testonly
