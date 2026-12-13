// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
// The tools a UML kernel build may reach (uml.bzl). The file named by
// UML_TOOLENV was written by an action with the PATH the kernel's actions
// have. Its `used TOOL PATH` lines say where each tool the build runs
// resolves to: it must be a declared input (a path under external/), not a
// file of the executor's image. Its `absent TOOL found|absent` lines say
// whether a tool the build must not reach is on the PATH.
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
