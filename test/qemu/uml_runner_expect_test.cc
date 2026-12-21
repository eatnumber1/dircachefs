// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
// uml_runner --expect FILE --build NAME: once the boots agree, boot 1's
// TT-LOG lines and request totals are compared with the file's rows of the
// build. The kernel is the fake qemu (fake_qemu.cc), whose console is canned
// (with TT-LOG lines), and the host is fake_uml_host, which prints a canned
// request log. Environment, from BUILD.bazel: UML_RUNNER, FAKE_QEMU,
// FAKE_UML_HOST.
#include <sys/wait.h>

#include <string>
#include <string_view>
#include <utility>
#include <vector>

#include "absl/status/statusor.h"
#include "absl/strings/match.h"
#include "absl/strings/str_cat.h"
#include "dcfs/syscalls.h"
#include "dcfs/testonly/files.h"
#include "gtest/gtest.h"
#include "test/qemu/spawn.h"
#include "test/qemu/test_environment_value.h"
#include "test/qemu/uml_boot_marker.h"

namespace dcfs {
namespace {

constexpr std::string_view kMem =
    "MEM total=268435456 min_avail=200000000 peak_used=50000000 "
    "peak_shmem=1000000\n";

constexpr std::string_view kCost =
    "COST-DAEMON daemon_backing_calls=7 daemon_steps=7 "
    "daemon_transactions=56\n";

// The rows of the daemon's counts, which the plain build holds exactly.
constexpr std::string_view kCostRows =
    "cost | daemon | steps | 7\n"
    "cost | daemon | transactions | 56\n"
    "cost | daemon | backing_calls | 7\n";

class UmlRunnerExpectTest : public testing::Test {
 protected:
  void SetUp() override {
    absl::StatusOr<std::string> work =
        MakeTempDirectory(TestEnvironmentValue("TEST_TMPDIR"), "expect.");
    ASSERT_TRUE(work.ok()) << work.status();
    work_ = *work;
    for (std::string_view file :
         {"initramfs", "init", "wrapper", "needs", "provides", "mke2fs.conf"}) {
      ASSERT_TRUE(WriteStringToFile(Path(file), "").ok()) << file;
    }
    ASSERT_TRUE(
        WriteStringToFile(Path("serial"),
                          absl::StrCat(kUmlBootMarker, "\nTEST first PASS\n",
                                       "TT-LOG t create 20 ms\n", kCost, kMem,
                                       "DCFS-TEST-EXIT=0\n"))
            .ok());
    // What the host logs of each boot (boot 1's number, which the runner
    // strips).
    ASSERT_TRUE(
        WriteStringToFile(Path("requests"),
                          "TT-REQ boot=1 index=0 disk=0 kind=read k=0 "
                          "sector=0 bytes=4096 submit_ns=1 complete_ns=2\n")
            .ok());
  }

  void TearDown() override { RemoveAll(work_); }

  struct Outcome {
    int exit_code = -1;
    std::string output;
  };

  static std::string Absolute(const std::string &path) {
    if (path.starts_with('/')) return path;
    absl::StatusOr<std::string> here = syscalls::getcwd();
    EXPECT_TRUE(here.ok()) << here.status();
    return absl::StrCat(here.ok() ? *here : ".", "/", path);
  }

  // Runs uml_runner on a two-boot ext guest with the request log, with
  // --expect `expect` (a path) and --build `build`.
  Outcome Run(const std::string &expect, const std::string &build = "plain") {
    std::string fake = Absolute(TestEnvironmentValue("FAKE_QEMU"));
    std::string runner = Absolute(TestEnvironmentValue("UML_RUNNER"));
    std::vector<std::string> argv = {
        runner,
        "--mke2fs",
        fake,
        "--mke2fs-conf",
        Path("mke2fs.conf"),
        "--mkfs-xfs",
        fake,
        "--mkfs-btrfs",
        fake,
        "--guest-init",
        Path("init"),
        "--guest-wrapper",
        Path("wrapper"),
        "--label",
        "//x:y",
        "--needs",
        Path("needs"),
        "--provides",
        Path("provides"),
        "--provides-ext",
        Path("provides"),
        "--time-travel=ext",
        "--time-travel-host",
        Absolute(TestEnvironmentValue("FAKE_UML_HOST")),
        "--time-travel-request-log",
        "1",
        "--boots",
        "2",
        "--expect",
        expect,
        "--build",
        build,
        fake,
        Path("initramfs")};
    std::vector<std::pair<std::string, std::string>> environment = {
        {"TEST_TMPDIR", work_},
        {"TEST_TARGET", "//t:a b_uml"},
        {"FAKE_QEMU_SERIAL", Path("serial")},
        {"FAKE_UML_HOST_ARGS", Path("host_args")},
        {"FAKE_UML_HOST_REQUESTS", Path("requests")},
        {"FAKE_QEMU_ARGS", Path("qemu_args")}};
    absl::StatusOr<SpawnResult> result =
        Spawn(runner, argv, {.environment = environment});
    if (!result.ok()) {
      ADD_FAILURE() << result.status();
      return {};
    }
    return {.exit_code = WIFEXITED(result->wait_status)
                             ? WEXITSTATUS(result->wait_status)
                             : -1,
            .output = result->output};
  }

  std::string Path(std::string_view name) const {
    return absl::StrCat(work_, "/", name);
  }

