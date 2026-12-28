// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
// LTP's cases of fcntl and flock locks and of leases, run on the loopback file
// system.

#include "test/qemu/guest/ltp.h"

#include <memory>
#include <string>
#include <vector>

#include "absl/status/status_matchers.h"
#include "absl/strings/str_cat.h"
#include "bedrock/testonly/assert_ok_and_assign.h"
#include "gmock/gmock.h"
#include "gtest/gtest.h"
#include "test/qemu/guest/daemon_mount.h"

namespace loopback {
namespace {

using ::absl_testing::IsOk;
using ::dcfs::DaemonMount;
using ::dcfs::LtpVerdict;
using ::testing::ElementsAre;

constexpr char kData[] = "/test/data";

TEST(LoopbackLtpTest, EveryLockCasePasses) {
  std::string source = absl::StrCat(dcfs::TestTmp(), "/source");
  std::string mount = absl::StrCat(dcfs::TestTmp(), "/mount");
  ASSERT_THAT(dcfs::Mkdir(source), IsOk());
  ASSERT_THAT(dcfs::Mkdir(mount), IsOk());
  ASSERT_OK_AND_ASSIGN(
      std::unique_ptr<DaemonMount> daemon,
      DaemonMount::Start({.program = absl::StrCat(kData, "/loopback"),
                          .argv = {"loopback", source, mount},
                          .type = "fuse.loopback",
                          .mountpoint = mount}));

  ASSERT_OK_AND_ASSIGN(std::vector<std::string> cases,
                       dcfs::LtpLockCases(kData));
  ASSERT_OK_AND_ASSIGN(auto results, dcfs::RunLtp(kData, cases, mount));
  std::vector<std::string> not_passed;
  for (const auto &[name, result] : results) {
    if (result.verdict != LtpVerdict::kPass) not_passed.push_back(name);
  }
  // fcntl18 crashes with no FUSE file system under it either
  // (third_party/ltp/README.md, "The MAP of the lock cases").
  EXPECT_THAT(not_passed, ElementsAre("fcntl18"));
  EXPECT_THAT(daemon->Unmount(), IsOk());
}

}  // namespace
}  // namespace loopback
