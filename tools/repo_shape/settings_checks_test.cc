// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
#include "tools/repo_shape/settings_checks.h"

#include <string>
#include <string_view>
#include <vector>

#include "absl/strings/str_cat.h"
#include "gmock/gmock.h"
#include "groundrules/refusal_testonly.h"
#include "gtest/gtest.h"
#include "tools/repo_shape/source_tree.h"

namespace dcfs {
namespace {

using ::testing::AllOf;
using ::testing::ElementsAre;
using ::testing::HasSubstr;
using ::testing::IsEmpty;
using ::testing::StartsWith;

constexpr std::string_view kFlag = "ABSL_FLAG(int, knob, 0, \"\");\n";
constexpr std::string_view kCopy = "char **e = environ;\n";
constexpr std::string_view kCopyAllowed =
    "allow dcfs/_objs/a/* environ | pass-through to a child's exec "
    "(russ, 2026-12-22): copied for a child\n";

// What the check says of `shipped` with the rows `listed` and the lines
// `banned` of tools/banned_symbols.txt.
std::vector<std::string> Settings(const SourceTree::Files &shipped,
                                  std::string_view listed = "",
                                  std::string_view banned = "") {
  SourceTree tree(
      {{std::string(kSettingsList),
        absl::StrCat("# setting | approver and date | reason\n", listed)},
       {std::string(kBannedSymbolsList), std::string(banned)}});
  return TextsOfRealRules(ApprovedSettings(tree, SourceTree(shipped)));
}

TEST(ApprovedSettings, RefusesASettingWithoutARow) {
  EXPECT_THAT(Settings({{"dcfs/a.cc", std::string(kFlag)}}),
              ElementsAre(StartsWith(
                  "dcfs/a.cc:1: reads the setting `flag knob`, which "
                  "tools/approved_settings.txt does not list; fix: ")));
  // The scan reads each file, whatever its name and its encoding.
  for (std::string_view name : {"a.cxx", "a.hh", "a.ipp", "a.def", "a.S"}) {
    EXPECT_THAT(Settings({{absl::StrCat("x/", name),
                           "\xff\nconst char *v = getenv(\"KNOB\");\n"}}),
                ElementsAre(HasSubstr(":2: reads the setting `env KNOB`")))
        << name;
  }
}

TEST(ApprovedSettings, TakesASettingWithItsRow) {
  EXPECT_THAT(Settings({{"dcfs/a.cc", std::string(kFlag)}},
                       "flag knob | russ, 2026-12-10 | why\n"),
              IsEmpty());
}

TEST(ApprovedSettings, RefusesARowThatNothingReads) {
  EXPECT_THAT(Settings({{"dcfs/a.cc", "int x;\n"}},
                       "env GONE | russ, 2026-12-10 | why\n"),
              ElementsAre(StartsWith(
                  "tools/approved_settings.txt: lists `env GONE`, which no "
                  "shipped source reads; fix: ")));
}

TEST(ApprovedSettings, RefusesARowWithoutItsThreeFields) {
  for (std::string_view row :
       {"flag knob\n", "flag knob | russ, 2026-12-10\n", "flag knob | | why\n",
        "flag knob | russ, 2026-12-10 |\n"}) {
    EXPECT_THAT(Settings({{"dcfs/a.cc", std::string(kFlag)}}, row),
                ElementsAre(HasSubstr("three non-empty fields")))
        << row;
  }
  EXPECT_THAT(Settings({}, "| russ | why\n"),
              ElementsAre(HasSubstr("three non-empty fields"),
                          HasSubstr("lists ``, which no shipped source")));
}

TEST(ApprovedSettings, RefusesASecondRow) {
  EXPECT_THAT(Settings({{"dcfs/a.cc", std::string(kFlag)}},
                       "flag knob | russ, 2026-12-10 | why\n"
                       "flag knob | russ, 2026-12-10 | why\n"),
              ElementsAre(HasSubstr("lists `flag knob` 2 times")));
}

TEST(ApprovedSettings, TakesAClassThatNothingReads) {
  constexpr std::string_view kClass = "class glibc | russ, 2026-12-22 | why\n";
  EXPECT_THAT(Settings({}, kClass), IsEmpty());
  EXPECT_THAT(Settings({}, absl::StrCat(kClass, kClass)),
              ElementsAre(HasSubstr("lists `class glibc` 2 times")));
}

TEST(ApprovedSettings, RefusesAComputedNameInTheProduct) {
  for (std::string_view path : {"bedrock/a.cc", "dcfs/a.cc", "fusewire/a.cc"}) {
    EXPECT_THAT(
        Settings({{std::string(path), "getenv(name);\n"}},
                 absl::StrCat("env * ", path, " | russ, 2026-12-10 | why\n")),
        ElementsAre(StartsWith(absl::StrCat(
            path, ":1: reads an environment variable whose name is computed"))))
        << path;
  }
  EXPECT_THAT(Settings({{"x/a.cc", "getenv(name);\n"}},
                       "env * x/a.cc | russ, 2026-12-10 | why\n"),
              IsEmpty());
}

TEST(ApprovedSettings, ExcusesTheObjectThatHandsOnTheEnvironment) {
  EXPECT_THAT(Settings({{"dcfs/a.cc", std::string(kCopy)}}, "", kCopyAllowed),
              IsEmpty());
  EXPECT_THAT(Settings({{"dcfs/a.c", std::string(kCopy)}}, "", kCopyAllowed),
              IsEmpty());
  for (std::string_view path : {"dcfs/b.cc", "dcfs/a.h"}) {
    EXPECT_THAT(
        Settings({{std::string(path), std::string(kCopy)}}, "", kCopyAllowed),
        ElementsAre(HasSubstr("name is computed"),
                    HasSubstr("reads the setting `env * ")))
        << path;
  }
  for (std::string_view banned :
       {"", "# nothing\n", "allow dcfs/_objs/a/* environ | rows: env TZ -- w\n",
        "allow dcfs/a.o environ | pass-through to a child's exec (russ, "
        "2026-12-22)\n",
        "allow dcfs/_objs/a/* getenv | pass-through to a child's exec (russ, "
        "2026-12-22)\n"}) {
    EXPECT_THAT(Settings({{"dcfs/a.cc", std::string(kCopy)}}, "", banned),
                ElementsAre(HasSubstr("name is computed"),
                            HasSubstr("reads the setting `env * ")))
        << banned;
  }
}

TEST(ApprovedSettings, TakesTheObjectsOfBedrockByTheirOwnPackage) {
  EXPECT_THAT(
      Settings({{"bedrock/a.cc", std::string(kCopy)}}, "",
               "allow bedrock+/bedrock/_objs/a/* environ | pass-through to a "
               "child's exec (russ, 2026-12-22): copied for a child\n"),
      IsEmpty());
}

TEST(ApprovedSettings, RefusesAListOfSymbolsThatItCannotRead) {
  EXPECT_THAT(Settings({}, "", "ban\n"),
              ElementsAre(AllOf(
                  StartsWith("tools/banned_symbols.txt: cannot be read: "),
                  HasSubstr("; fix: "))));
}

}  // namespace
}  // namespace dcfs