  std::string work_;
};

TEST_F(UmlRunnerExpectTest, BootsThatAreTheFilesRowsPass) {
  ASSERT_TRUE(WriteStringToFile(
                  Path("e"), absl::StrCat("plain | create | ms | 20\n"
                                          "plain | disk0-read | requests | 1\n"
                                          "plain | disk0-read | bytes | 4096\n"
                                          "max | disk0-read | requests | 1\n",
                                          kCostRows))
                  .ok());
  Outcome outcome = Run(Path("e"));
  EXPECT_EQ(outcome.exit_code, 0) << outcome.output;
  EXPECT_TRUE(absl::StrContains(outcome.output, "== RESULT: PASS =="))
      << outcome.output;
}

TEST_F(UmlRunnerExpectTest, AMismatchFailsWithTheLinesToPaste) {
  ASSERT_TRUE(WriteStringToFile(
                  Path("e"), absl::StrCat("plain | create | ms | 19\n"
                                          "plain | disk0-read | requests | 1\n"
                                          "plain | disk0-read | bytes | 4096\n",
                                          kCostRows))
                  .ok());
  Outcome outcome = Run(Path("e"));
  EXPECT_EQ(outcome.exit_code, 1) << outcome.output;
  EXPECT_TRUE(absl::StrContains(outcome.output, "== RESULT: FAIL ("))
      << outcome.output;
  EXPECT_TRUE(absl::StrContains(
      outcome.output, "\n-plain | create | ms | 19\n+plain | create | ms | 20"))
      << outcome.output;
}

// A build other than plain holds no rows (russ, 2026-12-20): the disk rows,
// the bounds and the daemon's counts of the file may all differ.
TEST_F(UmlRunnerExpectTest, ANonPlainBuildPassesWhateverTheRows) {
  ASSERT_TRUE(WriteStringToFile(
                  Path("e"), absl::StrCat("plain | create | ms | 19\n"
                                          "plain | disk0-read | requests | 9\n"
                                          "max | disk0-read | requests | 1\n",
                                          kCostRows))
                  .ok());
  for (std::string_view build : {"asan", "ubsan", "coverage"}) {
    Outcome outcome = Run(Path("e"), std::string(build));
    EXPECT_EQ(outcome.exit_code, 0) << build << outcome.output;
    EXPECT_TRUE(absl::StrContains(outcome.output, "== RESULT: PASS =="))
        << build << outcome.output;
  }
}

TEST_F(UmlRunnerExpectTest, AnUnlistedConfigurationFails) {
  ASSERT_TRUE(WriteStringToFile(Path("e"), kCostRows).ok());
  Outcome outcome = Run(Path("e"), "unlisted");
  EXPECT_EQ(outcome.exit_code, 1) << outcome.output;
  EXPECT_TRUE(
      absl::StrContains(outcome.output, "has no rows for build unlisted"))
      << outcome.output;
}

TEST_F(UmlRunnerExpectTest, APlainBuildFailsWhenTheDaemonsCountsDiffer) {
  ASSERT_TRUE(WriteStringToFile(Path("e"),
                                "plain | create | ms | 20\n"
                                "plain | disk0-read | requests | 1\n"
                                "plain | disk0-read | bytes | 4096\n"
                                "cost | daemon | steps | 8\n"
                                "cost | daemon | transactions | 56\n"
                                "cost | daemon | backing_calls | 7\n")
                  .ok());
  Outcome outcome = Run(Path("e"), "plain");
  EXPECT_EQ(outcome.exit_code, 1) << outcome.output;
  EXPECT_TRUE(absl::StrContains(
      outcome.output,
      "\n-cost | daemon | steps | 8\n+cost | daemon | steps | 7"))
      << outcome.output;
}

// A guest that hung never prints the COST-DAEMON line: the check fails.
TEST_F(UmlRunnerExpectTest, AMissingDaemonLineFailsInPlain) {
  ASSERT_TRUE(
      WriteStringToFile(
          Path("serial"),
          absl::StrCat(kUmlBootMarker, "\nTEST first PASS\n",
                       "TT-LOG t create 20 ms\n", kMem, "DCFS-TEST-EXIT=0\n"))
          .ok());
  ASSERT_TRUE(WriteStringToFile(
                  Path("e"), absl::StrCat("plain | create | ms | 20\n"
                                          "plain | disk0-read | requests | 1\n"
                                          "plain | disk0-read | bytes | 4096\n",
                                          kCostRows))
                  .ok());
  Outcome outcome = Run(Path("e"), "plain");
  EXPECT_EQ(outcome.exit_code, 1) << outcome.output;
  EXPECT_TRUE(absl::StrContains(outcome.output, "\n-cost | daemon | steps | 7"))
      << outcome.output;
}

TEST_F(UmlRunnerExpectTest, ABackingCountAboveItsBoundFails) {
  ASSERT_TRUE(WriteStringToFile(
                  Path("e"), absl::StrCat("plain | create | ms | 20\n"
                                          "plain | disk0-read | requests | 1\n"
                                          "plain | disk0-read | bytes | 4096\n"
                                          "max | disk0-read | requests | 0\n",
                                          kCostRows))
                  .ok());
  Outcome outcome = Run(Path("e"), "plain");
  EXPECT_EQ(outcome.exit_code, 1) << outcome.output;
  EXPECT_TRUE(absl::StrContains(outcome.output,
                                "\n-max | disk0-read | requests | 0\n"
                                "+max | disk0-read | requests | 1"))
      << outcome.output;
}

TEST_F(UmlRunnerExpectTest, AFileThatCannotBeReadFailsTheRun) {
  Outcome outcome = Run(Path("no-such-file"));
  EXPECT_NE(outcome.exit_code, 0) << outcome.output;
  EXPECT_TRUE(absl::StrContains(outcome.output, "cannot read"))
      << outcome.output;
  EXPECT_FALSE(absl::StrContains(outcome.output, "== RESULT: PASS =="))
      << outcome.output;
}

}  // namespace
}  // namespace dcfs
