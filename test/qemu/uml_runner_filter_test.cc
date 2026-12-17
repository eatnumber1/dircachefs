// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
// uml_runner under `bazel test --test_filter` (F1560): TESTBRIDGE_TEST_ONLY
// reaches the guest's kernel command line as GTEST_FILTER=..., a script guest
// refuses it, and a filter the line cannot carry is refused. The kernel is the
// fake qemu (fake_qemu.cc), which records its arguments; the guest does not
// boot. Environment, from BUILD.bazel: UML_RUNNER, FAKE_QEMU.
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

namespace dcfs {
namespace {

class UmlRunnerFilterTest : public testing::Test {
 protected:
  void SetUp() override {
    absl::StatusOr<std::string> work =
        MakeTempDirectory(TestEnvironmentValue("TEST_TMPDIR"), "filter");
    ASSERT_TRUE(work.ok()) << work.status();
    work_ = *work;
    for (std::string_view file : {"initramfs", "init", "wrapper", "needs",
                                  "provides", "mke2fs.conf", "serial"}) {
      ASSERT_TRUE(WriteStringToFile(Path(file), "").ok()) << file;
    }
  }

  void TearDown() override { RemoveAll(work_); }

  struct Outcome {
    int exit_code = -1;
    std::string output;
  };

  // `path` from the test's working directory, as Bazel's runfiles name it.
  static std::string Absolute(const std::string &path) {
    if (path.starts_with('/')) return path;
    absl::StatusOr<std::string> here = syscalls::getcwd();
    EXPECT_TRUE(here.ok()) << here.status();
    return absl::StrCat(here.ok() ? *here : ".", "/", path);
  }

  // Runs uml_runner on a unit guest, or on the script `script`, with
  // TESTBRIDGE_TEST_ONLY=`filter` when it is not empty.
  Outcome Run(std::string_view filter, std::string_view script = "") {
    std::string fake = Absolute(TestEnvironmentValue("FAKE_QEMU"));
    std::string runner = Absolute(TestEnvironmentValue("UML_RUNNER"));
    std::vector<std::string> argv = {runner,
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
                                     Path("provides")};
    if (!script.empty()) {
      argv.insert(argv.end(), {"--e2e", std::string(script)});
    }
    argv.insert(argv.end(), {fake, Path("initramfs")});
    std::vector<std::pair<std::string, std::string>> environment = {
        {"TEST_TMPDIR", work_},
        {"FAKE_QEMU_SERIAL", Path("serial")},
        {"FAKE_QEMU_ARGS", Path("qemu_args")}};
    if (!filter.empty()) {
      environment.emplace_back("TESTBRIDGE_TEST_ONLY", std::string(filter));
    }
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

  // The arguments the fake kernel got, one to a line; "" if it never ran.
  std::string KernelArguments() const {
    absl::StatusOr<std::string> arguments = ReadFileToString(Path("qemu_args"));
    return arguments.ok() ? *arguments : "";
  }

  std::string work_;
};

TEST_F(UmlRunnerFilterTest, ATestFilterIsOnTheGuestsKernelLine) {
  Outcome outcome = Run("A.B:C.*-C.D");
  EXPECT_TRUE(
      absl::StrContains(KernelArguments(), "\nGTEST_FILTER=A.B:C.*-C.D\n"))
      << outcome.output << KernelArguments();
}

TEST_F(UmlRunnerFilterTest, NoTestFilterLeavesTheKernelLineAlone) {
  Outcome outcome = Run("");
  EXPECT_TRUE(absl::StrContains(KernelArguments(), "dcfs_accel=uml"))
      << outcome.output;
  EXPECT_FALSE(absl::StrContains(KernelArguments(), "GTEST_FILTER"));
}

TEST_F(UmlRunnerFilterTest, ATestFilterOnAScriptGuestIsRefused) {
  Outcome outcome = Run("A.B", "x.sh");
  EXPECT_EQ(outcome.exit_code, 2) << outcome.output;
  EXPECT_TRUE(absl::StrContains(outcome.output, "script")) << outcome.output;
  EXPECT_EQ(KernelArguments(), "") << "the kernel was started";
}

TEST_F(UmlRunnerFilterTest, ATestFilterTheKernelLineCannotCarryIsRefused) {
  Outcome outcome = Run("A.B C.D");
  EXPECT_EQ(outcome.exit_code, 2) << outcome.output;
  EXPECT_TRUE(absl::StrContains(outcome.output, "--test_filter"))
      << outcome.output;
  EXPECT_EQ(KernelArguments(), "") << "the kernel was started";
}

}  // namespace
}  // namespace dcfs
