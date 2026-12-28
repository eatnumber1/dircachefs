// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
// The shipped //dcfs:main references no banned symbol. That the check can fail
// is banned_symbols_self_check_test's.
#include "tools/banned_symbols.h"

#include <cstddef>
#include <string>
#include <string_view>
#include <vector>

#include "absl/strings/str_cat.h"
#include "absl/strings/str_split.h"
#include "bedrock/testonly/assert_ok_and_assign.h"
#include "bedrock/testonly/files.h"
#include "dcfs/testonly/glob_match.h"
#include "gmock/gmock.h"
#include "gtest/gtest.h"
#include "tools/test_environment.h"
#include "weakens/process_runner.h"

namespace dcfs {
namespace {

using ::testing::Contains;
using ::testing::EndsWith;
using ::testing::IsEmpty;
using ::testing::SizeIs;

std::vector<std::string> SplitList(std::string_view text, char separator) {
  return absl::StrSplit(text, separator, absl::SkipWhitespace());
}

class BannedSymbolsTest : public testing::Test {
 protected:
  void SetUp() override {
    ASSERT_OK_AND_ASSIGN(std::string text,
                         ReadFileToString(RequiredVariable("DENY_LIST")));
    ASSERT_OK_AND_ASSIGN(deny_list_, ParseDenyList(text));
  }

  ProcessRunner runner_{""};
  ObjectTools tools_ = {.nm = RequiredVariable("NM"),
                        .objdump = RequiredVariable("OBJDUMP"),
                        .readobj = RequiredVariable("READOBJ")};
  DenyList deny_list_;
};

TEST_F(BannedSymbolsTest, TheShippedBinaryReferencesNoneAndEveryLineIsUsed) {
  ASSERT_OK_AND_ASSIGN(std::string objects,
                       ReadFileToString(RequiredVariable("BINARY_OBJECTS")));
  ASSERT_OK_AND_ASSIGN(
      SymbolReport report,
      CheckBannedSymbols(runner_, tools_, RequiredVariable("BINARY"),
                         SplitList(objects, '\n'), deny_list_));
  EXPECT_THAT(report.problems, IsEmpty());
  for (size_t i = 0; i < deny_list_.allows.size(); ++i) {
    // A line that covers nothing would let a later reference pass.
    const AllowLine &line = deny_list_.allows[i];
    EXPECT_TRUE(report.used.contains(i))
        << "allow " << line.origin << " " << line.symbol
        << (line.via.has_value() ? absl::StrCat(" via ", *line.via) : "")
        << " covers nothing; fix: delete it from tools/banned_symbols.txt";
  }
}

TEST_F(BannedSymbolsTest, EveryReadOfTheEnvironmentIsAnApprovedSetting) {
  ASSERT_OK_AND_ASSIGN(std::string settings,
                       ReadFileToString(RequiredVariable("SETTINGS")));
  EXPECT_THAT(SettingsProblems(deny_list_, settings), IsEmpty());
}

TEST_F(BannedSymbolsTest, EveryLinkInputThatIsNotScannedIsInAClass) {
  ASSERT_OK_AND_ASSIGN(
      std::vector<std::string> inputs,
      UnscannedInputs(runner_, tools_, RequiredVariable("BINARY"),
                      SplitList(RequiredVariable("ARCHIVES"), ' ')));
  EXPECT_THAT(InputProblems(inputs, deny_list_), IsEmpty());
  // libunwind reads LIBUNWIND_PRINT_* with getenv: the deny list names it.
  EXPECT_THAT(inputs, Contains(EndsWith("/libunwind.a")));
  EXPECT_THAT(inputs, Contains("needed:libc.so.6"));
}

TEST_F(BannedSymbolsTest, TheExitLineNamesOneFunctionAndNoLongerName) {
  // The one intentional crash (dcfs/as_caller.cc).
  std::vector<std::string> functions;
  for (const AllowLine &line : deny_list_.allows) {
    if (line.symbol != "_ZN7bedrock8syscalls5_ExitEi") continue;
    if (line.via.has_value()) functions.push_back(*line.via);
  }
  ASSERT_THAT(functions, SizeIs(1));
  auto matches = [&](std::string_view name) {
    return GlobMatches(
        functions.front(),
        absl::StrCat("_ZN4dcfs12_GLOBAL__N_1", name, "ERKN4absl6StatusE"));
  };
  EXPECT_TRUE(matches("32ExitAfterFailedCredentialRestore"));
  EXPECT_FALSE(matches("37ExitAfterFailedCredentialRestoreLater"));
  EXPECT_FALSE(matches("38PreExitAfterFailedCredentialRestore"));
}

}  // namespace
}  // namespace dcfs
