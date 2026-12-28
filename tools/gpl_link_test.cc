// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
// No AGPL, GPL or LGPL is linked into a shipped binary
// (docs/rules/licenses/gpl-no-linking.md): the tree's own binaries, with what
// `deps()` says of each, and cases that must fail.
#include "tools/gpl_link.h"

#include <string>
#include <string_view>
#include <vector>

#include "absl/status/status.h"
#include "absl/status/status_matchers.h"
#include "absl/strings/str_cat.h"
#include "absl/strings/str_split.h"
#include "bedrock/testonly/assert_ok_and_assign.h"
#include "bedrock/testonly/files.h"
#include "gmock/gmock.h"
#include "gtest/gtest.h"
#include "tools/test_environment.h"

namespace dcfs {
namespace {

using ::absl_testing::StatusIs;
using ::testing::AllOf;
using ::testing::AnyOf;
using ::testing::Contains;
using ::testing::ElementsAre;
using ::testing::Eq;
using ::testing::Field;
using ::testing::HasSubstr;
using ::testing::IsEmpty;
using ::testing::Not;
using ::testing::SizeIs;
using ::testing::StartsWith;

constexpr std::string_view kUapi = "GPL-2.0 WITH Linux-syscall-note";

auto Is(LicenseVerdict verdict, std::string_view spdx) {
  return AllOf(Field("verdict", &LabelLicense::verdict, verdict),
               Field("spdx", &LabelLicense::spdx, Eq(spdx)));
}

auto Binary(std::string_view label, bool static_glibc) {
  return AllOf(
      Field("label", &ShippedBinary::label, Eq(label)),
      Field("static_glibc", &ShippedBinary::static_glibc, Eq(static_glibc)));
}

std::vector<std::string> Problems(const std::vector<std::string> &labels,
                                  const LicenseTable &table) {
  return LinkProblems(labels, table);
}

std::vector<std::string> SplitList(std::string_view text, char separator) {
  return absl::StrSplit(text, separator, absl::SkipWhitespace());
}

// The tree's table.
class GplLinkTest : public testing::Test {
 protected:
  void SetUp() override {
    ASSERT_OK_AND_ASSIGN(std::string json,
                         ReadFileToString(RequiredVariable("LICENSES")));
    ASSERT_OK_AND_ASSIGN(table_, ParseLicenseTable(json));
  }

