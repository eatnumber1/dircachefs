// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
#include "tools/fuse_extract/inputs.h"

#include <string>
#include <vector>

#include "absl/status/status.h"
#include "absl/status/status_matchers.h"
#include "absl/status/statusor.h"
#include "absl/strings/str_cat.h"
#include "gmock/gmock.h"
#include "gtest/gtest.h"

namespace dcfs {
namespace {

using ::absl_testing::IsOkAndHolds;
using ::absl_testing::StatusIs;
using ::testing::ElementsAre;

TEST(ListLinesTest, SkipsBlankLinesAndCommentsAndStrips) {
  EXPECT_THAT(ListLines("# the files\n\n fs/fuse/dir.c \nfs/fuse/file.c\n"),
              ElementsAre("fs/fuse/dir.c", "fs/fuse/file.c"));
}

constexpr char kLog[] =
    "make[2]: Entering directory '/b'\n"
    "  clang -Wp,-MMD,fs/fuse/.file.o.d -nostdinc -I/s/include -D__KERNEL__ "
    "-DKBUILD_BASENAME='\"file\"' -c -o fs/fuse/file.o /s/fs/fuse/file.c\n"
    "  clang -Wp,-MMD,fs/fuse/.readdir.o.d -nostdinc -I/s/include -D__KERNEL__ "
    "-DKBUILD_MODFILE='\"fs/fuse/fuse\"' -Os -c -o fs/fuse/readdir.o "
    "/s/fs/fuse/readdir.c\n"
    "it's not a command\n";

TEST(CompileArgumentsTest, GivesTheCommandOfTheFileWithoutWhatItDrops) {
  EXPECT_THAT(
      CompileArguments(kLog, "fs/fuse/readdir.c"),
      IsOkAndHolds(ElementsAre("-nostdinc", "-I/s/include", "-D__KERNEL__",
                               "-DKBUILD_MODFILE=\"fs/fuse/fuse\"", "-Os")));
}

TEST(CompileArgumentsTest, EachFileHasItsOwnCommand) {
  EXPECT_THAT(
      CompileArguments(kLog, "fs/fuse/file.c"),
      IsOkAndHolds(ElementsAre("-nostdinc", "-I/s/include", "-D__KERNEL__",
                               "-DKBUILD_BASENAME=\"file\"")));
}

// A command line as `make V=1` prints it, `clang ` and then WORDS and the
// source, and the arguments the extractor gets from it.
absl::StatusOr<std::vector<std::string>> ArgumentsOf(const std::string &words) {
  return CompileArguments(absl::StrCat("clang ", words, " /s/fs/fuse/x.c\n"),
                          "fs/fuse/x.c");
}

TEST(CompileArgumentsTest, AQuoteOrABackslashKeepsWhatItQuotesInOneWord) {
  EXPECT_THAT(
      ArgumentsOf(
          R"(-DA=a\ b -DB="x \"y\" \$z" -DC='p q' -DD="a\nb" -DE="a\\b")"),
      IsOkAndHolds(ElementsAre("-DA=a b", "-DB=x \"y\" $z", "-DC=p q",
                               "-DD=a\\nb", "-DE=a\\b")));
}

TEST(CompileArgumentsTest, ALineWithAQuoteThatIsNotClosedIsNotACommand) {
  EXPECT_THAT(ArgumentsOf("-DA=\"b"), StatusIs(absl::StatusCode::kNotFound));
  EXPECT_THAT(ArgumentsOf("-DA=\"b\\"), StatusIs(absl::StatusCode::kNotFound));
}

TEST(CompileArgumentsTest, ABackslashThatEndsTheLineQuotesNothing) {
  EXPECT_THAT(CompileArguments("clang -DA=b\\\n", "fs/fuse/x.c"),
              StatusIs(absl::StatusCode::kNotFound));
  EXPECT_THAT(CompileArguments("clang -DA=\"b\\\n", "fs/fuse/x.c"),
              StatusIs(absl::StatusCode::kNotFound));
}

TEST(CompileArgumentsTest, TwoCommandsForOneFileAreRefused) {
  EXPECT_THAT(CompileArguments("clang -DA -c -o a.o /s/fs/fuse/x.c\n"
                               "clang -DB -c -o a.o /s/fs/fuse/x.c\n",
                               "fs/fuse/x.c"),
              StatusIs(absl::StatusCode::kFailedPrecondition));
}

TEST(CompileArgumentsTest, ALineThatIsNotTheClangCompilerIsNotACommand) {
  EXPECT_THAT(CompileArguments("gcc -c -o a /s/fs/fuse/x.c\n", "fs/fuse/x.c"),
              StatusIs(absl::StatusCode::kNotFound));
}

TEST(CompileArgumentsTest, AFileWithNoCommandIsNotFound) {
  EXPECT_THAT(CompileArguments(kLog, "fs/fuse/dir.c"),
              StatusIs(absl::StatusCode::kNotFound));
}

constexpr char kNotBuilt[] = " | not built in this config";

TEST(SplitUnitsTest, EveryFileIsAnalysedOrExcludedAndTheTwoAreDisjoint) {
  absl::StatusOr<UnitSplit> split =
      SplitUnits({"fs/fuse/file.c", "fs/fuse/cuse.c", "fs/fuse/readdir.c"},
                 {absl::StrCat("fs/fuse/cuse.c", kNotBuilt)}, kLog);
  ASSERT_THAT(split, absl_testing::IsOk());
  EXPECT_THAT(split->analysed,
              ElementsAre("fs/fuse/file.c", "fs/fuse/readdir.c"));
  EXPECT_THAT(split->excluded, ElementsAre("fs/fuse/cuse.c"));
}

TEST(SplitUnitsTest, EveryFileNeitherBuiltNorListedIsNamedInTheFailure) {
  absl::StatusOr<UnitSplit> split = SplitUnits(
      {"fs/fuse/file.c", "fs/fuse/dax.c", "fs/fuse/cuse.c"}, {}, kLog);
  EXPECT_THAT(split, StatusIs(absl::StatusCode::kFailedPrecondition,
                              testing::HasSubstr("fs/fuse/dax.c, "
                                                 "fs/fuse/cuse.c")));
}

TEST(SplitUnitsTest, AnExcludedFileThatWasBuiltIsRefused) {
  EXPECT_THAT(SplitUnits({"fs/fuse/file.c"},
                         {absl::StrCat("fs/fuse/file.c", kNotBuilt)}, kLog),
              StatusIs(absl::StatusCode::kFailedPrecondition,
                       testing::HasSubstr("fs/fuse/file.c")));
}

TEST(SplitUnitsTest, AnExcludedFileThatIsNotInTheTreeIsRefused) {
  EXPECT_THAT(SplitUnits({"fs/fuse/file.c"},
                         {absl::StrCat("fs/fuse/gone.c", kNotBuilt)}, kLog),
              StatusIs(absl::StatusCode::kFailedPrecondition,
                       testing::HasSubstr("fs/fuse/gone.c")));
}

TEST(SplitUnitsTest, ALineWithNoReasonIsRefused) {
  EXPECT_THAT(SplitUnits({"fs/fuse/cuse.c"}, {"fs/fuse/cuse.c"}, kLog),
              StatusIs(absl::StatusCode::kInvalidArgument));
}

TEST(SplitUnitsTest, AFileWithTwoCompileCommandsIsRefused) {
  EXPECT_THAT(SplitUnits({"fs/fuse/x.c"}, {},
                         "clang -DA -c -o a.o /s/fs/fuse/x.c\n"
                         "clang -DB -c -o a.o /s/fs/fuse/x.c\n"),
              StatusIs(absl::StatusCode::kFailedPrecondition,
                       testing::HasSubstr("two compile commands")));
}

TEST(SplitUnitsTest, AReasonOtherThanNotBuiltIsRefused) {
  EXPECT_THAT(
      SplitUnits({"fs/fuse/cuse.c"}, {"fs/fuse/cuse.c | too hard"}, kLog),
      StatusIs(absl::StatusCode::kInvalidArgument,
               testing::HasSubstr("too hard")));
}

}  // namespace
}  // namespace dcfs
