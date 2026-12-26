// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
#include "tools/style/suppressions.h"

#include <string>
#include <string_view>

#include "absl/strings/str_cat.h"
#include "gmock/gmock.h"
#include "gtest/gtest.h"

namespace dcfs {
namespace {

using ::testing::AllOf;
using ::testing::ElementsAre;
using ::testing::HasSubstr;
using ::testing::IsEmpty;
using ::testing::SizeIs;
using ::testing::StartsWith;

TEST(SuppressionProblemsTest, OneWithItsChecksAndAReasonHasNone) {
  EXPECT_THAT(
      SuppressionProblems(
          "dcfs/g.cc",
          "int a;  // NOLINT(misc-a): the linker resolves this name\n"
          "// The linker resolves this name, so it is external.\n"
          "// NOLINTNEXTLINE(misc-a,misc-b)\n"
          "int b;\n"
          "// A macro cannot take the braces the check wants.\n"
          "int c;  // NOLINTBEGIN(bugprone-x.y)\n"
          "int d;  /* NOLINT(misc-a) the macro needs it here */\n"
          "// NOLINTEND\n"),
      IsEmpty());
}

TEST(SuppressionProblemsTest, NamesEachOneWithoutThem) {
  EXPECT_THAT(
      SuppressionProblems("dcfs/b.cc",
                          "int a;  // NOLINT\n"
                          "int b;  // NOLINT(misc-a)\n"
                          "int c;  // NOLINT(*): because of reasons here\n"
                          "int d;  // NOLINTNEXTLINE(misc-a): short\n"
                          "int e;\n"
                          "// NOLINTBEGIN\n"
                          "int f;\n"
                          "// NOLINT(misc-a)\n"
                          "int g;  // NOLINT(misc-a)\n"
                          "int h;  // NOLINT(misc-a): a real reason here\n"),
      ElementsAre(StartsWith("dcfs/b.cc:1: "), StartsWith("dcfs/b.cc:2: "),
                  StartsWith("dcfs/b.cc:3: "), StartsWith("dcfs/b.cc:4: "),
                  StartsWith("dcfs/b.cc:6: "), StartsWith("dcfs/b.cc:8: "),
                  StartsWith("dcfs/b.cc:9: ")));
}

TEST(SuppressionProblemsTest, OneInALiteralIsNone) {
  EXPECT_THAT(SuppressionProblems("dcfs/s.cc",
                                  "const char *a = \"// NOLINT\";\n"
                                  "const char *b = R\"(\n// NOLINT\n)\";\n"
                                  "const char *d = \"a \\\" NOLINT\";\n"),
              IsEmpty());
}

// clang-tidy honours it.
TEST(SuppressionProblemsTest, ACommentThatMentionsOneIsOne) {
  EXPECT_THAT(
      SuppressionProblems("dcfs/m.cc",
                          "int a;  // we avoid NOLINT here\n"
                          "/* a block\n   NOLINT */\n"),
      ElementsAre(StartsWith("dcfs/m.cc:1: "), StartsWith("dcfs/m.cc:3: ")));
}

TEST(SuppressionProblemsTest, OneOfAMatcherIsRefused) {
  for (std::string_view comment :
       {"// NOLINT(custom-banned-std) the reason is here",
        "// NOLINT(misc-a, custom-banned-std) the reason is x",
        "// NOLINTNEXTLINE(custom-function) because reasons",
        "// NOLINTBEGIN(custom-door-twin-call) because of reasons"}) {
    EXPECT_THAT(
        SuppressionProblems("dcfs/x.cc", absl::StrCat("int a;  ", comment)),
        ElementsAre(HasSubstr("a matcher of tools/style_matchers")))
        << comment;
  }
  EXPECT_THAT(
      SuppressionProblems("dcfs/x.cc",
                          "int a;  // NOLINT(custom-*) because of reasons"),
      SizeIs(1));
}

constexpr std::string_view kDenies =
    "Checks: >\n  -*,\n  misc-*,\n  -misc-a\nWarningsAsErrors: '*'\n";

TEST(DenialProblemsTest, ADeniedCheckNeedsItsReason) {
  EXPECT_THAT(DenialProblems(absl::StrCat("# Denied:\n#   misc-a: because.\n",
                                          kDenies)),
              IsEmpty());
  EXPECT_THAT(
      DenialProblems(kDenies),
      ElementsAre(
          ".clang-tidy denies misc-a with no `#   misc-a: reason` line"));
  EXPECT_THAT(
      DenialProblems("Checks: '-*,misc-*,-misc-a'\nWarningsAsErrors: '*'\n"),
      SizeIs(1));
}

TEST(DenialProblemsTest, AConfigurationWithNoChecksIsRefused) {
  EXPECT_THAT(DenialProblems("WarningsAsErrors: '*'\n"),
              ElementsAre(".clang-tidy has no Checks"));
}

TEST(DenialProblemsTest, AMatcherCannotBeDenied) {
  EXPECT_THAT(
      DenialProblems(
          "Checks: >\n  -*,\n  custom-*,\n  -custom-banned-std\nX: 1\n"),
      ElementsAre(AllOf(HasSubstr("custom-banned-std"),
                        HasSubstr("a custom check"))));
}

TEST(HasReasonTest, CountsWordsAndNotPunctuation) {
  EXPECT_TRUE(HasReason("// a real reason"));
  EXPECT_FALSE(HasReason("// : -- too short /* */"));
}

}  // namespace
}  // namespace dcfs
