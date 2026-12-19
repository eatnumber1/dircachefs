// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
// The shipped dcfs binary depends dynamically on glibc and on nothing else.
//
// F1627 (russ, 2026-12-19): one dcfs binary ships, glibc linked dynamically,
// everything else static. Every shipped binary (BINARIES, generated from
// SHIPPED_BINARIES) names libc.so.6 and only glibc's libraries, whatever its
// rule says (-static-pie, -l:libc.a, a feature set in a macro); //dcfs:main
// (BINARY) requires GLIBC_ versions up to kGlibcFloor. Read with llvm-readelf.
#include <cstddef>
#include <string>
#include <string_view>
#include <vector>

#include "absl/status/statusor.h"
#include "absl/strings/match.h"
#include "absl/strings/numbers.h"
#include "absl/strings/str_cat.h"
#include "absl/strings/str_join.h"
#include "absl/strings/str_split.h"
#include "gmock/gmock.h"
#include "gtest/gtest.h"
#include "tools/command_runner.h"
#include "tools/process_runner.h"
#include "tools/test_environment.h"

namespace dcfs {
namespace {

using ::testing::Contains;
using ::testing::ElementsAre;
using ::testing::IsEmpty;

// The glibc floor: the highest GLIBC_ version the shipped binary requires.
// The one place it is written; README.md, "Building", cites kGlibcFloor. The
// test wants equality, not "at most": a lower measured value means the README
// can state a lower floor, and a higher one is a new requirement on the
// installing host that the README must state before it ships.
constexpr std::string_view kGlibcFloor = "2.38";

// The sonames of the (NEEDED) entries of llvm-readelf's --dynamic-table.
std::vector<std::string> NeededLibraries(std::string_view dynamic_table) {
  std::vector<std::string> sonames;
  for (std::string_view line : absl::StrSplit(dynamic_table, '\n')) {
    if (!absl::StrContains(line, "(NEEDED)")) continue;
    size_t open = line.find('[');
    size_t close = line.find(']', open);
    if (open == std::string_view::npos || close == std::string_view::npos) {
      continue;
    }
    sonames.emplace_back(line.substr(open + 1, close - open - 1));
  }
  return sonames;
}

// Since glibc 2.34 libpthread, libdl and librt are inside libc.so.6, so
// glibc's own libraries that dcfs names are the C and math libraries and the
// loader.
bool IsGlibcLibrary(std::string_view soname) {
  return soname == "libc.so.6" || soname == "libm.so.6" ||
         (absl::StartsWith(soname, "ld-linux-") &&
          absl::StrContains(soname, ".so."));
}

std::vector<std::string> ForeignLibraries(
    const std::vector<std::string> &sonames) {
  std::vector<std::string> foreign;
  for (const std::string &soname : sonames) {
    if (!IsGlibcLibrary(soname)) foreign.push_back(soname);
  }
  return foreign;
}

// The highest X.Y[.Z] of a name@GLIBC_X.Y[.Z] in llvm-readelf's --dyn-syms,
// compared numerically ("2.100" is above "2.38"), or "" if there is none.
std::string HighestGlibcVersion(std::string_view dyn_syms) {
  constexpr std::string_view kTag = "@GLIBC_";
  std::vector<int> highest;
  for (size_t at = dyn_syms.find(kTag); at != std::string_view::npos;
       at = dyn_syms.find(kTag, at + 1)) {
    std::string_view rest = dyn_syms.substr(at + kTag.size());
    size_t end = rest.find_first_not_of("0123456789.");
    rest = rest.substr(0, end);
    std::vector<int> version;
    for (std::string_view part : absl::StrSplit(rest, '.')) {
      int number = 0;
      if (!absl::SimpleAtoi(part, &number)) {
        version.clear();
        break;
      }
      version.push_back(number);
    }
    if (!version.empty() && version > highest) highest = version;
  }
  std::vector<std::string> parts;
  parts.reserve(highest.size());
  for (int number : highest) parts.push_back(absl::StrCat(number));
  return absl::StrJoin(parts, ".");
}

std::string Readelf(const std::string &option) {
  ProcessRunner runner("");
  absl::StatusOr<CommandResult> result = runner.Run(std::vector<std::string>{
      RequiredVariable("READELF"), option, RequiredVariable("BINARY")});
  if (!result.ok()) {
    ADD_FAILURE() << "cannot run llvm-readelf: " << result.status().ToString();
    return "";
  }
  EXPECT_EQ(result->exit_code, 0) << result->output;
  return result->output;
}

TEST(ShippedGlibc, TheBinaryNeedsOnlyGlibcLibraries) {
  std::vector<std::string> sonames =
      NeededLibraries(Readelf("--dynamic-table"));
  EXPECT_FALSE(sonames.empty()) << "the binary names no library: not dynamic";
  EXPECT_THAT(ForeignLibraries(sonames), IsEmpty())
      << "a dynamic dependency that is not glibc's; fix: link it statically";
}

TEST(ShippedGlibc, EveryShippedBinaryLinksGlibcDynamicallyAndNothingElse) {
  ProcessRunner runner("");
  int checked = 0;
  for (std::string_view binary :
       absl::StrSplit(RequiredVariable("BINARIES"), ' ', absl::SkipEmpty())) {
    absl::StatusOr<CommandResult> result = runner.Run(std::vector<std::string>{
        RequiredVariable("READELF"), "--dynamic-table", std::string(binary)});
    ASSERT_TRUE(result.ok()) << binary << ": " << result.status().ToString();
    ASSERT_EQ(result->exit_code, 0) << binary << ": " << result->output;
    std::vector<std::string> sonames = NeededLibraries(result->output);
    EXPECT_THAT(sonames, Contains("libc.so.6"))
        << binary << " does not name libc.so.6: it links a static libc";
    EXPECT_THAT(ForeignLibraries(sonames), IsEmpty())
        << binary << " has a dynamic dependency that is not glibc's";
    ++checked;
  }
  EXPECT_GT(checked, 0);
}

TEST(ShippedGlibc, TheHighestGlibcVersionIsTheFloor) {
  EXPECT_EQ(HighestGlibcVersion(Readelf("--dyn-syms")), kGlibcFloor);
}

TEST(ShippedGlibc, ASeededForeignLibraryIsFound) {
  std::vector<std::string> sonames = NeededLibraries(
      " 0x01 (NEEDED)  Shared library: [libc.so.6]\n"
      " 0x01 (NEEDED)  Shared library: [libfuse3.so.3]\n"
      " 0x01 (NEEDED)  Shared library: [ld-linux-x86-64.so.2]\n"
      " 0x0e (SONAME)  Library soname: [libx.so]\n");
  EXPECT_THAT(sonames, ElementsAre("libc.so.6", "libfuse3.so.3",
                                   "ld-linux-x86-64.so.2"));
  EXPECT_THAT(ForeignLibraries(sonames), ElementsAre("libfuse3.so.3"));
}

TEST(ShippedGlibc, ASeededNewerVersionIsTheHighest) {
  EXPECT_EQ(
      HighestGlibcVersion("1: 0 FUNC GLOBAL DEFAULT UND read@GLIBC_2.2.5 (2)\n"
                          "2: 0 FUNC GLOBAL DEFAULT UND a@GLIBC_2.38 (3)\n"
                          "3: 0 FUNC GLOBAL DEFAULT UND b@GLIBC_2.4 (4)\n"
                          "4: 0 FUNC GLOBAL DEFAULT UND c@GLIBC_2.100 (5)\n"),
      "2.100");
  EXPECT_EQ(HighestGlibcVersion("1: 0 FUNC x\n"), "");
}

}  // namespace
}  // namespace dcfs
