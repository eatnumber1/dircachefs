// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
// What dcfs holds of its deny list, tools/banned_symbols.txt, beside what
// //tools:banned_symbols_test (bedrock's) does.
#include "tools/deny_list_settings.h"

#include <string>
#include <string_view>
#include <vector>

#include "absl/status/status_macros.h"
#include "absl/status/statusor.h"
#include "absl/strings/str_cat.h"
#include "bedrock/testonly/assert_ok_and_assign.h"
#include "bedrock/testonly/files.h"
#include "bedrock/testonly/glob_match.h"
#include "gmock/gmock.h"
#include "gtest/gtest.h"
#include "tools/banned_symbols/banned_symbols.h"
#include "tools/test_environment.h"

namespace dcfs {
namespace {

using ::testing::AllOf;
using ::testing::ElementsAre;
using ::testing::HasSubstr;
using ::testing::IsEmpty;
using ::testing::SizeIs;
using ::testing::StartsWith;

// The problems of the deny list `deny` with the settings `settings`.
absl::StatusOr<std::vector<std::string>> Problems(std::string_view deny,
                                                  std::string_view settings) {
  ASSIGN_OR_RETURN(bedrock::DenyList list,
                   bedrock::ParseDenyList("list.txt", deny));
  return SettingsProblems(list, settings);
}

TEST(SettingsProblemsTest, AReadOfTheEnvironmentNamesRowsThatAreThere) {
  ASSERT_OK_AND_ASSIGN(
      std::vector<std::string> problems,
      Problems("allow a/* getenv | rows: env A; env KNOB -- reads them\n"
               "allow b/* environ | reads a thing\n"
               "allow c/* getenv | rows: ; -- reads a thing\n"
               "allow d/* getenv | rows: flag f -- is no variable\n"
               "allow e/* realpath | not of the environment\n",
               "env A | russ | x\nflag f | russ | x\n#env KNOB\n"));
  EXPECT_THAT(
      problems,
      ElementsAre(
          AllOf(StartsWith("allow a/* getenv names `env KNOB`"),
                HasSubstr("has no row for; fix: ask russ")),
          AllOf(StartsWith("allow b/* environ names no approved row"),
                HasSubstr("fix: start its reason with `rows: env NAME;")),
          StartsWith("allow c/* getenv names no approved row"),
          StartsWith("allow d/* getenv names `flag f`")));
}

TEST(SettingsProblemsTest, WhatMatchesIsAccepted) {
  // `env B` has no reader here: it may be in the source only.
  ASSERT_OK_AND_ASSIGN(
      std::vector<std::string> problems,
      Problems("allow a/* getenv | rows: env A; env * lib/b.cc -- x\n"
               "allow c/* getenv | rows: env A -- also\n"
               "allow d/* environ | pass-through to a child's exec (russ, "
               "2026-12-22) -- execve gets it\n"
               "input glibc needed:libc.so.* | glibc\n",
               "env A | russ | x\nenv B | russ | y\n"
               "env * lib/b.cc | russ | z\nclass glibc | russ | x\n"));
  EXPECT_THAT(problems, IsEmpty());
}

TEST(SettingsProblemsTest, AnInputsClassNeedsItsRow) {
  ASSERT_OK_AND_ASSIGN(
      std::vector<std::string> problems,
      Problems("input llvm_runtime a/libunwind.a | the unwinder\n"
               "input llvm_runtime a/libc++.a | the library\n",
               "class glibc | russ | x\n"));
  EXPECT_THAT(problems,
              ElementsAre(AllOf(
                  StartsWith("input class llvm_runtime has no class row"),
                  HasSubstr("fix: add `class llvm_runtime | russ, DATE"))));
}

class ShippedDenyListTest : public testing::Test {
 protected:
  void SetUp() override {
    std::string file = RequiredVariable("DENY_LIST");
    ASSERT_OK_AND_ASSIGN(std::string text, ReadFileToString(file));
    ASSERT_OK_AND_ASSIGN(deny_list_, bedrock::ParseDenyList(file, text));
  }

  bedrock::DenyList deny_list_;
};

TEST_F(ShippedDenyListTest, EveryReadOfTheEnvironmentIsAnApprovedSetting) {
  ASSERT_OK_AND_ASSIGN(std::string settings,
                       ReadFileToString(RequiredVariable("SETTINGS")));
  EXPECT_THAT(SettingsProblems(deny_list_, settings), IsEmpty());
}

// No proof, and none tried: the list is a file, matched by regular expressions,
// and crux-llvm runs no RE2.
TEST_F(ShippedDenyListTest, TheExitLineNamesOneFunctionAndNoLongerName) {
  // The one intentional crash (dcfs/as_caller.cc).
  std::vector<std::string> functions;
  for (const bedrock::AllowLine &line : deny_list_.allows) {
    if (line.symbol != "_ZN7bedrock8syscalls5_ExitEi") continue;
    if (line.via.has_value()) functions.push_back(*line.via);
  }
  ASSERT_THAT(functions, SizeIs(1));
  auto matches = [&](std::string_view name) {
    return bedrock::GlobMatches(
        functions.front(),
        absl::StrCat("_ZN4dcfs12_GLOBAL__N_1", name, "ERKN4absl6StatusE"));
  };
  EXPECT_TRUE(matches("32ExitAfterFailedCredentialRestore"));
  EXPECT_FALSE(matches("37ExitAfterFailedCredentialRestoreLater"));
  EXPECT_FALSE(matches("38PreExitAfterFailedCredentialRestore"));
}

}  // namespace
}  // namespace dcfs
