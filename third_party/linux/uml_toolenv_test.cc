// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
// The tools a UML kernel build may reach (uml.bzl): the file named by
// UML_TOOLENV lists, one per line, `TOOL: found` or `TOOL: absent` for tools
// of the executor's image that no kernel build may use. The action that
// wrote it ran with the PATH the kernel's actions have, so a found tool is
// one a kernel build could silently depend on.
#include <cstdlib>
#include <fstream>
#include <string>
#include <vector>

#include "gmock/gmock.h"
#include "gtest/gtest.h"

namespace {

using ::testing::Each;
using ::testing::IsEmpty;
using ::testing::Not;
using ::testing::EndsWith;

TEST(UmlToolenv, NoUndeclaredHostToolIsOnThePath) {
  const char* path = std::getenv("UML_TOOLENV");
  ASSERT_NE(path, nullptr);
  std::ifstream in(path);
  ASSERT_TRUE(in) << path;
  std::vector<std::string> lines;
  for (std::string line; std::getline(in, line);) lines.push_back(line);
  ASSERT_THAT(lines, Not(IsEmpty()));
  EXPECT_THAT(lines, Each(EndsWith(": absent")));
}

}  // namespace
