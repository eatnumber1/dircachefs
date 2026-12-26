// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
// The generated dcfs(8) page (//man:dcfs_8), read back by pandoc as plain text,
// has its sections, its options with their defaults, and nothing that pandoc
// left unrendered. The check itself is tried on canned pages first.
#include <string>
#include <string_view>
#include <vector>

#include "absl/container/flat_hash_set.h"
#include "absl/strings/match.h"
#include "absl/strings/str_cat.h"
#include "absl/strings/str_replace.h"
#include "absl/strings/str_split.h"
#include "bedrock/testonly/assert_ok_and_assign.h"
#include "gmock/gmock.h"
#include "gtest/gtest.h"
#include "re2/re2.h"
#include "tools/script_test.h"

namespace dcfs {
namespace {

using ::testing::ElementsAre;
using ::testing::IsEmpty;

constexpr std::string_view kSections[] = {
    "NAME",
    "SYNOPSIS",
    "OPTIONS",
    "FLAGS",
    "EXAMPLE",
    "THE BIND FORM AND THE NATIVE BIND RECIPE",
    "RUNNING UNDER SYSTEMD",
    "EXPORTING OVER NFS",
    "SHUTDOWN, CRASHES AND RESTARTS",
    "CHECKING A DCFS FILESYSTEM",
    "LIMITATIONS",
    "SEE ALSO",
};

// The logging flags and the options of the mount.dcfs wrapper, with the default
// where the page must state it.
constexpr std::string_view kTexts[] = {
    "dcfs.stderrthreshold",   "dcfs.v",
    "dcfs.context",           "dcfs.cache_db (required)",
    "dcfs.ro (default: off)", "dcfs.foreground (default: off)",
};

// What is wrong with `page`, nothing if it is good.
std::vector<std::string> Problems(std::string_view page) {
  std::vector<std::string> problems;
  absl::flat_hash_set<std::string_view> lines = absl::StrSplit(page, '\n');
  for (std::string_view section : kSections) {
    if (!lines.contains(section)) {
      problems.push_back(absl::StrCat("no section ", section));
    }
  }
  for (std::string_view text : kTexts) {
    if (!absl::StrContains(page, text)) {
      problems.push_back(absl::StrCat("nowhere says ", text));
    }
  }
  if (absl::StrContains(page, '|')) problems.emplace_back("has a table's |");
  if (absl::StrContains(page, "<?")) problems.emplace_back("has a raw <?");
  // Dashes, or the box-drawing characters pandoc rules a table with.
  if (RE2::PartialMatch(page, R"((?m)^[-+\x{2500}\x{2550} ]{10,}$)")) {
    problems.emplace_back("has a table's rule");
  }
  return problems;
}

constexpr std::string_view kGoodPage = R"(NAME
SYNOPSIS
OPTIONS
  dcfs.cache_db (required)
  dcfs.ro (default: off)
  dcfs.foreground (default: off)
  dcfs.context (default: (none))
FLAGS
  dcfs.stderrthreshold (default WARNING): ...
  dcfs.v (default 0): ...
EXAMPLE
THE BIND FORM AND THE NATIVE BIND RECIPE
RUNNING UNDER SYSTEMD
EXPORTING OVER NFS
SHUTDOWN, CRASHES AND RESTARTS
CHECKING A DCFS FILESYSTEM
LIMITATIONS
SEE ALSO
)";

TEST(ManPageTest, ACompletePageHasNoProblem) {
  EXPECT_THAT(Problems(kGoodPage), IsEmpty());
}

TEST(ManPageTest, AMissingSectionIsAProblem) {
  EXPECT_THAT(Problems(absl::StrReplaceAll(kGoodPage, {{"LIMITATIONS\n", ""}})),
              ElementsAre("no section LIMITATIONS"));
}

TEST(ManPageTest, AMissingFlagOrDefaultIsAProblem) {
  EXPECT_THAT(
      Problems(absl::StrReplaceAll(kGoodPage, {{"dcfs.v (default 0)", ""}})),
      ElementsAre("nowhere says dcfs.v"));
  EXPECT_THAT(Problems(absl::StrReplaceAll(
                  kGoodPage, {{"dcfs.ro (default: off)", "dcfs.ro"}})),
              ElementsAre("nowhere says dcfs.ro (default: off)"));
}

TEST(ManPageTest, AnythingUnrenderedIsAProblem) {
  EXPECT_THAT(Problems(absl::StrCat(kGoodPage, "a | b\n")),
              ElementsAre("has a table's |"));
  EXPECT_THAT(Problems(absl::StrCat(kGoodPage, "<?x?>\n")),
              ElementsAre("has a raw <?"));
  EXPECT_THAT(Problems(absl::StrCat(kGoodPage, "  -----  -----\n")),
              ElementsAre("has a table's rule"));
  EXPECT_THAT(Problems(absl::StrCat(kGoodPage,
                                    "\u2500\u2500\u2500\u2500\u2500"
                                    "\u2500\u2500\u2500\u2500\u2500"
                                    "\n")),
              ElementsAre("has a table's rule"));
}

TEST(ManPageTest, TheGeneratedPageHasNoProblem) {
  ASSERT_OK_AND_ASSIGN(std::string page,
                       ScriptReadFile(ScriptPathFromEnv("PAGE")));
  EXPECT_THAT(Problems(page), IsEmpty());
}

}  // namespace
}  // namespace dcfs
