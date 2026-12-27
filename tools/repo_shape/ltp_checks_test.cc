// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
#include "tools/repo_shape/ltp_checks.h"

#include <string>
#include <string_view>
#include <vector>

#include "absl/container/btree_map.h"
#include "absl/strings/str_cat.h"
#include "absl/strings/str_replace.h"
#include "gmock/gmock.h"
#include "groundrules/refusal_testonly.h"
#include "gtest/gtest.h"
#include "tools/repo_shape/clean_tree_testonly.h"
#include "tools/repo_shape/source_tree.h"

namespace dcfs {
namespace {

using ::testing::AllOf;
using ::testing::ElementsAre;
using ::testing::HasSubstr;
using ::testing::IsEmpty;

constexpr std::string_view kOverlay = "third_party/ltp/BUILD.ltp";
constexpr std::string_view kStubPackage = "third_party/ltp/BUILD.bazel";
constexpr std::string_view kReadme = "third_party/ltp/README.md";

std::vector<std::string> Texts(
    const absl::btree_map<std::string, std::string> &files) {
  return TextsOfRealRules(LtpOverlay(SourceTree({files.begin(), files.end()})));
}

// What the check says of a good tree whose file `path` has `now` in place of
// `was`.
std::vector<std::string> Changed(std::string_view path, std::string_view was,
                                 std::string_view now) {
  absl::btree_map<std::string, std::string> files = CleanTree();
  std::string &text = files.at(std::string(path));
  EXPECT_THAT(text, HasSubstr(was));
  text = absl::StrReplaceAll(text, {{was, now}});
  return Texts(files);
}

TEST(LtpOverlay, TakesAGoodOverlay) {
  EXPECT_THAT(Texts(CleanTree()), IsEmpty());
}

TEST(LtpOverlay, WantsLinesOf80Columns) {
  constexpr int kWidth = 80;
  std::string line(kWidth, '#');
  EXPECT_THAT(Changed(kOverlay, "genrule(", absl::StrCat(line, "\ngenrule(")),
              IsEmpty());
  EXPECT_THAT(Changed(kOverlay, "genrule(", absl::StrCat(line, "x\ngenrule(")),
              ElementsAre(HasSubstr("BUILD.ltp:2: has 81 columns")));
}

TEST(LtpOverlay, WantsThePkgConfigAmongTheTools) {
  for (std::string_view tools :
       {"", "tools = [],", "tools = glob(['*']),", "tools = [':a', b],"}) {
    EXPECT_THAT(
        Changed(kOverlay,
                "tools = [\"@dircachefs//third_party/ltp:pkg_config\"],",
                tools),
        ElementsAre(HasSubstr("whose tools lack @dircachefs//third_party/ltp:"
                              "pkg_config")))
        << tools;
  }
}

TEST(LtpOverlay, WantsThePkgConfigCopiedFromTheTools) {
  for (std::string_view name : {"cmd = ", "command = "}) {
    EXPECT_THAT(Changed(kOverlay,
                        "cmd = \"cp $(location "
                        "@dircachefs//third_party/ltp:pkg_config) bin\"",
                        absl::StrCat(name, "\"cp pkg-config.c bin\"")),
                ElementsAre(HasSubstr("whose cmd does not copy")))
        << name;
  }
}

TEST(LtpOverlay, WantsOneConfigureStep) {
  EXPECT_THAT(Changed(kOverlay, "configure_run", "other"),
              ElementsAre(HasSubstr("does not have one genrule named "
                                    "configure_run")));
  EXPECT_THAT(Changed(kOverlay, "name = ", "title = "),
              ElementsAre(HasSubstr("does not have one genrule")));
  EXPECT_THAT(Changed(kOverlay, "genrule(",
                      "genrule(name = \"configure_run\")\ngenrule("),
              ElementsAre(HasSubstr("does not have one genrule")));
}

TEST(LtpOverlay, WantsOneBinaryForThePkgConfig) {
  EXPECT_THAT(Changed(kStubPackage, "cc_binary(", "cc_library("),
              ElementsAre(HasSubstr("one cc_binary named pkg_config")));
  // One of the overlay is not the one that is built.
  EXPECT_THAT(Changed(kOverlay, "genrule(",
                      "cc_binary(name = \"pkg_config\")\ngenrule("),
              IsEmpty());
}

TEST(LtpOverlay, WantsATestonlyPkgConfig) {
  EXPECT_THAT(Changed(kStubPackage, "testonly = True,", "testonly = 1,"),
              IsEmpty());
  for (std::string_view testonly : {"", "testonly = False,"}) {
    EXPECT_THAT(Changed(kStubPackage, "testonly = True,", testonly),
                ElementsAre(HasSubstr("that is not testonly")))
        << testonly;
  }
}

TEST(LtpOverlay, WantsTheSourcesOfThePkgConfig) {
  constexpr std::string_view kSources = "srcs = [\"stub.cc\"],";
  for (std::string_view sources :
       {"", "srcs = [],", "srcs = glob(['*.cc']),", "srcs = ['stub.sh'],"}) {
    EXPECT_THAT(Changed(kStubPackage, kSources, sources),
                ElementsAre(HasSubstr("srcs is not a list of .cc files")))
        << sources;
  }
  EXPECT_THAT(Changed(kStubPackage, kSources, "srcs = ['gone.cc'],"),
              ElementsAre(HasSubstr("third_party/ltp/gone.cc: is a source of "
                                    "pkg_config and is not there")));
}

TEST(LtpOverlay, WantsTheFactsOfFcntl15) {
  EXPECT_THAT(Changed(kReadme, "closes only `fd[0]`", "closes `fd[0]`"),
              ElementsAre(HasSubstr("does not say that the parent closes")));
  EXPECT_THAT(Changed(kReadme, "re-lockable before `fd[1]` closes", "free"),
              ElementsAre(HasSubstr("does not say that in the DUP and OPEN")));
  EXPECT_THAT(Changed(kReadme, "region two stays locked", "one does"),
              ElementsAre(HasSubstr("does not say that in the FORK case")));
  EXPECT_THAT(Changed(kReadme, "fcntl15 (", "fcntl16 ("),
              ElementsAre(HasSubstr("has no entry `fcntl15 (...);`")));
  EXPECT_THAT(Changed(kReadme, ");", ")."),
              ElementsAre(HasSubstr("has no entry `fcntl15 (...);`")));
}

TEST(LtpOverlay, WantsItsFiles) {
  for (std::string_view path : {kOverlay, kStubPackage, kReadme}) {
    absl::btree_map<std::string, std::string> files = CleanTree();
    files.erase(path);
    EXPECT_THAT(Texts(files),
                ElementsAre(HasSubstr(absl::StrCat(path, ": is not there"))))
        << path;
  }
}

TEST(LtpOverlay, RefusesAFileThatDoesNotParse) {
  for (std::string_view path : {kOverlay, kStubPackage}) {
    EXPECT_THAT(
        Changed(path, ")", ""),
        ElementsAre(AllOf(HasSubstr(absl::StrCat(path, ": does not parse: ")),
                          HasSubstr("a bracket is not closed"))))
        << path;
  }
}

}  // namespace
}  // namespace dcfs
