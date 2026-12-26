// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
// The classes that take the place of the pinned TLC's do what theirs did not
// (README.md, ":tlc_patches").
#include <string>
#include <string_view>
#include <vector>

#include "absl/strings/match.h"
#include "absl/strings/str_cat.h"
#include "absl/strings/str_split.h"
#include "bedrock/testonly/assert_ok_and_assign.h"
#include "gtest/gtest.h"
#include "tools/script_test.h"

namespace dcfs {
namespace {

// The java of the pinned JDK, of whose files JDK_FILES has the paths.
std::string Java() {
  std::string files = ScriptEnv("JDK_FILES");
  for (std::string_view file : absl::StrSplit(files, ' ')) {
    if (absl::EndsWith(file, "/bin/java")) return std::string(file);
  }
  return "";
}

// Object.wait may return with nobody having called notify, and so with nothing
// to write. The writer of TLC 1.7.4 then ends, and the next worker to need the
// queue's file waits for it for ever.
TEST(TlcPatchesTest, AStrayWakeDoesNotEndTheWriterOfTheQueue) {
  std::string class_path =
      absl::StrCat(ScriptPathFromEnv("PATCHES"), ":", ScriptPathFromEnv("TLC"),
                   ":", ScriptPathFromEnv("STRAY_WAKE"));
  ASSERT_OK_AND_ASSIGN(ScriptOutcome run,
                       RunScript(Java(), {"-cp", class_path, "StrayWake"}));
  EXPECT_EQ(run.exit_code, 0);
  EXPECT_EQ(run.output, "the writer waits\n");
}

}  // namespace
}  // namespace dcfs
