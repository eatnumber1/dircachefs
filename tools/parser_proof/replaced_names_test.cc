// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
// What the stubs of a proof replace is what is written down
// (replaced_names.txt, and the engine's
// bedrock/proof/stubs_replaced_names.txt): `REPLACED` names the file of the
// symbols that both the stubs and dcfs's code define (proofs.bzl, call_proof),
// `WRITTEN` the lists, by spaces, `BESIDE` what this proof replaces beside
// them, by spaces, and `MAYBE`, if it is set, what it replaces beside them
// where the code that it links has it.
#include <string>
#include <string_view>
#include <utility>
#include <vector>

#include "absl/algorithm/container.h"
#include "absl/strings/match.h"
#include "absl/strings/str_split.h"
#include "bedrock/testonly/assert_ok_and_assign.h"
#include "bedrock/testonly/files.h"
#include "gmock/gmock.h"
#include "gtest/gtest.h"
#include "tools/test_environment.h"

namespace dcfs {
namespace {

using ::testing::IsEmpty;
using ::testing::Not;
using ::testing::UnorderedElementsAreArray;

std::vector<std::string> Names(std::string_view text) {
  return absl::StrSplit(text, absl::ByAnyChar(" \n"), absl::SkipEmpty());
}

std::vector<std::string> NamesOfList(std::string_view text) {
  std::vector<std::string> names;
  for (std::string_view line : absl::StrSplit(text, '\n', absl::SkipEmpty())) {
    if (!absl::StartsWith(line, "#")) names.emplace_back(line);
  }
  return names;
}

TEST(ReplacedNamesTest, WhatTheStubsReplaceIsWrittenDown) {
  ASSERT_OK_AND_ASSIGN(std::string replaced,
                       ReadFileToString(RequiredVariable("REPLACED")));
  std::vector<std::string> written;
  for (const std::string &path : Names(RequiredVariable("WRITTEN"))) {
    ASSERT_OK_AND_ASSIGN(std::string list, ReadFileToString(path));
    for (std::string &name : NamesOfList(list)) {
      written.push_back(std::move(name));
    }
  }
  for (std::string &name : Names(RequiredVariable("BESIDE"))) {
    written.push_back(std::move(name));
  }
  EXPECT_THAT(written, Not(IsEmpty()));
  std::vector<std::string> names = Names(replaced);
  for (const std::string &maybe : Names(RequiredVariable("MAYBE"))) {
    if (!absl::c_linear_search(written, maybe)) std::erase(names, maybe);
  }
  EXPECT_THAT(names, UnorderedElementsAreArray(written));
}

}  // namespace
}  // namespace dcfs
