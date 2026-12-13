// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
// A guest script that sources a library its archive lacks stops, loudly. The
// closure of a test's scripts is built, so a missing one is a bug of the
// build (//tools:guest_script_closure_test names it); this pins what the
// guest does if one is missing all the same: guest/init runs the script with
// the guest's own shell, busybox ash, which ends a script at a `.` of a file
// that is not there, with status 2 and the file's name, and init turns a
// nonzero status into TEST-FAILED. Environment, from BUILD.bazel: BUSYBOX.
#include <cstdio>
#include <cstdlib>
#include <filesystem>
#include <fstream>
#include <string>

#include "absl/strings/match.h"
#include "absl/strings/str_cat.h"
#include "gtest/gtest.h"

namespace {

namespace fs = std::filesystem;

struct Ran {
  int status;
  std::string output;
};

// Runs /tests/cancel.sh as init does, `sh <script>`, in a directory where
// lib.sh is there or not.
Ran RunScript(bool lib_there) {
  const fs::path dir = fs::path(std::getenv("TEST_TMPDIR")) / "tests";
  fs::remove_all(dir);
  fs::create_directories(dir);
  std::ofstream(dir / "cancel.sh")
      << ". \"$(dirname \"$0\")/lib.sh\"\necho SCRIPT-WENT-ON\n";
  if (lib_there) std::ofstream(dir / "lib.sh") << "echo LIB-SOURCED\n";
  const std::string command =
      absl::StrCat(fs::absolute(std::getenv("BUSYBOX")).string(), " sh ",
                   (dir / "cancel.sh").string(), " 2>&1");
  FILE *pipe = popen(command.c_str(), "r");
  Ran ran{-1, ""};
  if (pipe == nullptr) return ran;
  char buffer[512];
  while (size_t got = fread(buffer, 1, sizeof buffer, pipe)) {
    ran.output.append(buffer, got);
  }
  ran.status = pclose(pipe);
  return ran;
}

TEST(MissingSource, TheScriptEndsAtTheDotWithTheFilesName) {
  const Ran ran = RunScript(false);
  EXPECT_NE(ran.status, 0) << ran.output;
  EXPECT_TRUE(absl::StrContains(ran.output, "can't open")) << ran.output;
  EXPECT_TRUE(absl::StrContains(ran.output, "lib.sh")) << ran.output;
  EXPECT_FALSE(absl::StrContains(ran.output, "SCRIPT-WENT-ON")) << ran.output;
}

TEST(MissingSource, TheControlWithTheLibraryThereRunsOn) {
  const Ran ran = RunScript(true);
  EXPECT_EQ(ran.status, 0) << ran.output;
  EXPECT_TRUE(absl::StrContains(ran.output, "LIB-SOURCED")) << ran.output;
  EXPECT_TRUE(absl::StrContains(ran.output, "SCRIPT-WENT-ON")) << ran.output;
}

}  // namespace
