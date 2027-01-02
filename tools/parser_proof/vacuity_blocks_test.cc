// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
// What a harness has for its ends alone (`#ifdef VACUITY_ACCEPT`) is compiled
// into the proof itself (proofs.bzl, call_proof), so it may only check: a value
// that it chose, or an assumption, would be one of the proof.
//
// No proof: none was tried, as it is of the text of sources, which no prover of
// ours reads.
#include <cstddef>
#include <string>
#include <string_view>
#include <vector>

#include "absl/strings/ascii.h"
#include "absl/strings/match.h"
#include "absl/strings/str_split.h"
#include "bedrock/testonly/assert_ok_and_assign.h"
#include "bedrock/testonly/files.h"
#include "bedrock/testonly/test_argument.h"
#include "gmock/gmock.h"
#include "gtest/gtest.h"
#include "re2/re2.h"

namespace dcfs {
namespace {

using ::testing::IsEmpty;
using ::testing::Not;

// What the blocks of `source` do beside checks, and values made for them.
std::vector<std::string> OtherStatements(std::string source) {
  static const LazyRE2 kComment = {.pattern_ = R"(//[^\n]*)"};
  static const LazyRE2 kBlock = {
      .pattern_ = R"((?m)^#((?:el)?if[^\n]*VACUITY[^\n]*)\n([^#]*))"};
  static const LazyRE2 kWithout = {.pattern_ = R"(^ifndef|! *defined\(VACU)"};
  static const LazyRE2 kAllowed = {
      // A value is compared there, and none is assigned.
      .pattern_ = R"(\b(?:bool|constexpr)\b[^;=]*=(?:[^;=]|[=!<>]=)*;)"
                  R"(|(?:\[\[clang::nomerge\]\]\s*)?)"
                  R"((?:dcfs::)?\bCheck(?:Text)?\([^;]*\);)"
                  R"(|\bif \([^;{]*?\)\s*(?:\{|@)|[{}@])"};
  RE2::GlobalReplace(&source, *kComment, "");
  std::vector<std::string> others;
  std::string_view rest = source;
  std::string condition;
  std::string block;
  while (RE2::FindAndConsume(&rest, *kBlock, &condition, &block)) {
    // The proof has both names, so a part that wants one away is not in it.
    if (RE2::PartialMatch(condition, *kWithout)) others.push_back(condition);
    RE2::GlobalReplace(&block, *kAllowed, "@");
    RE2::GlobalReplace(&block, *kAllowed, "");
    std::string_view left = absl::StripAsciiWhitespace(block);
    if (!left.empty()) others.emplace_back(left);
    // Another condition inside, or an `#else`, whose lines are not read.
    if (!absl::StartsWith(rest, "#endif")) others.emplace_back("#if");
  }
  return others;
}

TEST(VacuityBlocksTest, OnlyANarrowedHarnessDoesMoreThanCheck) {
  std::vector<std::string> narrowed =
      absl::StrSplit(bedrock::TestArgument("narrowed"), ',');
  std::vector<std::string> harnesses =
      absl::StrSplit(bedrock::TestArgument("harnesses"), ',');
  size_t found = 0;
  for (const std::string &path : harnesses) {
    SCOPED_TRACE(path);
    ASSERT_OK_AND_ASSIGN(std::string source, bedrock::ReadFileToString(path));
    bool is_narrowed = false;
    for (const std::string &name : narrowed) {
      is_narrowed = is_narrowed || absl::EndsWith(path, name);
    }
    found += is_narrowed ? 1 : 0;
    if (is_narrowed) {
      EXPECT_THAT(OtherStatements(source), Not(IsEmpty()))
          << "fix: take it out of NARROWED_FOR_THEIR_ENDS (proofs.bzl)";
    } else {
      EXPECT_THAT(OtherStatements(source), IsEmpty())
          << "fix: move it out of the block, or add the harness to "
             "NARROWED_FOR_THEIR_ENDS (proofs.bzl)";
    }
  }
  EXPECT_EQ(found, narrowed.size());
}

}  // namespace
}  // namespace dcfs
