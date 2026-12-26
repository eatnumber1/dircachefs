// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
// guest/lib.sh's no_out_of_band, under the guest's busybox: it fails a check
// whose dcfs warned of a change that dcfs did not make itself.
// Environment, from BUILD.bazel: BUSYBOX, LIB_SH.
#include <memory>
#include <string>
#include <string_view>
#include <utility>

#include "absl/base/nullability.h"
#include "absl/status/status_matchers.h"
#include "absl/status/statusor.h"
#include "bedrock/testonly/assert_ok_and_assign.h"
#include "gmock/gmock.h"
#include "gtest/gtest.h"
#include "test/qemu/busybox_shell.h"
#include "test/qemu/test_environment_value.h"

namespace dcfs {
namespace {

using ::testing::EndsWith;
using ::testing::HasSubstr;

class NoOutOfBandTest : public testing::Test {
 protected:
  void SetUp() override {
    ASSERT_OK_AND_ASSIGN(
        BusyboxShell shell,
        BusyboxShell::Create({"awk", "basename", "cat", "cut", "dirname",
                              "grep", "head", "sed", "sh", "sort", "tr", "uniq",
                              "wc"}));
    shell_ = std::make_unique<BusyboxShell>(std::move(shell));
  }

  // What `no_out_of_band some-check` prints of the file `log`, then
  // "rc=<status>".
  std::string Run(std::string_view log) {
    absl::StatusOr<std::string> out = shell_->RunFunction(
        TestEnvironmentValue("LIB_SH"), {}, "no_out_of_band",
        {"some-check", shell_->Path(log)});
    EXPECT_THAT(out, absl_testing::IsOk());
    return out.ok() ? *out : "";
  }

  std::unique_ptr<BusyboxShell> absl_nullable shell_;
};

TEST_F(NoOutOfBandTest, ALogWithoutOutOfBandWarningsPasses) {
  ASSERT_THAT(shell_->WriteFile("clean.log", "W1017 main.cc:351] a warning\n"),
              absl_testing::IsOk());
  EXPECT_THAT(Run("clean.log"), EndsWith("TEST some-check PASS\nrc=0\n"));
}

TEST_F(NoOutOfBandTest, ALogWithAnOutOfBandWarningFailsTheCheck) {
  ASSERT_THAT(
      shell_->WriteFile("oob.log",
                        "W1017 main.cc:351] a warning\n"
                        "W1017 backing.cc:9] out-of-band change of x\n"),
      absl_testing::IsOk());
  std::string got = Run("oob.log");
  EXPECT_THAT(got, HasSubstr("out-of-band warning count: 1"));
  EXPECT_THAT(got, HasSubstr("TEST some-check FAIL ("));
  EXPECT_THAT(got, EndsWith("\nrc=0\n"));
}

TEST_F(NoOutOfBandTest, ALogThatDoesNotExistFailsTheCheck) {
  std::string got = Run("missing.log");
  EXPECT_THAT(got, HasSubstr("TEST some-check FAIL (no readable stderr log "));
  EXPECT_THAT(got, EndsWith("\nrc=0\n"));
}

}  // namespace
}  // namespace dcfs
