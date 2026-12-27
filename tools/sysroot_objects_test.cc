// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
// No sysroot object that defines a global or weak symbol, beyond the startfile
// symbols listed, is linked into a shipped binary (F1627): the global symbols
// that the sysroot's objects and archives define (nm of the toolchain's
// sysroot/usr/lib/x86_64-linux-gnu) and a shipped binary (BINARIES) defines
// are tools/sysroot_objects.txt (EXPECTED), which docs/licenses.md accounts
// for. It compares names, so an object with no global symbol (crtn.o) is not
// seen: that rests on the linker trace of 2026-12-19 (`bazel build //dcfs:main
// --linkopt=-Wl,--trace`). __dso_handle is not counted: LLVM's
// clang_rt.crtbegin.o supplies it.
#include <cstddef>
#include <iterator>
#include <string>
#include <string_view>
#include <vector>

#include "absl/algorithm/container.h"
#include "absl/container/btree_set.h"
#include "absl/status/statusor.h"
#include "absl/strings/match.h"
#include "absl/strings/str_cat.h"
#include "absl/strings/str_join.h"
#include "absl/strings/str_split.h"
#include "bedrock/testonly/files.h"
#include "gmock/gmock.h"
#include "gtest/gtest.h"
#include "tools/test_environment.h"
#include "weakens/command_runner.h"
#include "weakens/process_runner.h"

namespace dcfs {
namespace {

using ::testing::IsEmpty;

constexpr std::string_view kSuppliedByLlvmToo = "__dso_handle";

// The names of `nm -P --defined-only` output whose type letter passes
// `wanted`; archive member headers (ending in ':') are skipped.
template <typename Wanted>
absl::btree_set<std::string> DefinedSymbols(std::string_view nm_output,
                                            Wanted wanted) {
  absl::btree_set<std::string> names;
  for (std::string_view line : absl::StrSplit(nm_output, '\n')) {
    if (line.empty() || line.back() == ':') continue;
    std::vector<std::string_view> fields =
        absl::StrSplit(line, ' ', absl::SkipEmpty());
    if (fields.size() < 2 || fields[1].size() != 1) continue;
    if (wanted(fields[1][0]) && fields[0] != kSuppliedByLlvmToo) {
      names.emplace(fields[0]);
    }
  }
  return names;
}

bool IsGlobalDefinition(char type) {
  return type >= 'A' && type <= 'Z' && type != 'U';
}

bool IsDefinition(char type) {
  return type != 'U' && type != 'w' && type != 'v';
}

std::string Nm(const std::string &path) {
  ProcessRunner runner("");
  absl::StatusOr<CommandResult> result = runner.Run(std::vector<std::string>{
      RequiredVariable("NM"), "-P", "--defined-only", path});
  if (!result.ok() || result->exit_code != 0) {
    ADD_FAILURE() << "llvm-nm of " << path << " failed: "
                  << (result.ok() ? result->output
                                  : result.status().ToString());
    return "";
  }
  return result->output;
}

absl::btree_set<std::string> SysrootSymbols() {
  // The sysroot is a sibling of llvm-nm's bin/ in the toolchain repository.
  std::string nm = RequiredVariable("NM");
  std::string repository = nm.substr(0, nm.rfind("/bin/"));
  std::string directory =
      absl::StrCat(repository, "/sysroot/usr/lib/x86_64-linux-gnu");
  absl::StatusOr<std::vector<std::string>> names = ListDirectory(directory);
  EXPECT_TRUE(names.ok()) << names.status().ToString();
  absl::btree_set<std::string> symbols;
  size_t files = 0;
  for (const std::string &name : names.value_or(std::vector<std::string>())) {
    if (!absl::EndsWith(name, ".a") && !absl::EndsWith(name, ".o")) continue;
    std::string path = absl::StrCat(directory, "/", name);
    absl::StatusOr<std::string> contents = ReadFileToString(path);
    if (!contents.ok()) {
      ADD_FAILURE() << contents.status().ToString();
      continue;
    }
    // libm.a and libmvec.a are linker scripts, not archives.
    if (!absl::StartsWith(*contents, "!<arch>\n") &&
        !absl::StartsWith(*contents,
                          "\x7f"
                          "ELF")) {
      continue;
    }
    ++files;
    absl::btree_set<std::string> defined =
        DefinedSymbols(Nm(path), IsGlobalDefinition);
    symbols.insert(defined.begin(), defined.end());
  }
  EXPECT_GT(files, 10u) << "no sysroot archives in " << directory;
  return symbols;
}

absl::btree_set<std::string> ExpectedSymbols() {
  absl::StatusOr<std::string> text =
      ReadFileToString(RequiredVariable("EXPECTED"));
  EXPECT_TRUE(text.ok()) << text.status().ToString();
  absl::btree_set<std::string> symbols;
  for (std::string_view line :
       absl::StrSplit(text.value_or(""), '\n', absl::SkipEmpty())) {
    if (!absl::StartsWith(line, "#")) symbols.emplace(line);
  }
  return symbols;
}

TEST(SysrootObjects,
     EveryShippedBinaryLinksOnlyTheListedGlibcStartfileSymbols) {
  absl::btree_set<std::string> sysroot = SysrootSymbols();
  absl::btree_set<std::string> expected = ExpectedSymbols();
  EXPECT_FALSE(expected.empty());
  int checked = 0;
  for (std::string_view binary :
       absl::StrSplit(RequiredVariable("BINARIES"), ' ', absl::SkipEmpty())) {
    absl::btree_set<std::string> linked;
    for (const std::string &symbol :
         DefinedSymbols(Nm(std::string(binary)), IsDefinition)) {
      if (sysroot.contains(symbol)) linked.insert(symbol);
    }
    std::vector<std::string> unexpected;
    absl::c_set_difference(linked, expected, std::back_inserter(unexpected));
    std::vector<std::string> missing;
    absl::c_set_difference(expected, linked, std::back_inserter(missing));
    EXPECT_THAT(unexpected, IsEmpty())
        << binary << " defines symbols of the sysroot that the list lacks: "
        << absl::StrJoin(unexpected, " ") << "; fix: account for the object in "
        << "docs/licenses.md, then add them to tools/sysroot_objects.txt";
    EXPECT_THAT(missing, IsEmpty())
        << binary << " no longer defines " << absl::StrJoin(missing, " ")
        << "; fix: delete them from tools/sysroot_objects.txt";
    ++checked;
  }
  EXPECT_GT(checked, 0);
}

TEST(SysrootObjects, ASeededArchiveMemberIsSeen) {
  // atexit is a member of libc_nonshared.a: nm prints the member header and
  // its symbols, and only a global definition counts.
  absl::btree_set<std::string> symbols = DefinedSymbols(
      "libc_nonshared.a[atexit.oS]:\natexit T 0 1b\nlocal t 0 1\nnotyet U\n",
      IsGlobalDefinition);
  EXPECT_THAT(symbols, ::testing::ElementsAre("atexit"));
}

}  // namespace
}  // namespace dcfs
