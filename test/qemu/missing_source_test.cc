// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
// A guest script that sources a library its archive lacks stops, loudly. The
// closure of a test's scripts is built, so a missing one is a bug of the
// build (//tools:guest_script_closure_test names it); this pins what the
// guest does if one is missing all the same: guest/init runs the script with
// the guest's own shell, busybox ash, which ends a script at a `.` of a file
// that is not there, with status 2 and the file's name, and init turns a
// nonzero status into TEST-FAILED. Environment, from BUILD.bazel: BUSYBOX.

#include <filesystem>
#include <fstream>
#include <optional>
#include <string>
#include <string_view>
#include <vector>

#include "absl/status/statusor.h"
#include "absl/strings/match.h"
#include "gtest/gtest.h"
#include "test/qemu/environment.h"
#include "test/qemu/environment_of_this_process.h"
#include "test/qemu/spawn.h"

namespace {

namespace fs = std::filesystem;

struct Ran {
  int status;
  std::string output;
};

// What the test's own environment holds for `name` (BUILD.bazel's env).
std::string Variable(std::string_view name) {
  absl::StatusOr<dcfs::testonly::Environment> environment =
      dcfs::testonly::EnvironmentOfThisProcess();
  EXPECT_TRUE(environment.ok()) << environment.status();
  if (!environment.ok()) return "";
  std::optional<std::string> value = environment->Get(name);
  EXPECT_TRUE(value.has_value()) << name << " is not in the environment";
  return value.value_or("");
}

// Runs /tests/cancel.sh as init does, `sh <script>`, in a directory where
// lib.sh is there or not.
Ran RunScript(bool lib_there) {
  fs::path dir = fs::path(Variable("TEST_TMPDIR")) / "tests";
  fs::remove_all(dir);
  fs::create_directories(dir);
  std::ofstream(dir / "cancel.sh")
      << ". \"$(dirname \"$0\")/lib.sh\"\necho SCRIPT-WENT-ON\n";
  if (lib_there) std::ofstream(dir / "lib.sh") << "echo LIB-SOURCED\n";
  std::string busybox = fs::absolute(Variable("BUSYBOX")).string();
  std::vector<std::string> argv = {busybox, "sh", (dir / "cancel.sh").string()};
  absl::StatusOr<dcfs::testonly::SpawnResult> result =
      dcfs::testonly::Spawn(busybox, argv);
  Ran ran{.status = -1, .output = ""};
  EXPECT_TRUE(result.ok()) << result.status();
  if (!result.ok()) return ran;
  ran.status = result->wait_status;
  ran.output = result->output;
  return ran;
}

TEST(MissingSource, TheScriptEndsAtTheDotWithTheFilesName) {
  Ran ran = RunScript(false);
  EXPECT_NE(ran.status, 0) << ran.output;
  EXPECT_TRUE(absl::StrContains(ran.output, "can't open")) << ran.output;
  EXPECT_TRUE(absl::StrContains(ran.output, "lib.sh")) << ran.output;
  EXPECT_FALSE(absl::StrContains(ran.output, "SCRIPT-WENT-ON")) << ran.output;
}

TEST(MissingSource, TheControlWithTheLibraryThereRunsOn) {
  Ran ran = RunScript(true);
  EXPECT_EQ(ran.status, 0) << ran.output;
  EXPECT_TRUE(absl::StrContains(ran.output, "LIB-SOURCED")) << ran.output;
  EXPECT_TRUE(absl::StrContains(ran.output, "SCRIPT-WENT-ON")) << ran.output;
}

}  // namespace