  LicenseTable table_;
};

TEST_F(GplLinkTest, EveryLinkInputIsDeclaredAndAllowed) {
  // For each binary, so that a failure says which one links the label.
  std::vector<std::string> inputs = SplitList(RequiredVariable("INPUTS"), ' ');
  ASSERT_THAT(inputs, Not(IsEmpty()));
  std::vector<std::string> every;
  for (const std::string &path : inputs) {
    SCOPED_TRACE(path);
    ASSERT_OK_AND_ASSIGN(std::string text, ReadFileToString(path));
    std::vector<std::string> labels = SplitList(text, '\n');
    EXPECT_THAT(labels, Not(IsEmpty()));
    EXPECT_THAT(LinkProblems(labels, table_), IsEmpty());
    every.insert(every.end(), labels.begin(), labels.end());
  }
  EXPECT_THAT(every, Contains("@@//dcfs:main"));
}

TEST_F(GplLinkTest, TheListOfShippedBinariesIsTheTreesAndNoneIsStatic) {
  std::vector<ShippedBinary> shipped;
  for (const std::string &path :
       SplitList(RequiredVariable("BUILD_FILES"), ' ')) {
    ASSERT_OK_AND_ASSIGN(std::string text, ReadFileToString(path));
    std::vector<ShippedBinary> of_file = ShippedBinaries(path, text);
    shipped.insert(shipped.end(), of_file.begin(), of_file.end());
  }
  EXPECT_THAT(
      ShippedListProblems(SplitList(RequiredVariable("SHIPPED_BINARIES"), ' '),
                          shipped),
      IsEmpty());
  EXPECT_THAT(StaticGlibcProblems(shipped), IsEmpty());
}

TEST_F(GplLinkTest, EveryDeclaredIdIsAllowedOrForbiddenOnPurpose) {
  for (const auto &[prefix, spdx] : table_.declared) {
    EXPECT_THAT(JudgeLicense(spdx),
                AnyOf(LicenseVerdict::kAllowed, LicenseVerdict::kForbidden))
        << prefix << ": " << spdx;
  }
}

TEST_F(GplLinkTest, EveryForbiddenDeclarationFailsAsALinkInput) {
  std::vector<std::string> labels;
  for (const auto &[prefix, spdx] : table_.declared) {
    if (JudgeLicense(spdx) != LicenseVerdict::kForbidden) continue;
    std::string label = absl::StrCat(prefix, "/synthetic");
    EXPECT_THAT(LicenseOf(label, table_), Is(LicenseVerdict::kForbidden, spdx));
    EXPECT_THAT(LinkProblems({{label}}, table_),
                ElementsAre(StartsWith(absl::StrCat(label, ": ", spdx))));
    labels.push_back(label);
  }
  EXPECT_THAT(labels, Not(IsEmpty())) << "the table has nothing to refuse";
}

TEST_F(GplLinkTest, TheTreesTableNamesWhatItIsMeantTo) {
  EXPECT_THAT(LicenseOf("//dcfs:main", table_),
              Is(LicenseVerdict::kAllowed, "PolyForm-Noncommercial-1.0.0"));
  // The canonical name of what http_archive(name = "xfstests") fetches.
  EXPECT_THAT(
      LicenseOf("@@fsgauntlet++http_archive+xfstests//:fsstress", table_),
      Is(LicenseVerdict::kForbidden, "GPL-2.0"));
  EXPECT_THAT(LicenseOf("@@bazel_tools//tools/cpp:compiler", table_),
              Is(LicenseVerdict::kExempt, ""));
  EXPECT_THAT(LicenseOf("@@platforms//os:linux", table_),
              Is(LicenseVerdict::kExempt, ""));
  EXPECT_THAT(LicenseOf("@@nosuchrepo+//:x.c", table_),
              Is(LicenseVerdict::kUndeclared, ""));
}

TEST(JudgeLicenseTest, GplLgplAndAgplAreForbiddenAndTheUapiIdIsNot) {
  for (std::string_view spdx :
       {"GPL-2.0-only", "LGPL-2.1-or-later", "AGPL-3.0-only"}) {
    EXPECT_EQ(JudgeLicense(spdx), LicenseVerdict::kForbidden) << spdx;
  }
  for (std::string_view spdx :
       {kUapi, std::string_view("BSD-3-Clause"), std::string_view("MIT")}) {
    EXPECT_EQ(JudgeLicense(spdx), LicenseVerdict::kAllowed) << spdx;
  }
  EXPECT_EQ(JudgeLicense("MPL-2.0"), LicenseVerdict::kUnknown);
}

TEST(LicenseOfTest, TheLongestPrefixWins) {
  LicenseTable table{
      .declared = {{"@@r+//:include/", "LGPL-2.1-only"},
                   {"@@r+//:include/kernel.h", "BSD-2-Clause"}},
      .exempt = {{"@@r+//:include/docs/", "no code"}, {"@@r+", "a reason"}}};
  EXPECT_THAT(LicenseOf("@@r+//:include/kernel.h", table),
              Is(LicenseVerdict::kAllowed, "BSD-2-Clause"));
  EXPECT_THAT(LicenseOf("@@r+//:include/other.h", table),
              Is(LicenseVerdict::kForbidden, "LGPL-2.1-only"));
  EXPECT_THAT(LicenseOf("@@r+//:include/docs/x", table),
              Is(LicenseVerdict::kExempt, ""));
}

TEST(LicenseOfTest, APrefixDoesNotNameALongerName) {
  LicenseTable table{.declared = {{"@@r+//:lib", "MIT"}}, .exempt = {}};
  EXPECT_THAT(LicenseOf("@@r+//:lib", table),
              Is(LicenseVerdict::kAllowed, "MIT"));
  EXPECT_THAT(LicenseOf("@@r+//:libtool.c", table),
              Is(LicenseVerdict::kUndeclared, ""));
  table.declared["@@r+//:libtool.c"] = "GPL-2.0-only";
  EXPECT_THAT(LicenseOf("@@r+//:libtool.c", table),
              Is(LicenseVerdict::kForbidden, "GPL-2.0-only"));
}

TEST(LicenseOfTest, WhatIsDeclaredAndExemptIsDeclared) {
  LicenseTable table{.declared = {{"@@r+//:lib", "GPL-2.0-only"}},
                     .exempt = {{"@@r+//:lib", "no code"}}};
  EXPECT_THAT(LicenseOf("@@r+//:lib", table),
              Is(LicenseVerdict::kForbidden, "GPL-2.0-only"));
}

TEST(LinkProblemsTest, EachSaysWhatToDo) {
  LicenseTable table{.declared = {{"@@a+", "AGPL-3.0-only"},
                                  {"@@k+", std::string(kUapi)},
                                  {"@@m+", "MPL-2.0"}},
                     .exempt = {{"@@e+", "no code"}}};
  EXPECT_THAT(
      Problems({"@@u+//:x", "@@m+//:x", "@@k+//:x", "@@e+//:x", "@@a+//:x",
                "@@a+//:x"},
               table),
      ElementsAre(
          AllOf(StartsWith("@@a+//:x: AGPL-3.0-only is linked"),
                HasSubstr("fix: drop the dependency"),
                HasSubstr("see docs/rules/licenses/gpl-no-linking.md")),
          AllOf(StartsWith("@@m+//:x: MPL-2.0 is not in the allowed set"),
                HasSubstr("fix: allow it or forbid it")),
          AllOf(StartsWith("@@u+//:x: no licence declared"),
                HasSubstr("fix: declare it"),
                HasSubstr("see docs/rules/licenses/gpl-no-linking.md"))));
}

TEST(ShippedBinariesTest, AreTheBinariesThatAreNotTestOnly) {
  constexpr std::string_view kBuild = R"(# cc_binary(
cc_binary(
    name = "one",
    srcs = ["one.cc"],
)

cc_binary(
    name = "test_only",
    testonly = 1,
    features = ["fully_static_link"],
)

cc_binary(
    name = "test_only_too",
    testonly = True,
)

cc_binary(
    name = "static_by_feature",
    features = select({
        "//c:asan": [],
        "//conditions:default": ["fully_static_link"],
    }),
)

cc_binary(
    name = "static_by_option",
    linkopts = ["-static"],
)

cc_library(
    name = "library",
)
)";
  EXPECT_THAT(ShippedBinaries("BUILD.bazel", kBuild),
              ElementsAre(Binary("@@//:one", false),
                          Binary("@@//:static_by_feature", true),
                          Binary("@@//:static_by_option", true)));
  EXPECT_THAT(ShippedBinaries("a/b/BUILD.bazel", kBuild),
              Contains(Binary("@@//a/b:one", false)));
}

TEST_F(GplLinkTest, AnExemptLabelIsNoProblem) {
  EXPECT_THAT(LinkProblems({{"@@platforms//os:linux"}}, table_), IsEmpty());
}

TEST(LicenseOfTest, APackagesPrefixNamesItsTargets) {
  LicenseTable table{.declared = {{"@@a//b", "MIT"}}, .exempt = {}};
  EXPECT_THAT(LicenseOf("@@a//b:c", table),
              Is(LicenseVerdict::kAllowed, "MIT"));
  EXPECT_THAT(LicenseOf("@@a//bc:d", table),
              Is(LicenseVerdict::kUndeclared, ""));
}

TEST(ShippedListProblemsTest, SayWhatIsMissingAndWhatIsGone) {
  std::vector<std::string> listed = {"//a:kept", "//a:gone"};
  std::vector<ShippedBinary> shipped = {
      {.label = "@@//a:kept", .static_glibc = false},
      {.label = "@@//a:new", .static_glibc = false}};
  EXPECT_THAT(
      ShippedListProblems(listed, shipped),
      ElementsAre(
          AllOf(StartsWith("@@//a:new: "), HasSubstr("fix: add it")),
          AllOf(StartsWith("@@//a:gone: "), HasSubstr("fix: remove it"))));
}

TEST(StaticGlibcProblemsTest, NamesTheStaticBinary) {
  std::vector<ShippedBinary> shipped = {
      {.label = "@@//a:dynamic", .static_glibc = false},
      {.label = "@@//a:static", .static_glibc = true}};
  std::vector<std::string> problems = StaticGlibcProblems(shipped);
  ASSERT_THAT(problems, SizeIs(1));
  EXPECT_THAT(problems.front(),
              AllOf(StartsWith("@@//a:static: links glibc statically"),
                    HasSubstr("fix: make the rule testonly")));
}

TEST(ParseLicenseTableTest, ABrokenTableIsAnError) {
  for (std::string_view json :
       {"{", "[]", R"({"decl": {}})", R"({"exempt": {}, "decl": []})",
        R"({"exempt": {}, "decl": {"@@a+": 1}})"}) {
    EXPECT_THAT(ParseLicenseTable(json),
                StatusIs(absl::StatusCode::kInvalidArgument,
                         HasSubstr("tools/licenses.json")))
        << json;
  }
}

}  // namespace
}  // namespace dcfs
