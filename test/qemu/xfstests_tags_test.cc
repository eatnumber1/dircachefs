// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
// Self-check of the xfstests tag: the CI test driver leaves out of
// the full, asan and ubsan shards every test tagged `xfstests`, so a target
// that runs xfstests and lacks the tag would run in those jobs too (and
// twice as much CI as intended). The tags come from the xfstests_test macro
// (xfstests.bzl); this checks that BUILD.bazel starts no xfstests guest script
// any other way (a qemu_test, or a macro of its own), and that the macro is
// used for the shards at all. Environment, from BUILD.bazel: BUILD_FILE.
#include <cstddef>
#include <fstream>
#include <iterator>
#include <regex>
#include <string>
#include <string_view>
#include <vector>

#include "absl/strings/match.h"
#include "absl/strings/str_cat.h"
#include "absl/strings/str_join.h"
#include "absl/strings/str_split.h"
#include "dcfs/testonly/assert_ok_and_assign.h"
#include "gmock/gmock.h"
#include "gtest/gtest.h"
#include "test/qemu/environment.h"
#include "test/qemu/environment_of_this_process.h"

namespace dcfs {
namespace {

// chosen: the shards, the slow shards, the native shards and the dev target
// (the message of the check names them); a count below it means the macro
// stopped being used for some of them.
constexpr size_t kMinimumMacroCalls = 4;

struct Scan {
  std::vector<std::string> bypasses;  // "<line>: <text> (in <call>)"
  size_t macro_calls = 0;
};

// Walks BUILD.bazel's lines keeping the rule or macro call each guest_script
// line belongs to: the last line that starts a call at column 0 or in a list
// comprehension ("[name(").
Scan ScanBuildFile(const std::string &contents) {
  static const std::regex kCallStart(R"(^\[?[a-z_]+\()");
  static const std::regex kXfstestsScript(
      R"re(guest_script *= *"guest/xfstests)re");
  Scan scan;
  std::string call;
  size_t line_number = 0;
  for (std::string_view text : absl::StrSplit(contents, '\n')) {
    std::string line(text);
    ++line_number;
    if (std::regex_search(line, kCallStart)) {
      call = line.substr(0, line.find('('));
      if (absl::StartsWith(call, "[")) call.erase(0, 1);
    }
    if (!std::regex_search(line, kXfstestsScript)) continue;
    if (call == "xfstests_test") {
      ++scan.macro_calls;
    } else {
      scan.bypasses.push_back(
          absl::StrCat(line_number, ": ", line, " (in ", call, ")"));
    }
  }
  return scan;
}

class XfstestsTagsTest : public testing::Test {
 protected:
  void SetUp() override {
    ASSERT_OK_AND_ASSIGN(testonly::Environment environment,
                         testonly::EnvironmentOfThisProcess());
    std::string build_file = environment.Get("BUILD_FILE").value_or("");
    std::ifstream in(build_file);
    ASSERT_TRUE(in.is_open()) << build_file;
    std::string contents((std::istreambuf_iterator<char>(in)),
                         std::istreambuf_iterator<char>());
    scan_ = ScanBuildFile(contents);
  }

  Scan scan_;
};

TEST_F(XfstestsTagsTest, NoXfstestsGuestScriptStartsWithoutTheMacro) {
  EXPECT_THAT(scan_.bypasses, testing::IsEmpty())
      << "xfstests guest scripts started without xfstests_test:\n"
      << absl::StrJoin(scan_.bypasses, "\n");
}

TEST_F(XfstestsTagsTest, TheMacroIsUsedForTheShards) {
  EXPECT_GE(scan_.macro_calls, kMinimumMacroCalls)
      << "only " << scan_.macro_calls
      << " xfstests_test calls with a guest script (shards, slow shards, "
         "native shards, dev)";
}

}  // namespace
}  // namespace dcfs
