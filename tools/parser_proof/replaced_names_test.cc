// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
// What the stubs of a proof replace is what is written down
// (replaced_names.txt): `REPLACED` names the file of the symbols that both the
// stubs and dcfs's code define (proofs.bzl, call_proof), `WRITTEN` the list,
// and `BESIDE` what this proof replaces beside it, by spaces.
#include <string>
#include <string_view>
#include <utility>
#include <vector>

#include "absl/strings/match.h"
#include "absl/strings/str_split.h"
#include "dcfs/testonly/assert_ok_and_assign.h"
#include "dcfs/testonly/files.h"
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
  ASSERT_OK_AND_ASSIGN(std::string list,
                       ReadFileToString(RequiredVariable("WRITTEN")));
  std::vector<std::string> written = NamesOfList(list);
  for (std::string &name : Names(TestVariable("BESIDE").value_or(""))) {
    written.push_back(std::move(name));
  }
  EXPECT_THAT(written, Not(IsEmpty()));
  EXPECT_THAT(Names(replaced), UnorderedElementsAreArray(written));
}

}  // namespace
}  // namespace dcfs
