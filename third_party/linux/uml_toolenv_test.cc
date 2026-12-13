// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
// The tools a UML kernel build may reach (uml.bzl). The file named by
// UML_TOOLENV was written by an action with the PATH the kernel's actions
// have. Its `used TOOL PATH` lines say where each tool the build runs
// resolves to: it must be a declared input (a path under external/), not a
// file of the executor's image. Its `absent TOOL found|absent` lines say
// whether a tool the build must not reach is on the PATH. Its `path DIR`
// lines are the entries of that PATH, resolved: each must be a declared
// input. Its `loaded EXE OBJECT` lines are the objects ld.so loaded for the
// clang and ld.lld the build runs (LD_DEBUG=libs): glibc's own come from the
// host (below), the rest must be declared inputs, because when a library of
// clang's lib/ is missing from the action's inputs ld.so falls back to the
// image's directories without a word.
#include <cstdlib>
#include <fstream>
#include <string>
#include <vector>

#include "absl/strings/match.h"
#include "absl/strings/str_cat.h"
#include "absl/strings/str_split.h"
#include "gmock/gmock.h"
#include "gtest/gtest.h"

namespace {

using ::testing::IsEmpty;
using ::testing::Not;

std::vector<std::string> Lines() {
  const char *path = std::getenv("UML_TOOLENV");
  EXPECT_NE(path, nullptr);
  std::ifstream in(path);
  EXPECT_TRUE(in) << path;
  std::vector<std::string> lines;
  for (std::string line; std::getline(in, line);) lines.push_back(line);
  return lines;
}

TEST(UmlToolenv, EveryToolTheBuildRunsIsADeclaredInput) {
  std::vector<std::string> undeclared;
  int used = 0;
  for (const std::string &line : Lines()) {
    if (!absl::StartsWith(line, "used ")) continue;
    ++used;
    if (!absl::StrContains(line, "/external/")) undeclared.push_back(line);
  }
  EXPECT_GT(used, 0);
  EXPECT_THAT(undeclared, IsEmpty());
}

TEST(UmlToolenv, ThePathHoldsOnlyDeclaredDirectories) {
  std::vector<std::string> outside;
  int entries = 0;
  for (const std::string &line : Lines()) {
    if (!absl::StartsWith(line, "path ")) continue;
    ++entries;
    if (!absl::StrContains(line, "/external/")) outside.push_back(line);
  }
  EXPECT_GT(entries, 0);
  EXPECT_THAT(outside, IsEmpty());
}

// glibc's own objects: the host's, because the dynamic loader that starts
// clang and lld is the host's and glibc is one version (the loader, libc,
// libm and the libraries it merged or still ships: libdl, libpthread, librt).
bool IsGlibc(const std::string &object) {
  for (const char *base : {"ld-linux-x86-64.so.2", "libc.so.6", "libm.so.6",
                           "libdl.so.2", "libpthread.so.0", "librt.so.1"}) {
    if (absl::EndsWith(object, absl::StrCat("/", base))) return true;
  }
  return false;
}

TEST(UmlToolenv, EveryObjectClangAndLldLoadIsDeclared) {
  std::vector<std::string> outside;
  int loaded = 0;
  for (const std::string &line : Lines()) {
    if (!absl::StartsWith(line, "loaded ")) continue;
    ++loaded;
    const std::string object = line.substr(line.rfind(' ') + 1);
    if (!IsGlibc(object) && !absl::StrContains(object, "/external/"))
      outside.push_back(line);
  }
  EXPECT_GT(loaded, 0);
  EXPECT_THAT(outside, IsEmpty());
}

TEST(UmlToolenv, NoUndeclaredHostToolIsOnThePath) {
  std::vector<std::string> found;
  int checked = 0;
  for (const std::string &line : Lines()) {
    if (!absl::StartsWith(line, "absent ")) continue;
    ++checked;
    if (absl::EndsWith(line, " found")) found.push_back(line);
  }
  EXPECT_GT(checked, 0);
  EXPECT_THAT(found, IsEmpty());
}

}  // namespace
