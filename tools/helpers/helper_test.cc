// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
#include "tools/helpers/helper.h"

#include <cstddef>
#include <string>
#include <string_view>
#include <vector>

#include "absl/status/status.h"
#include "absl/status/status_matchers.h"
#include "absl/strings/str_cat.h"
#include "absl/strings/str_split.h"
#include "gmock/gmock.h"
#include "gtest/gtest.h"

namespace dcfs {
namespace {

using ::absl_testing::IsOkAndHolds;
using ::absl_testing::StatusIs;
using ::testing::ElementsAre;
using ::testing::FieldsAre;
using ::testing::HasSubstr;
using ::testing::IsEmpty;

Helper Named(std::string_view name, std::string_view summary = "",
             std::string_view signature = "") {
  return {.header = "a/b.h",
          .line = 1,
          .name = std::string(name),
          .signature = std::string(signature),
          .summary = std::string(summary),
          .target = "//a:b"};
}

std::vector<std::string> Found(const std::vector<Helper> &helpers,
                               std::string_view query, size_t most = 5) {
  std::vector<std::string> names;
  for (Helper &helper : FindHelpers(helpers, query, most)) {
    names.push_back(helper.name);
  }
  return names;
}

TEST(HelperTest, IsALineOfText) {
  Helper helper = {.header = "a/b.h",
                   .line = 2,
                   .name = "a::F",
                   .signature = "int F(int x)",
                   .summary = "Adds one.",
                   .target = "//a:b"};
  std::string text = FormatHelpers({{helper, Named("G")}});
  EXPECT_EQ(text,
            "a/b.h\t2\ta::F\tint F(int x)\tAdds one.\t//a:b\n"
            "a/b.h\t1\tG\t\t\t//a:b\n");
  std::vector<std::string_view> lines = absl::StrSplit(text, '\n');
  EXPECT_THAT(ParseHelper(lines[0]),
              IsOkAndHolds(FieldsAre("a/b.h", 2, "a::F", "int F(int x)",
                                     "Adds one.", "//a:b")));
  EXPECT_THAT(ParseHelper(lines[1]),
              IsOkAndHolds(FieldsAre("a/b.h", 1, "G", "", "", "//a:b")));
}

TEST(HelperTest, AnotherLineIsAnError) {
  for (std::string_view line :
       {"", "a/b.h\tx\tF\tint F()\t\t//a:b", "a/b.h\t1\tF\tint F()\t//a:b"}) {
    EXPECT_THAT(ParseHelper(line),
                StatusIs(absl::StatusCode::kInvalidArgument,
                         absl::StrCat("not a helper: ", line)));
  }
}

TEST(SearchWordsTest, AreThoseOfNamesAndOfText) {
  EXPECT_THAT(SearchWords("ReadFiles"), ElementsAre("read", "fil"));
  EXPECT_THAT(SearchWords("reading a file."), ElementsAre("read", "a", "fil"));
  EXPECT_THAT(SearchWords("read_file2"), ElementsAre("read", "file2"));
  EXPECT_THAT(SearchWords("dcfs::FDPath x"),
              ElementsAre("dcf", "fd", "path", "x"));
  EXPECT_THAT(SearchWords("directory directories process RET"),
              ElementsAre("director", "director", "process", "ret"));
  EXPECT_THAT(SearchWords("string strings"), ElementsAre("str", "str"));
  EXPECT_THAT(SearchWords("creates created hashes hash"),
              ElementsAre("creat", "creat", "hash", "hash"));
  EXPECT_THAT(SearchWords(" ,"), IsEmpty());
}

TEST(FindHelpersTest, TheNameCountsMoreThanTheSummaryAndThatMoreThanTheRest) {
  EXPECT_THAT(
      Found({Named("A", "", "int A(Path path)"), Named("B", "Makes a path."),
             Named("C"), Named("JoinPath")},
            "path"),
      ElementsAre("JoinPath", "B", "A"));
}

TEST(FindHelpersTest, ARareWordCountsMoreThanACommonOne) {
  EXPECT_THAT(
      Found({Named("ReadA"), Named("ReadB"), Named("ReadC"), Named("Mount")},
            "read mount"),
      ElementsAre("Mount", "ReadA", "ReadB", "ReadC"));
}

TEST(FindHelpersTest, MoreWordsAreBetterAndARepeatedOneIsOne) {
  std::vector<Helper> helpers = {Named("WriteFile"), Named("ReadLink"),
                                 Named("ReadFile")};
  EXPECT_THAT(Found(helpers, "read file"),
              ElementsAre("ReadFile", "WriteFile", "ReadLink"));
  EXPECT_THAT(Found(helpers, "read read read file"),
              ElementsAre("ReadFile", "WriteFile", "ReadLink"));
  EXPECT_THAT(Found(helpers, "read file", 1), ElementsAre("ReadFile"));
}

TEST(FindHelpersTest, AnArticleOrALetterFindsNothing) {
  std::vector<Helper> helpers = {Named("A", "The size of a file and its x.")};
  EXPECT_THAT(Found(helpers, "a x the of and its"), IsEmpty());
  EXPECT_THAT(Found(helpers, "the size"), ElementsAre("A"));
}

TEST(AnswerHelpersTest, ALongSummaryIsCutAtAWord) {
  constexpr size_t kAlmostTooLong = 150;
  std::string long_summary =
      absl::StrCat(std::string(kAlmostTooLong, 'x'), " y");
  std::string text = FormatHelpers(
      {{Named("Fits", long_summary),
        Named("Cut", absl::StrCat(long_summary, " fits-not z"))}});
  std::vector<std::string_view> lines =
      absl::StrSplit(text, '\n', absl::SkipEmpty());
  EXPECT_THAT(AnswerHelpers(lines, {{"header", "a/b.h"}}),
              IsOkAndHolds(absl::StrCat(
                  "Fits  a/b.h:1  //a:b\n  \n  ", long_summary,
                  "\nCut  a/b.h:1  //a:b\n  \n  ", long_summary, " ...\n")));
}

TEST(AnswerHelpersTest, SearchShowsWhatFits) {
  std::string text = FormatHelpers(
      {{Named("ReadFile", "Reads it.", "int ReadFile()"), Named("Mount")}});
  std::vector<std::string_view> lines =
      absl::StrSplit(text, '\n', absl::SkipEmpty());
  EXPECT_THAT(AnswerHelpers(lines, {{"search", "read", "a file"}}),
              IsOkAndHolds("ReadFile  a/b.h:1  //a:b\n"
                           "  int ReadFile()\n"
                           "  Reads it.\n"));
  EXPECT_THAT(AnswerHelpers(lines, {{"search", "zebra", "x"}}),
              IsOkAndHolds("no helper has a word of: zebra x\n"));
}

TEST(AnswerHelpersTest, HeaderShowsAllOfIt) {
  Helper other = Named("Other");
  other.header = "a/other.h";
  std::string text = FormatHelpers(
      {{Named("A", "", "int A()"), other, Named("B", "", "int B()")}});
  std::vector<std::string_view> lines =
      absl::StrSplit(text, '\n', absl::SkipEmpty());
  EXPECT_THAT(AnswerHelpers(lines, {{"header", "a/b.h"}}),
              IsOkAndHolds("A  a/b.h:1  //a:b\n  int A()\n"
                           "B  a/b.h:1  //a:b\n  int B()\n"));
  EXPECT_THAT(AnswerHelpers(lines, {{"header", "b.h"}}),
              StatusIs(absl::StatusCode::kNotFound,
                       "no header of the catalogue is b.h"));
}

TEST(AnswerHelpersTest, RefusesAnythingElse) {
  std::vector<std::vector<std::string>> refused = {
      {}, {"search"}, {"header"}, {"header", "a", "b"}, {"find", "a"}};
  for (const std::vector<std::string> &args : refused) {
    EXPECT_THAT(AnswerHelpers({}, args),
                StatusIs(absl::StatusCode::kInvalidArgument,
                         HasSubstr("usage: helpers search TEXT...")));
  }
  EXPECT_THAT(AnswerHelpers({{"x"}}, {{"search", "a"}}),
              StatusIs(absl::StatusCode::kInvalidArgument, "not a helper: x"));
}

}  // namespace
}  // namespace dcfs
