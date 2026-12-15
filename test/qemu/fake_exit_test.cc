// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
// The exit statuses of the fakes that stand in for timeout(1) and qemu in the
// tests of scripts/run-qemu.sh: a fake that cannot do what it was asked says
// so by a status of 1, and does not pass for one that did. Environment, from
// BUILD.bazel: FAKE_TIMEOUT, FAKE_QEMU.
#include <sys/wait.h>

#include <string>
#include <string_view>
#include <utility>
#include <vector>

#include "absl/status/status_matchers.h"
#include "absl/status/statusor.h"
#include "absl/strings/str_cat.h"
#include "dcfs/testonly/files.h"
#include "gmock/gmock.h"
#include "gtest/gtest.h"
#include "test/qemu/spawn.h"
#include "test/qemu/test_environment_value.h"

namespace dcfs::testonly {
namespace {

// The exit status of `argv` run with exactly `environment`, or -1.
int ExitStatus(
    const std::vector<std::string> &argv,
    const std::vector<std::pair<std::string, std::string>> &environment) {
  absl::StatusOr<SpawnResult> result = Spawn(argv[0], argv,
                                             {.capture = SpawnCapture::kNothing,
                                              .environment = environment,
                                              .replace_environment = true});
  if (!result.ok()) {
    ADD_FAILURE() << result.status();
    return -1;
  }
  return WIFEXITED(result->wait_status) ? WEXITSTATUS(result->wait_status) : -1;
}

// The path of a fake, relative to the test's working directory.
std::string Fake(std::string_view variable) {
  return TestEnvironmentValue(variable);
}

// A serial log `name` in the test's temporary directory that reports a pass.
std::string PassingSerial(std::string_view name) {
  std::string serial =
      absl::StrCat(TestEnvironmentValue("TEST_TMPDIR"), "/", name);
  EXPECT_THAT(WriteStringToFile(serial, "ALL-TESTS-PASSED\n"),
              absl_testing::IsOk());
  return serial;
}

TEST(FakeTimeoutTest, ExitsWithTheStatusItIsGiven) {
  EXPECT_EQ(ExitStatus({Fake("FAKE_TIMEOUT")}, {{"FAKE_TIMEOUT_STATUS", "7"}}),
            7);
}

TEST(FakeTimeoutTest, AStatusThatIsNotANumberIsAnError) {
  EXPECT_EQ(ExitStatus({Fake("FAKE_TIMEOUT")}, {{"FAKE_TIMEOUT_STATUS", "x"}}),
            1);
}

// A run of the fake qemu whose standard output is /dev/full, which refuses
// every byte written to it.
int QemuToDevFull(
    const std::vector<std::pair<std::string, std::string>> &environment) {
  return ExitStatus(
      {"/bin/sh", "-c", "exec \"$0\" >/dev/full", Fake("FAKE_QEMU")},
      environment);
}

TEST(FakeQemuTest, ItsSerialLogThatCannotBeWrittenIsAnError) {
  std::string serial = PassingSerial("serial");
  EXPECT_EQ(QemuToDevFull({{"FAKE_QEMU_SERIAL", serial}}), 1);
}

TEST(FakeQemuTest, ItsArgumentsThatCannotBeWrittenAreAnError) {
  std::string serial = PassingSerial("serial2");
  EXPECT_EQ(ExitStatus({Fake("FAKE_QEMU"), "-m", "256"},
                       {{"FAKE_QEMU_SERIAL", serial},
                        {"FAKE_QEMU_ARGS", "/dev/full"}}),
            1);
}

}  // namespace
}  // namespace dcfs::testonly
