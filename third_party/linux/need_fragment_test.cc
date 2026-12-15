// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
// The need-to-fragment generator and its check (need_fragment.h), over small
// tables, and over the real table against the User-Mode Linux kernel's own
// fragments.
#include "third_party/linux/need_fragment.h"

#include <fcntl.h>

#include <string>
#include <string_view>
#include <utility>
#include <vector>

#include "absl/container/flat_hash_map.h"
#include "absl/status/status.h"
#include "absl/status/status_matchers.h"
#include "absl/status/statusor.h"
#include "absl/strings/str_cat.h"
#include "absl/strings/str_split.h"
#include "dcfs/fd.h"
#include "dcfs/subprocess.h"
#include "dcfs/syscalls.h"
#include "dcfs/testonly/assert_ok_and_assign.h"
#include "gmock/gmock.h"
#include "gtest/gtest.h"
#include "tools/environment.h"

namespace dcfs::need_fragment {
namespace {

using ::absl_testing::StatusIs;
using ::testing::ElementsAre;
using ::testing::HasSubstr;
using ::testing::IsEmpty;
using ::testing::Pair;
using ::testing::UnorderedElementsAre;

Setting Y(std::string name) { return {.name = std::move(name), .value = 'y'}; }
Setting M(std::string name) { return {.name = std::move(name), .value = 'm'}; }

constexpr std::string_view kTable = R"(# A comment, then an empty line.

baseline | CONFIG_A=y CONFIG_B=y | the base
module_x | CONFIG_C=y CONFIG_INET=y | a module
module_y | CONFIG_C=y CONFIG_D=y | shares C with module_x
other | CONFIG_INET=y | a need of a bool symbol that module_x also lists
free | not a kernel option: a property of the machine | nothing
)";

Table ParseOrDie(std::string_view text) {
  absl::StatusOr<Table> table = ParseTable(text);
  EXPECT_THAT(table, ::absl_testing::IsOk());
  return table.ok() ? *table : Table();
}

// ---- parsing ---------------------------------------------------------------

TEST(ParseTableTest, SkipsCommentsAndEmptyLinesAndSplitsTheFields) {
  Table table = ParseOrDie(kTable);
  EXPECT_THAT(
      table, UnorderedElementsAre(
                 Pair("baseline", ElementsAre(Y("CONFIG_A"), Y("CONFIG_B"))),
                 Pair("module_x", ElementsAre(Y("CONFIG_C"), Y("CONFIG_INET"))),
                 Pair("module_y", ElementsAre(Y("CONFIG_C"), Y("CONFIG_D"))),
                 Pair("other", ElementsAre(Y("CONFIG_INET"))),
                 Pair("free", IsEmpty())));
}

TEST(ParseTableTest, ReadsAModuleOption) {
  Table table = ParseOrDie("n | CONFIG_A=m | why\n");
  EXPECT_THAT(table,
              UnorderedElementsAre(Pair("n", ElementsAre(M("CONFIG_A")))));
}

TEST(ParseTableTest, ARowWithoutThreeFieldsIsAnError) {
  EXPECT_THAT(
      ParseTable("n | CONFIG_A=y\n"),
      StatusIs(absl::StatusCode::kInvalidArgument, HasSubstr("three fields")));
  EXPECT_THAT(
      ParseTable("n | CONFIG_A=y | a | b\n"),
      StatusIs(absl::StatusCode::kInvalidArgument, HasSubstr("three fields")));
}

TEST(ParseTableTest, ATokenThatIsNoOptionNamesItsNeed) {
  for (std::string_view token : {"CONFIG_A", "CONFIG_A=n", "CONFIG_A=yes",
                                 "CONFIG_a=y", "A=y", "CONFIG_=y"}) {
    EXPECT_THAT(
        ParseTable(absl::StrCat("needy | ", token, " | why\n")),
        StatusIs(absl::StatusCode::kInvalidArgument, HasSubstr("need needy")))
        << token;
  }
}

TEST(ParseTableTest, ANeedWithTwoRowsIsAnError) {
  EXPECT_THAT(ParseTable("n | CONFIG_A=y | a\nn | CONFIG_B=y | b\n"),
              StatusIs(absl::StatusCode::kInvalidArgument,
                       HasSubstr("need n has two rows")));
}

TEST(ParseNeedListTest, TakesTheFirstFieldOfEachRow) {
  EXPECT_THAT(ParseNeedList("# c\n\naio | CONFIG_AIO=y\nkvm | why | more\n"),
              ::absl_testing::IsOkAndHolds(ElementsAre("aio", "kvm")));
}

TEST(ParseRunnerTest, ReadsOneOptionPerLine) {
  EXPECT_THAT(
      ParseRunner("# why\nCONFIG_A=y\n\n  CONFIG_B=y  \n"),
      ::absl_testing::IsOkAndHolds(ElementsAre(Y("CONFIG_A"), Y("CONFIG_B"))));
  EXPECT_THAT(ParseRunner("CONFIG_A=y CONFIG_B=y\n"),
              StatusIs(absl::StatusCode::kInvalidArgument));
}

// ---- Expected --------------------------------------------------------------

TEST(ExpectedTest, IsTheBaselineTheNeedsAndTheRunnerSortedOnceEach) {
  Table table = ParseOrDie(kTable);
  ASSERT_OK_AND_ASSIGN(
      std::vector<Setting> settings,
      Expected(table, {"module_y", "module_x", "free"}, {Y("CONFIG_RUN")}));
  EXPECT_THAT(settings,
              ElementsAre(Y("CONFIG_A"), Y("CONFIG_B"), Y("CONFIG_C"),
                          Y("CONFIG_D"), Y("CONFIG_INET"), Y("CONFIG_RUN")));
}

TEST(ExpectedTest, ANeedNotProvidedContributesNothing) {
  Table table = ParseOrDie(kTable);
  ASSERT_OK_AND_ASSIGN(std::vector<Setting> settings, Expected(table, {}, {}));
  EXPECT_THAT(settings, ElementsAre(Y("CONFIG_A"), Y("CONFIG_B")));
}

TEST(ExpectedTest, AnUnknownNeedIsAnErrorNamingIt) {
  Table table = ParseOrDie(kTable);
  EXPECT_THAT(Expected(table, {"module_y", "module_nope"}, {}),
              StatusIs(absl::StatusCode::kNotFound, HasSubstr("module_nope")));
}

TEST(ExpectedTest, BaselineIsNotANeedToProvide) {
  Table table = ParseOrDie(kTable);
  EXPECT_THAT(
      Expected(table, {"baseline"}, {}),
      StatusIs(absl::StatusCode::kInvalidArgument, HasSubstr("baseline")));
}

TEST(ExpectedTest, ATableWithoutABaselineIsAnError) {
  EXPECT_THAT(Expected(ParseOrDie("n | CONFIG_A=y | a\n"), {"n"}, {}),
              StatusIs(absl::StatusCode::kNotFound, HasSubstr("baseline")));
}

TEST(ExpectedTest, TwoValuesForOneOptionAreAnError) {
  Table table = ParseOrDie("baseline | CONFIG_A=y | a\nn | CONFIG_A=m | b\n");
  EXPECT_THAT(
      Expected(table, {"n"}, {}),
      StatusIs(absl::StatusCode::kInvalidArgument, HasSubstr("CONFIG_A")));
}

// ---- Fragment and Check ----------------------------------------------------

TEST(FragmentTest, IsOneLinePerOptionUnderAComment) {
  std::string text = Fragment({Y("CONFIG_A"), M("CONFIG_B")});
  std::vector<std::string> lines = absl::StrSplit(text, '\n');
  ASSERT_EQ(lines.size(), 5u);  // two comment lines, two options, the end
  EXPECT_EQ(lines[0].front(), '#');
  EXPECT_EQ(lines[1].front(), '#');
  EXPECT_EQ(lines[2], "CONFIG_A=y");
  EXPECT_EQ(lines[3], "CONFIG_B=m");
  EXPECT_TRUE(lines[4].empty());
}

TEST(CheckTest, AnOptionSetAsItsRowSaysIsNoFinding) {
  EXPECT_THAT(Check({Y("CONFIG_A"), M("CONFIG_B"), M("CONFIG_C")},
                    "CONFIG_A=y\nCONFIG_B=y\nCONFIG_C=m\n"),
              IsEmpty());
}

TEST(CheckTest, AModuleDoesNotSatisfyABuiltInOption) {
  EXPECT_THAT(Check({Y("CONFIG_A")}, "CONFIG_A=m\n"),
              ElementsAre(HasSubstr("CONFIG_A: wanted =y")));
}

TEST(CheckTest, MissingAndNotSetOptionsAreFindings) {
  EXPECT_THAT(
      Check({Y("CONFIG_A"), Y("CONFIG_B"), M("CONFIG_C"), Y("CONFIG_D")},
            "# CONFIG_A is not set\nCONFIG_C=n\nCONFIG_D=\"y\"\n"),
      ElementsAre(HasSubstr("CONFIG_A"), HasSubstr("CONFIG_B"),
                  HasSubstr("CONFIG_C"), HasSubstr("CONFIG_D")));
}

TEST(CheckTest, ACommentedOutOptionIsNotSet) {
  EXPECT_THAT(Check({Y("CONFIG_A")}, "# CONFIG_A=y\n"),
              ElementsAre(HasSubstr("CONFIG_A")));
}

TEST(CheckTest, YesThenIsNotSetIsAFinding) {
  // Merged fragments: the later line wins, as merge_config.sh has it.
  EXPECT_THAT(Check({Y("CONFIG_A")}, "CONFIG_A=y\n# CONFIG_A is not set\n"),
              ElementsAre(HasSubstr("CONFIG_A")));
  EXPECT_THAT(Check({Y("CONFIG_A")}, "# CONFIG_A is not set\nCONFIG_A=y\n"),
              IsEmpty());
}

TEST(CheckTest, AnOptionOfAnotherNameIsNotMistakenForThisOne) {
  EXPECT_THAT(Check({Y("CONFIG_NFS")}, "CONFIG_NFS_FS=y\nCONFIG_NFSD=y\n"),
              ElementsAre(HasSubstr("CONFIG_NFS:")));
}

// ---- The real files --------------------------------------------------------

std::string ReadPath(std::string_view path) {
  absl::StatusOr<FileDescriptor> fd = syscalls::open(path, O_RDONLY);
  EXPECT_THAT(fd, ::absl_testing::IsOk()) << path;
  if (!fd.ok()) return "";
  absl::StatusOr<std::string> text = ReadAll(*fd);
  EXPECT_THAT(text, ::absl_testing::IsOk()) << path;
  return text.ok() ? *text : "";
}

// The environment variable `variable` that the BUILD rule sets.
std::string Variable(const std::string &variable) {
  absl::StatusOr<absl::flat_hash_map<std::string, std::string>> environment =
      tools::ReadEnvironment();
  EXPECT_THAT(environment, ::absl_testing::IsOk());
  if (!environment.ok() || !environment->contains(variable)) {
    ADD_FAILURE() << variable << " is not set";
    return "";
  }
  return environment->at(variable);
}

// The file whose path the environment variable `variable` holds.
std::string ReadEnvFile(const std::string &variable) {
  return ReadPath(Variable(variable));
}

TEST(RealTableTest, EveryNeedUmlProvidesHasARow) {
  Table table = ParseOrDie(ReadEnvFile("NEED_TABLE"));
  ASSERT_OK_AND_ASSIGN(std::vector<std::string> needs,
                       ParseNeedList(ReadEnvFile("UML_PROVIDES")));
  EXPECT_GT(needs.size(), 10u);
  EXPECT_THAT(Expected(table, needs, {}), ::absl_testing::IsOk());
}

// The options of the UML fragment that the fragments uml_6_18 is built from
// (third_party/linux/uml/*.config) do not set: none. What the check found
// when this test was written is in the commit that adds it.
TEST(UmlFragmentTest, EveryGeneratedOptionIsInUmlsOwnFragments) {
  std::string generated = ReadEnvFile("UML_FRAGMENT");
  ASSERT_OK_AND_ASSIGN(std::vector<Setting> settings, ParseRunner(generated));
  EXPECT_GT(settings.size(), 40u);
  std::string merged;
  std::string configs = Variable("UML_CONFIGS");
  for (std::string_view path :
       absl::StrSplit(configs, ' ', absl::SkipEmpty())) {
    absl::StrAppend(&merged, ReadPath(path), "\n");
  }
  EXPECT_THAT(Check(settings, merged), IsEmpty())
      << "options the generated fragment lists and UML's own do not set";
}

TEST(UmlFragmentTest, MatchesWhatExpectedComputes) {
  Table table = ParseOrDie(ReadEnvFile("NEED_TABLE"));
  ASSERT_OK_AND_ASSIGN(std::vector<std::string> needs,
                       ParseNeedList(ReadEnvFile("UML_PROVIDES")));
  ASSERT_OK_AND_ASSIGN(std::vector<Setting> settings,
                       Expected(table, needs, {}));
  EXPECT_EQ(ReadEnvFile("UML_FRAGMENT"), Fragment(settings));
}

TEST(QemuSampleTest, HasTheRunnersOptionsTheBaselineAndTheNeeds) {
  ASSERT_OK_AND_ASSIGN(std::vector<Setting> runner,
                       ParseRunner(ReadEnvFile("RUNNER_CONFIG")));
  EXPECT_GT(runner.size(), 15u);
  std::string sample = ReadEnvFile("QEMU_SAMPLE");
  EXPECT_THAT(Check(runner, sample), IsEmpty());
  EXPECT_THAT(
      Check({Y("CONFIG_EXT4_FS"), Y("CONFIG_BLK_DEV_LOOP"), Y("CONFIG_XFS_FS")},
            sample),
      IsEmpty());
  EXPECT_THAT(Check({Y("CONFIG_BTRFS_FS")}, sample),
              ElementsAre(HasSubstr("CONFIG_BTRFS_FS")));
}

}  // namespace
}  // namespace dcfs::need_fragment
