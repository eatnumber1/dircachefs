// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
// The C++ tests' NFS backing: in a guest booted with dcfs_backing=nfs42 this
// global environment, linked into the test (qemu_cc_test's "nfs" disk), has
// the guest's knfsd export the test's disk (which guest/init mounted at
// TEST_TMPDIR), mounts the export over loopback and makes that mount the
// test's TEST_TMPDIR, so that TestTmp() and everything under it is NFS.
// Nothing else is done in a guest without it.
// include-cleaner looks for setenv in <stdlib.h>, not <cstdlib>.
// NOLINTNEXTLINE(modernize-deprecated-headers): the function's header
#include <stdlib.h>

#include <string>

#include "absl/status/status_matchers.h"
#include "absl/status/statusor.h"
#include "gmock/gmock.h"
#include "gtest/gtest.h"
#include "test/qemu/guest/guest.h"
#include "test/qemu/guest/nfs_backing.h"

namespace dcfs {
namespace {

constexpr char kNfsTmp[] = "/tmp/nfs_backing_tmp";

class NfsBackingEnvironment : public ::testing::Environment {
 public:
  void SetUp() override {
    absl::StatusOr<std::string> mode = BackingMode();
    ASSERT_THAT(mode, absl_testing::IsOk());
    if (*mode != "nfs42") return;
    ASSERT_THAT(EnsureDebian(), absl_testing::IsOk());
    absl::StatusOr<std::string> manage_gids = CmdlineValue("nfs_manage_gids");
    ASSERT_THAT(manage_gids, absl_testing::IsOk());
    ASSERT_THAT(MountNfsBacking({.device = "",
                                 .directory = TestTmp(),
                                 .manage_gids = *manage_gids == "1"},
                                kNfsTmp),
                absl_testing::IsOk());
    // The server's own directory: where a test makes what the mount cannot
    // (an access list), before the client has seen it.
    SetBackingServerDir(TestTmp());
    // NOLINTNEXTLINE(concurrency-mt-unsafe): SetUp runs before any test thread
    ASSERT_EQ(::setenv("TEST_TMPDIR", kNfsTmp, 1), 0);
    active_ = true;
  }

  void TearDown() override {
    if (active_) EXPECT_THAT(StopNfsBacking(false), absl_testing::IsOk());
  }

 private:
  bool active_ = false;
};

// gtest owns the environment from here.
#pragma clang diagnostic push
#pragma clang diagnostic ignored "-Wglobal-constructors"
[[maybe_unused]] ::testing::Environment *const kRegistered =
    ::testing::AddGlobalTestEnvironment(new NfsBackingEnvironment);
#pragma clang diagnostic pop

}  // namespace
}  // namespace dcfs
