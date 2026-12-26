// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
// Self-check of the reproducible-build gate: the comparison accepts identical
// builds and rejects two builds of a program that embeds the build's date and
// time, naming the string that differs. toolchains_llvm redacts __DATE__ and
// __TIME__, so the fixture has them from a genrule that runs `date`.
#include <cstddef>
#include <optional>
#include <string>
#include <string_view>

#include "absl/status/status_matchers.h"
#include "absl/strings/str_cat.h"
#include "absl/strings/str_replace.h"
#include "bedrock/testonly/assert_ok_and_assign.h"
#include "gmock/gmock.h"
#include "gtest/gtest.h"
#include "re2/re2.h"
#include "tools/repro_compare.h"
#include "tools/script_test.h"
#include "tools/test_environment.h"

namespace dcfs {
namespace {

using ::absl_testing::IsOk;
using ::testing::HasSubstr;
using ::testing::Not;
using ::testing::Optional;

std::optional<std::string> Compare(std::string_view a, std::string_view b) {
  return BuildDifference({.path = "a", .bytes = a}, {.path = "b", .bytes = b});
}

TEST(ReproCompareSelfCheckTest, TwoBuildsAtDifferentTimesAreToldApart) {
  ASSERT_OK_AND_ASSIGN(std::string binary,
                       ScriptReadFile(RequiredVariable("REPRO_DATE_FIXTURE")));
  std::string stamp;
  ASSERT_TRUE(RE2::PartialMatch(
      binary, R"((built [A-Z][a-z]{2} [ 0-9]{2} [0-9]{4} [0-9:]{8}))", &stamp))
      << "the fixture has no 'built <date> <time>' string";
  constexpr std::string_view kOtherStamp = "built Jan  1 1999 00:00:00";
  std::string later = absl::StrReplaceAll(binary, {{stamp, kOtherStamp}});

  EXPECT_EQ(Compare(binary, binary), std::nullopt);
  std::optional<std::string> report = Compare(binary, later);
  EXPECT_THAT(report, Optional(HasSubstr("NOT REPRODUCIBLE")));
  EXPECT_THAT(report, Optional(HasSubstr(stamp)));
  EXPECT_THAT(report, Optional(HasSubstr(kOtherStamp)));
}

TEST(ReproCompareSelfCheckTest, TheReportCountsBytesAndNamesLongStrings) {
  constexpr std::string_view kFirst("same-one\0/tmp/a\0short\0end", 25);
  constexpr std::string_view kSecond("same-one\0/tmp/bcd\0abcde\0", 24);
  EXPECT_THAT(Compare("abc", "abcd"),
              Optional(std::string("NOT REPRODUCIBLE: a (3 bytes) and b (4 "
                                   "bytes) differ in 1 bytes\n")));
  std::optional<std::string> report = Compare(kFirst, kSecond);
  EXPECT_THAT(report, Optional(HasSubstr("  only in the first: /tmp/a\n")));
  EXPECT_THAT(report, Optional(HasSubstr("  only in the second: /tmp/bcd\n")));
  EXPECT_THAT(report, Optional(Not(HasSubstr("same-one"))));
  EXPECT_THAT(report, Optional(Not(HasSubstr("short"))));
}

TEST(ReproCompareSelfCheckTest, TheReportStopsAtTwentyStrings) {
  constexpr size_t kLength = 6;
  std::string many;
  for (char c = 'a'; c <= 'v'; ++c) {
    absl::StrAppend(&many, std::string(kLength, c), "\n");
  }
  std::optional<std::string> report = Compare(many, "");
  EXPECT_THAT(report, Optional(HasSubstr("first: tttttt\n")));
  EXPECT_THAT(report, Optional(Not(HasSubstr("uuuuuu"))));
  EXPECT_THAT(report, Optional(HasSubstr("first: ... and 2 more strings\n")));
}

TEST(ReproCompareSelfCheckTest, TheProgramJudgesEveryPair) {
  std::string program = ScriptPathFromEnv("REPRO_COMPARE");
  ASSERT_OK_AND_ASSIGN(std::string directory, ScriptNewDirectory("pairs"));
  std::string a = absl::StrCat(directory, "/a");
  std::string same = absl::StrCat(directory, "/same");
  std::string other = absl::StrCat(directory, "/other");
  ASSERT_THAT(ScriptWriteFile(a, "/tmp/first"), IsOk());
  ASSERT_THAT(ScriptWriteFile(same, "/tmp/first"), IsOk());
  ASSERT_THAT(ScriptWriteFile(other, "/tmp/other"), IsOk());

  ASSERT_OK_AND_ASSIGN(ScriptOutcome equal,
                       RunScript(program, {a, same, other, other}));
  EXPECT_EQ(equal.exit_code, 0);
  EXPECT_EQ(equal.output, "");

  // One pair that differs, before and after one that does not.
  ASSERT_OK_AND_ASSIGN(ScriptOutcome first,
                       RunScript(program, {a, other, a, same}));
  EXPECT_EQ(first.exit_code, 1);
  EXPECT_THAT(first.output, HasSubstr("only in the first: /tmp/first\n"));
  EXPECT_THAT(first.output, HasSubstr("only in the second: /tmp/other\n"));
  ASSERT_OK_AND_ASSIGN(ScriptOutcome last,
                       RunScript(program, {a, same, a, other}));
  EXPECT_EQ(last.exit_code, 1);

  ASSERT_OK_AND_ASSIGN(
      ScriptOutcome unreadable,
      RunScript(program, {a, absl::StrCat(directory, "/none")}));
  EXPECT_EQ(unreadable.exit_code, 1);
  EXPECT_THAT(unreadable.output, HasSubstr("repro_compare: "));
  ASSERT_OK_AND_ASSIGN(
      ScriptOutcome first_unreadable,
      RunScript(program, {absl::StrCat(directory, "/none"), a}));
  EXPECT_EQ(first_unreadable.exit_code, 1);
  EXPECT_THAT(first_unreadable.output, HasSubstr("repro_compare: "));
  ASSERT_OK_AND_ASSIGN(ScriptOutcome none, RunScript(program, {}));
  EXPECT_EQ(none.exit_code, 2);
  ASSERT_OK_AND_ASSIGN(ScriptOutcome odd, RunScript(program, {a, same, a}));
  EXPECT_EQ(odd.exit_code, 2);
}

}  // namespace
}  // namespace dcfs
