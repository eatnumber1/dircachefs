// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
#include "tools/dedup/similar_functions.h"

#include <cstddef>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

#include "absl/status/status.h"
#include "absl/status/status_matchers.h"
#include "absl/strings/str_cat.h"
#include "absl/strings/str_split.h"
#include "bedrock/testonly/assert_ok_and_assign.h"
#include "gmock/gmock.h"
#include "gtest/gtest.h"
#include "tools/script_test.h"

namespace dcfs {
namespace {

using ::absl_testing::IsOk;
using ::absl_testing::IsOkAndHolds;
using ::absl_testing::StatusIs;
using ::testing::ElementsAre;
using ::testing::FieldsAre;
using ::testing::HasSubstr;
using ::testing::IsEmpty;
using ::testing::SizeIs;

constexpr int kFirstLine = 3;
constexpr int kLastLine = 9;

FunctionTokens Function(std::string_view name, std::string_view tokens) {
  return {.path = absl::StrCat("a/", name, ".cc"),
          .first_line = kFirstLine,
          .last_line = kLastLine,
          .name = std::string(name),
          .tokens = absl::StrSplit(tokens, ' ', absl::SkipEmpty())};
}

// Twenty tokens, no two runs of them the same.
constexpr std::string_view kCopied = "a b c d e f g h i j k l m n o p q r s t";
constexpr SimilarityLimits kNoLimit = {.fewest_tokens = 0, .least_percent = 0};

TEST(SimilarPairsTest, ACopyIsWhollyTheSame) {
  std::vector<FunctionTokens> functions = {Function("one", kCopied),
                                           Function("two", kCopied)};
  std::vector<SimilarPair> pairs = SimilarPairs(functions, kNoLimit);
  ASSERT_THAT(pairs, SizeIs(1));
  EXPECT_EQ(pairs[0].first, 0);
  EXPECT_EQ(pairs[0].second, 1);
  EXPECT_EQ(pairs[0].shared, pairs[0].smaller);
}

TEST(SimilarPairsTest, FindsACopiedRunWhateverIsAroundIt) {
  // The shortest run a fingerprint is sure of (the header's comment).
  constexpr std::string_view kRun = "a b c d e f g h i j k l m n";
  constexpr size_t kRunTokens = 14;
  static_assert(kGram + kWindow - 1 == kRunTokens);
  constexpr int kSurroundings = 100;
  for (int i = 0; i < kSurroundings; ++i) {
    std::vector<FunctionTokens> functions = {
        Function("one", absl::StrCat("x", i, " ", kRun, " x", i)),
        Function("two", absl::StrCat("y", i, " ", kRun, " y", i))};
    EXPECT_THAT(SimilarPairs(functions, kNoLimit), SizeIs(1)) << i;
  }
  // Nothing around it.
  EXPECT_THAT(
      SimilarPairs({{Function("one", kRun), Function("two", kRun)}}, kNoLimit),
      SizeIs(1));
}

TEST(SimilarPairsTest, AFunctionThatRepeatsItselfIsAsLongAsItsText) {
  constexpr std::string_view kCall = "a ( b , c ) ; ";
  std::string other = absl::StrCat(kCall, kCall, kCall, kCopied);
  // One that is copied whole; then a little shorter than the other, as long,
  // longer, much longer.
  for (auto [times, pairs] :
       {std::pair(3, 1), {5, 0}, {6, 0}, {10, 0}, {40, 0}}) {
    std::string repeated;
    for (int i = 0; i < times; ++i) absl::StrAppend(&repeated, kCall);
    EXPECT_THAT(SimilarPairs({{Function("repeated", repeated),
                               Function("other", other)}},
                             {.fewest_tokens = 0, .least_percent = 60}),
                SizeIs(pairs))
        << times;
  }
}

TEST(SimilarPairsTest, FindsAFunctionCopiedIntoALargerOne) {
  std::vector<FunctionTokens> functions = {
      Function("small", kCopied),
      Function("large", absl::StrCat("1 2 3 4 5 6 7 8 9 10 11 12 13 14 15 16 ",
                                     kCopied, " 17 18 19 20 21 22 23 24 25"))};
  EXPECT_THAT(
      SimilarPairs(functions, {.fewest_tokens = 0, .least_percent = 70}),
      SizeIs(1));
}

TEST(SimilarPairsTest, UnrelatedFunctionsAreNoPair) {
  EXPECT_THAT(SimilarPairs({{Function("one", kCopied),
                             Function("two", "1 2 3 4 5 6 7 8 9 10 11")}},
                           kNoLimit),
              IsEmpty());
}

TEST(SimilarPairsTest, AFunctionShorterThanAWindowIsCompared) {
  std::vector<FunctionTokens> functions = {
      Function("one", "a b c d e f g h i j k"),
      Function("two", "a b c d e f g h i j k"),
      Function("three", "a b c d e f g h i"),
      Function("four", "a b c d e f g h i")};
  EXPECT_THAT(SimilarPairs(functions, kNoLimit),
              ElementsAre(FieldsAre(0, 1, 1, 1)));
}

TEST(SimilarPairsTest, KeepsTheLimits) {
  std::vector<FunctionTokens> functions = {
      Function("one", kCopied), Function("two", kCopied),
      Function("part", "a b c d e f g h i j k l m n 1 2 3 4 5 6")};
  EXPECT_THAT(SimilarPairs(functions, kNoLimit), SizeIs(3));
  EXPECT_THAT(
      SimilarPairs(functions, {.fewest_tokens = 20, .least_percent = 100}),
      SizeIs(1));
  EXPECT_THAT(
      SimilarPairs(functions, {.fewest_tokens = 21, .least_percent = 0}),
      IsEmpty());
}

TEST(SimilarPairsTest, TheLongestCopyIsFirst) {
  std::vector<FunctionTokens> functions = {
      Function("short", "1 2 3 4 5 6 7 8 9 10 11 12"),
      Function("long", kCopied),
      Function("short2", "1 2 3 4 5 6 7 8 9 10 11 12"),
      Function("long2", kCopied)};
  std::vector<SimilarPair> pairs = SimilarPairs(functions, kNoLimit);
  ASSERT_THAT(pairs, SizeIs(2));
  EXPECT_EQ(pairs[0].first, 1);
  EXPECT_EQ(pairs[1].first, 0);
}

TEST(FormatFamiliesTest, FunctionsThatPairsJoinAreOneFamily) {
  std::vector<FunctionTokens> functions = {
      Function("f0", "{ }"), Function("f1", "{ }"), Function("f2", "{ }"),
      Function("f3", "{ }"), Function("f4", "{ }"), Function("f5", "{ }")};
  constexpr size_t kShared = 3;
  constexpr size_t kSmaller = 4;
  auto pair = [](size_t first, size_t second) {
    return SimilarPair{.first = first,
                       .second = second,
                       .shared = kShared,
                       .smaller = kSmaller};
  };
  EXPECT_EQ(FormatFamilies(functions, {{pair(1, 5), pair(0, 4), pair(2, 4)}}),
            "Families of similar functions: 2, of 3 pairs\n"
            "\n2 functions, two of them 75% the same\n"
            "  a/f1.cc:3-9 f1 (2 tokens)\n"
            "  a/f5.cc:3-9 f5 (2 tokens)\n"
            "\n3 functions, two of them 75% the same\n"
            "  a/f0.cc:3-9 f0 (2 tokens)\n"
            "  a/f2.cc:3-9 f2 (2 tokens)\n"
            "  a/f4.cc:3-9 f4 (2 tokens)\n");
}

TEST(FunctionsTextTest, ReadsWhatItWrites) {
  std::vector<FunctionTokens> functions = {Function("one", "{ return ID ; }"),
                                           Function("two", "{ }")};
  EXPECT_THAT(ParseFunctions(FormatFunctions(functions)),
              IsOkAndHolds(ElementsAre(
                  FieldsAre("a/one.cc", kFirstLine, kLastLine, "one",
                            ElementsAre("{", "return", "ID", ";", "}")),
                  FieldsAre("a/two.cc", kFirstLine, kLastLine, "two",
                            ElementsAre("{", "}")))));
}

TEST(FunctionsTextTest, OtherTextIsAnError) {
  for (std::string_view line :
       {"a.cc", "a.cc\t1\t2\tf", "a.cc\tx\t2\tf\t{ }", "a.cc\t1\tx\tf\t{ }"}) {
    EXPECT_THAT(ParseFunctions(line),
                StatusIs(absl::StatusCode::kInvalidArgument))
        << line;
  }
}

TEST(SimilarFunctionsProgramTest, ReportsEachPairOnce) {
  ASSERT_OK_AND_ASSIGN(std::string directory, ScriptNewDirectory("report"));
  std::string one = absl::StrCat(directory, "/one");
  std::string two = absl::StrCat(directory, "/two");
  std::string out = absl::StrCat(directory, "/out");
  // Both sources include the header that defines the first function.
  FunctionTokens shared = Function("one", kCopied);
  ASSERT_THAT(ScriptWriteFile(one, FormatFunctions({{shared}})), IsOk());
  ASSERT_THAT(ScriptWriteFile(
                  two, FormatFunctions({{Function("two", kCopied), shared}})),
              IsOk());
  std::string program = ScriptPathFromEnv("SIMILAR_FUNCTIONS");
  EXPECT_THAT(RunScript(program, {out, "0", "50", one, two}),
              IsOkAndHolds(FieldsAre(0, "")));
  EXPECT_THAT(ScriptReadFile(out),
              IsOkAndHolds("Families of similar functions: 1, of 1 pairs\n"
                           "\n2 functions, two of them 100% the same\n"
                           "  a/one.cc:3-9 one (20 tokens)\n"
                           "  a/two.cc:3-9 two (20 tokens)\n"));

  EXPECT_THAT(RunScript(program, {out, "0"}),
              IsOkAndHolds(FieldsAre(1, HasSubstr("usage: "))));
  EXPECT_THAT(RunScript(program, {out, "0", "50"}),
              IsOkAndHolds(FieldsAre(1, HasSubstr("usage: "))));
  EXPECT_THAT(RunScript(program, {out, "x", "50", one}),
              IsOkAndHolds(FieldsAre(1, HasSubstr("usage: "))));
  EXPECT_THAT(RunScript(program, {out, "0", "x", one}),
              IsOkAndHolds(FieldsAre(1, HasSubstr("usage: "))));
  EXPECT_THAT(RunScript(program, {out, "0", "50", directory}),
              IsOkAndHolds(FieldsAre(1, HasSubstr(directory))));
  EXPECT_THAT(RunScript(program, {out, "0", "50", "/no/such/file"}),
              IsOkAndHolds(FieldsAre(1, HasSubstr("/no/such/file"))));
  EXPECT_THAT(RunScript(program, {out, "0", "50", out}),
              IsOkAndHolds(FieldsAre(1, HasSubstr("not a function"))));
}

}  // namespace
}  // namespace dcfs
