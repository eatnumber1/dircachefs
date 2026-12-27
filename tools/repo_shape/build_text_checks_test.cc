// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
#include "tools/repo_shape/build_text_checks.h"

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
using ::testing::SizeIs;
using ::testing::StartsWith;

std::vector<std::string> Alpine(std::string_view path, std::string_view text) {
  return TextsOfRealRules(
      NoAlpineLabels(SourceTree({{std::string(path), std::string(text)}})));
}

TEST(NoAlpineLabels, RefusesEachWayToNameOne) {
  EXPECT_THAT(Alpine("t/BUILD.bazel", R"(
data = ["@alpine_qemu//:q"])"),
              ElementsAre(StartsWith("t/BUILD.bazel:2: names an Alpine")));
  EXPECT_THAT(
      Alpine("t/x.bzl", R"(load("//third_party/alpine:alpine.bzl", "p"))"),
      SizeIs(1));
  for (std::string_view line :
       {R"(alpine_package = use_repo_rule("//:y"))",
        R"(use_repo(ext, "alpine_x"))",
        R"(urls = ["https://dl-cdn.alpinelinux.org/alpine/x.apk"])"}) {
    EXPECT_THAT(Alpine("MODULE.bazel", line), SizeIs(1)) << line;
  }
}

TEST(NoAlpineLabels, PassesOverOtherLabelsAndFiles) {
  EXPECT_THAT(Alpine("t/BUILD.bazel", R"(data = ["//test/env:qemu_system"])"),
              IsEmpty());
  EXPECT_THAT(Alpine("t/x.cc", R"("@alpine_x//:x")"), IsEmpty());
}

std::string Group(std::string_view globs) {
  return absl::StrCat(
      "filegroup(\n    name = \"all_cxx_sources\",\n    srcs = glob([", globs,
      "]),\n)\n");
}

constexpr std::string_view kBothKinds = R"("**/*.cc", "**/*.h")";

// What the check says of `files` where the test reads the groups of bench/,
// dcfs/ and tools/.
std::vector<std::string> Scan(SourceTree::Files files) {
  files.try_emplace("tools/BUILD.bazel", absl::StrCat(R"(_CXX_SOURCES = [
    "//bench:all_cxx_sources",
    "//dcfs:all_cxx_sources",
    ":all_cxx_sources",
]
)",
                                                      Group(kBothKinds)));
  return TextsOfRealRules(ScanCoversCxx(SourceTree(files)));
}

TEST(ScanCoversCxx, TakesATreeWhoseGroupsReachEachFile) {
  EXPECT_THAT(Scan({{"dcfs/BUILD.bazel", Group(kBothKinds)},
                    {"dcfs/a.cc", ""},
                    {"dcfs/inner/a.h", ""},
                    {"tools/a.cc", ""}}),
              IsEmpty());
}

TEST(ScanCoversCxx, WantsAGroupInEachPackage) {
  EXPECT_THAT(
      Scan({{"bench/BUILD.bazel", ""},
            {"bench/b.cc", ""},
            {"dcfs/BUILD.bazel", Group(kBothKinds)},
            {"dcfs/sub/BUILD.bazel", ""},
            {"dcfs/sub/c.h", ""}}),
      ElementsAre(
          AllOf(StartsWith("bench/b.cc: "),
                HasSubstr("its package defines no all_cxx_sources group")),
          StartsWith("dcfs/sub/c.h: ")));
}

TEST(ScanCoversCxx, TakesTheRootForAPackage) {
  EXPECT_THAT(
      Scan({{"BUILD.bazel", ""}, {"examples/x.cc", ""}}),
      ElementsAre(AllOf(StartsWith("examples/x.cc: "),
                        HasSubstr("its package defines no all_cxx_sources"))));
}

TEST(ScanCoversCxx, WantsAGlobThatReachesTheFile) {
  EXPECT_THAT(Scan({{"bench/BUILD.bazel", Group(R"("*.cc")")},
                    {"bench/a.cc", ""},
                    {"bench/inner/d.cc", ""},
                    {"bench/only.h", ""}}),
              ElementsAre(AllOf(StartsWith("bench/inner/d.cc: "),
                                HasSubstr("has no ** for its subdirectory")),
                          AllOf(StartsWith("bench/only.h: "),
                                HasSubstr("has no *.h"))));
}

TEST(ScanCoversCxx, WantsTheTestToReadTheGroup) {
  EXPECT_THAT(Scan({{"test/qemu/BUILD.bazel", Group(R"("*.cc")")},
                    {"test/qemu/t.cc", ""}}),
              ElementsAre(HasSubstr("//tools:approved_macros_test does not "
                                    "read //test/qemu:all_cxx_sources")));
  EXPECT_THAT(
      Scan({{"tools/BUILD.bazel", Group(kBothKinds)}, {"tools/t.cc", ""}}),
      SizeIs(1));
}

TEST(ScanCoversCxx, PassesOverFixturesAndWhatHasNoPackage) {
  EXPECT_THAT(Scan({{"tools/style_matchers/BUILD.bazel", ""},
                    {"tools/style_matchers/x_bad.cc", ""},
                    {"examples/x.cc", ""},
                    {"docs/x.cc", ""},
                    {"dcfs/x.c", ""}}),
              IsEmpty());
}

std::vector<std::string> Suppressions(std::string_view rows,
                                      SourceTree::Files files) {
  files["tools/warning_suppressions.txt"] = rows;
  return TextsOfRealRules(WarningSuppressions(SourceTree(files)));
}

TEST(WarningSuppressions, RefusesAPragmaInOurCode) {
  for (std::string_view line :
       {R"(#pragma clang diagnostic ignored "-Wfoo")",
        "  #  pragma GCC diagnostic push", "#pragma GCC system_header",
        "#pragma clang system_header",
        R"(#define QUIET _Pragma("clang diagnostic push"))",
        R"(_Pragma ( "GCC diagnostic ignored \"-Wx\""))"}) {
    EXPECT_THAT(
        Suppressions("", {{"dcfs/a.cc", absl::StrCat("int x;\n", line)}}),
        ElementsAre(AllOf(StartsWith("dcfs/a.cc:2: suppresses a warning"),
                          HasSubstr("tools/warning_suppressions.txt"))))
        << line;
  }
  EXPECT_THAT(Suppressions("", {{"dcfs/a.c", "#pragma GCC system_header\n"}}),
              SizeIs(1));
}

TEST(WarningSuppressions, PassesOverAPragmaThatIsNoCode) {
  EXPECT_THAT(Suppressions("", {{"dcfs/a.cc",
                                 R"("#pragma clang diagnostic ignored \"-Wx\"\n"
// #pragma GCC diagnostic ignored "-Wx"
// _Pragma("GCC diagnostic push")
)"}}),
              IsEmpty());
}

TEST(WarningSuppressions, RefusesAFlagInABuildFile) {
  EXPECT_THAT(
      Suppressions("", {{"dcfs/BUILD.bazel", R"(copts = ["-Wno-foo"],)"},
                        {"tools/x.bzl", R"("-w",)"}}),
      ElementsAre(StartsWith("dcfs/BUILD.bazel:1: "),
                  StartsWith("tools/x.bzl:1: ")));
  for (std::string_view line :
       {"build --copt=-Wno-foo", "build --per_file_copt=.*,-external/.*@-w"}) {
    EXPECT_THAT(Suppressions("", {{".bazelrc", std::string(line)}}),
                ElementsAre(StartsWith(".bazelrc:1: ")))
        << line;
  }
}

TEST(WarningSuppressions, PassesOverCommentsAndOtherFlags) {
  EXPECT_THAT(Suppressions("", {{"dcfs/BUILD.bazel", R"(# -Wno-foo goes away
copts = ["-Werror", "-Wall", "-wrapv", "x-w"],
x = 1  # -w means off
)"}}),
              IsEmpty());
}

TEST(WarningSuppressions, PassesOverCodeThatIsNotOurs) {
  EXPECT_THAT(
      Suppressions("",
                   {{"third_party/cthon04/BUILD.cthon04", R"(copts = ["-w"],)"},
                    {"third_party/x/BUILD.bazel", R"(copts = ["-Wno-foo"],)"},
                    {"tools/carried_copies.txt",
                     "tools/up.c | unmodified | x | y | z\n"},
                    {"tools/up.c", "#pragma GCC system_header\n"},
                    {".bazelrc",
                     "build --per_file_copt=google_benchmark[+]/@-Wno-b\n"
                     "build --per_file_copt=[+]liburing/@-Wno-bar\n"}}),
      IsEmpty());
}

constexpr std::string_view kRow =
    "tools/BUILD.bazel | -Wno-foo | target t | why\n";

TEST(WarningSuppressions, TakesALineThatHasARow) {
  EXPECT_THAT(
      Suppressions(kRow, {{"tools/BUILD.bazel", R"(copts = ["-Wno-foo"],)"}}),
      IsEmpty());
  EXPECT_THAT(Suppressions("dcfs/a.cc | #pragma GCC system_header | f | why\n",
                           {{"dcfs/a.cc", " #pragma GCC system_header\n"}}),
              IsEmpty());
  std::string flag = R"(copts = ["-Wno-foo"],)";
  EXPECT_THAT(
      Suppressions(absl::StrCat("tools/x.bzl | -Wno-foo | f | why\n", kRow),
                   {{"tools/BUILD.bazel", flag}, {"tools/x.bzl", flag}}),
      IsEmpty());
}

TEST(WarningSuppressions, WantsARowForEachFlagOfALine) {
  for (std::string_view flags :
       {R"("-Wno-foo", "-Wno-bar")", R"("-w", "-Wno-foo")",
        R"("-Wno-foo", "-Wno-foo-too")", R"("-Wno-foo", "-Wno-foo")"}) {
    EXPECT_THAT(Suppressions(kRow, {{"tools/BUILD.bazel",
                                     absl::StrCat("copts = [", flags, "]")}}),
                ElementsAre(StartsWith("tools/BUILD.bazel:1: ")))
        << flags;
  }
}

TEST(WarningSuppressions, LetsARowAllowOneLine) {
  EXPECT_THAT(Suppressions(".bazelrc | -Wno-foo | one line | why\n",
                           {{".bazelrc",
                             "build --copt=-Wno-foo\ntest --copt=-Wno-foo\n"}}),
              ElementsAre(StartsWith(".bazelrc:2: ")));
}

TEST(WarningSuppressions, RefusesARowWithoutItsLine) {
  EXPECT_THAT(
      Suppressions(kRow, {{"tools/BUILD.bazel", "copts = [],\n"}}),
      ElementsAre(HasSubstr("has `-Wno-foo` (target t) for "
                            "tools/BUILD.bazel, where no line has it")));
  EXPECT_THAT(Suppressions(kRow, {}), SizeIs(1));
}

TEST(WarningSuppressions, WantsEachFieldOfARow) {
  for (std::string_view row : {"tools/BUILD.bazel | -Wno-foo | target t\n",
                               "tools/BUILD.bazel | -Wno-foo | target t |\n"}) {
    EXPECT_THAT(Suppressions(row, {}),
                ElementsAre(HasSubstr("has a row without its four fields")))
        << row;
  }
}

}  // namespace
}  // namespace dcfs
