// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
// The graph half of the check of the kernel facts the code cites
// (tools/kernel_pins.h): planted graphs, then this repository's own.
#include "tools/kernel_pins.h"

#include <cstddef>
#include <iterator>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

#include "absl/algorithm/container.h"
#include "absl/container/btree_map.h"
#include "absl/container/btree_set.h"
#include "absl/status/statusor.h"
#include "absl/strings/match.h"
#include "absl/strings/str_cat.h"
#include "absl/strings/str_split.h"
#include "bedrock/testonly/files.h"
#include "gmock/gmock.h"
#include "gtest/gtest.h"
#include "tools/ci_runners.h"
#include "tools/guest_test_graph.h"
#include "tools/test_environment.h"

namespace dcfs {
namespace {

using ::testing::AllOf;
using ::testing::Contains;
using ::testing::ElementsAre;
using ::testing::HasSubstr;
using ::testing::IsEmpty;
using ::testing::SizeIs;

TEST(PinnedCasesOf, ReadsEachNameOfACommentLineWithItsPlace) {
  EXPECT_THAT(
      PinnedCasesOf("dcfs/a.cc",
                    "int x;\n"
                    "  // Pinned: FooFactsTest.A, BarFactsTest.B\n"
                    "// Read, not pinned: BazTest.C\n"),
      ElementsAre(AllOf(::testing::Field(&PinnedCase::name, "FooFactsTest.A"),
                        ::testing::Field(&PinnedCase::place, "dcfs/a.cc:2")),
                  ::testing::Field(&PinnedCase::name, "BarFactsTest.B")));
}

TEST(PinnedCasesOf, ReadsALaterLineOfABlockCommentThatHasNoStar) {
  // The form half reads such a line as pinned; so does this one.
  EXPECT_THAT(
      PinnedCasesOf("dcfs/a.cc",
                    "/* fs/stat.c\n"
                    "   Pinned: FooFactsTest.A */\n"),
      ElementsAre(AllOf(::testing::Field(&PinnedCase::name, "FooFactsTest.A"),
                        ::testing::Field(&PinnedCase::place, "dcfs/a.cc:2"))));
}

TEST(PinnedCasesOf, APinnedWithNoNameOnItsLineIsOneWithAnEmptyName) {
  // The form half reads the same: the name on the next line is no pin.
  EXPECT_THAT(
      PinnedCasesOf("dcfs/a.cc",
                    "// Pinned:\n"
                    "// FooFactsTest.A\n"),
      ElementsAre(AllOf(::testing::Field(&PinnedCase::name, ""),
                        ::testing::Field(&PinnedCase::place, "dcfs/a.cc:1"))));
}

TEST(PinnedCasesOf, ATrailingCommaLeavesAnEmptyNameAfterTheNames) {
  EXPECT_THAT(PinnedCasesOf("dcfs/a.cc",
                            "// Pinned: FooFactsTest.A,\n"
                            "// BarFactsTest.B\n"),
              ElementsAre(::testing::Field(&PinnedCase::name, "FooFactsTest.A"),
                          ::testing::Field(&PinnedCase::name, "")));
}

TEST(PinnedCasesOf, ProseAfterTheNamesIsNoMistake) {
  EXPECT_THAT(
      PinnedCasesOf("dcfs/a.cc",
                    "// Pinned: FooFactsTest.A and what it shows\n"),
      ElementsAre(::testing::Field(&PinnedCase::name, "FooFactsTest.A")));
}

TEST(PinnedCasesOf, ANameThatIsNotACaseIsNoPin) {
  // Not an identifier, no dot, and nothing after the dot.
  EXPECT_THAT(PinnedCasesOf("dcfs/a.cc",
                            "// Pinned: 9Foo.Bar\n"
                            "// Pinned: Foo\n"
                            "// Pinned: Foo.\n"
                            "// Pinned: Foo bar\n"),
              ElementsAre(::testing::Field(&PinnedCase::place, "dcfs/a.cc:1"),
                          ::testing::Field(&PinnedCase::place, "dcfs/a.cc:2"),
                          ::testing::Field(&PinnedCase::place, "dcfs/a.cc:3"),
                          ::testing::Field(&PinnedCase::place, "dcfs/a.cc:4")));
}

TEST(PinnedCasesOf, ReadsASqlComment) {
  EXPECT_THAT(
      PinnedCasesOf("dcfs/schema.sql", "-- Pinned: SqlFactsTest.D\n"),
      ElementsAre(::testing::Field(&PinnedCase::name, "SqlFactsTest.D")));
}

TEST(DefinedCasesOf, ReadsTheThreeMacros) {
  EXPECT_THAT(DefinedCasesOf("TEST(A, One) {\n}\n"
                             "TEST_F(B, Two) {\n}\n"
                             "TEST_P(C,\n       Three) {\n}\n"
                             "// TEST(D, Four) is a comment\n"
                             "TESTING(E, Five)\n"),
              ElementsAre("A.One", "B.Two", "C.Three"));
}

TEST(DefinedCasesOf, AMacroThatNamesNoCaseDefinesNone) {
  EXPECT_THAT(DefinedCasesOf("TEST(A) {\n}\n"
                             "TEST(1, B) {\n}\n"
                             "TEST(C, 2) {\n}\n"),
              IsEmpty());
}

TEST(DefinedCasesOf, ReadsADisabledCaseAndASuiteToo) {
  EXPECT_THAT(DefinedCasesOf("TEST(A, DISABLED_One) {\n}\n"
                             "TEST(DISABLED_B, Two) {\n}\n"),
              ElementsAre("A.DISABLED_One", "DISABLED_B.Two"));
}

TEST(DcfsLabelsOf, ReadsOneLabelALineWithoutComments) {
  EXPECT_THAT(DcfsLabelsOf("# what a native case may not reach\n"
                           "//dcfs:dir_cache_fs\n\n"
                           "//dcfs:main  # the daemon\n"),
              ::testing::ElementsAre("//dcfs:dir_cache_fs", "//dcfs:main"));
}

constexpr std::string_view kCaseFile = "test/qemu/guest/kernel_facts_x_test.cc";
constexpr std::string_view kCaseLabel =
    "//test/qemu:guest/kernel_facts_x_test.cc";
constexpr std::string_view kDcfs = "//dcfs:dir_cache_fs";

GuestRule MakeRule(std::string kind, std::vector<std::string> inputs,
                   std::vector<std::string> tags = {}) {
  GuestRule rule;
  rule.kind = std::move(kind);
  rule.inputs = std::move(inputs);
  rule.tags = std::move(tags);
  return rule;
}

// The labels of the kernel of a guest target of `kernel`.
std::string KernelLabelOf(std::string_view kernel) {
  return kernel == "6_18" ? "@bedrock//test/env:kernel"
                          : absl::StrCat("@bedrock//test/env:kernel_", kernel);
}

// The world of the planted graphs: the three kernels, and a night that runs
// the manual targets of Native().
KernelPinWorld World() {
  KernelPinWorld world;
  world.dcfs = {std::string(kDcfs)};
  world.kernels = {.names = {"6_18", "6_12", "latest"}, .default_name = "6_18"};
  world.run_every_night = {"//t:x_test_6_12", "//t:x_test_latest"};
  return world;
}

using Rules = absl::btree_map<std::string, GuestRule>;

// A guest target `name` on `kernel` whose binary holds the case's file and
// links `libs`; `data` is what else it names (an image, a daemon).
void AddTarget(Rules &rules, const std::string &name, std::string_view kernel,
               const std::vector<std::string> &libs = {},
               std::vector<std::string> data = {}) {
  std::vector<std::string> inputs = {KernelLabelOf(kernel), name + "_bin"};
  inputs.insert(inputs.end(), data.begin(), data.end());
  std::vector<std::string> tags;
  if (kernel == "6_12") tags = {"manual", "dcfs-kernel-6-12"};
  if (kernel == "latest") tags = {"manual", "dcfs-kernel-7-3"};
  rules[name] = MakeRule("_host_sh_test", inputs, tags);
  GuestRule binary = MakeRule("cc_binary", libs);
  binary.srcs = {std::string(kCaseLabel)};
  rules[name + "_bin"] = binary;
}

// The graph of a case held by one target on each kernel, and no dcfs.
Rules Native() {
  Rules rules;
  rules[std::string(kDcfs)] = MakeRule("cc_library", {});
  AddTarget(rules, "//t:x_test", "6_18");
  AddTarget(rules, "//t:x_test_6_12", "6_12");
  AddTarget(rules, "//t:x_test_latest", "latest");
  return rules;
}

absl::btree_map<std::string, std::vector<std::string>> Defined() {
  return {{"XFactsTest.Holds", {std::string(kCaseFile)}}};
}

std::vector<PinnedCase> Pin() {
  return {{.name = "XFactsTest.Holds", .place = "dcfs/a.cc:7"}};
}

TEST(KernelPinProblems, ANativeCaseOnEveryKernelIsClean) {
  EXPECT_THAT(KernelPinProblems(Pin(), Defined(), Native(), World()),
              IsEmpty());
}

TEST(KernelPinProblems, TwoBlocksThatPinOneCaseAreCleanToo) {
  std::vector<PinnedCase> pins = {
      {.name = "XFactsTest.Holds", .place = "dcfs/a.cc:7"},
      {.name = "XFactsTest.Holds", .place = "dcfs/b.cc:9"}};
  EXPECT_THAT(KernelPinProblems(pins, Defined(), Native(), World()), IsEmpty());
}

TEST(KernelPinProblems, ACaseNoTestSourceDefinesIsRefused) {
  EXPECT_THAT(KernelPinProblems(Pin(), {}, Native(), World()),
              ElementsAre(AllOf(
                  HasSubstr("dcfs/a.cc:7"), HasSubstr("XFactsTest.Holds"),
                  HasSubstr("no TEST, TEST_F or TEST_P"), HasSubstr("fix: "))));
}

TEST(KernelPinProblems, ACaseOfFusewiresIsHeldThere) {
  KernelPinWorld world = World();
  world.fusewire = {"YFactsTest.Holds"};
  EXPECT_THAT(KernelPinProblems(Pin(), {}, Native(), world), SizeIs(1));
  world.fusewire = {"XFactsTest.Holds"};
  EXPECT_THAT(KernelPinProblems(Pin(), {}, Native(), world), IsEmpty());
}

TEST(ModuleCasesOf, ReadsTheKernelsAndTheCases) {
  ModuleCases module =
      ModuleCasesOf("# A comment.\nkernels 6.12 7.3\nA.B\nC.D\n");
  EXPECT_THAT(module.series, ElementsAre("6.12", "7.3"));
  EXPECT_THAT(module.cases, ElementsAre("A.B", "C.D"));
}

TEST(KernelPinProblems, ACaseOfBedrocksTestsNeedsNoTargetHere) {
  absl::btree_map<std::string, std::vector<std::string>> defined = {
      {"XFactsTest.Holds", {"test/bedrock/x_test.cc"}}};
  KernelPinWorld world = World();
  EXPECT_THAT(KernelPinProblems(Pin(), defined, Native(), world),
              ElementsAre(HasSubstr("XFactsTest.Holds")));
  world.bedrock_tests = {"test/bedrock/x_test.cc"};
  EXPECT_THAT(KernelPinProblems(Pin(), defined, Native(), world), IsEmpty());
}

TEST(KernelPinProblems, ACaseOnlyATargetThatReachesDcfsHoldsIsRefused) {
  Rules rules;
  rules[std::string(kDcfs)] = MakeRule("cc_library", {});
  rules["//t:mid"] = MakeRule("cc_library", {std::string(kDcfs)});
  // The daemon is two libraries away from each target.
  AddTarget(rules, "//t:x_test", "6_18", {"//t:mid"});
  AddTarget(rules, "//t:x_test_6_12", "6_12", {"//t:mid"});
  AddTarget(rules, "//t:x_test_latest", "latest", {"//t:mid"});
  EXPECT_THAT(KernelPinProblems(Pin(), Defined(), rules, World()),
              ElementsAre(AllOf(HasSubstr("XFactsTest.Holds"),
                                HasSubstr(std::string(kDcfs)),
                                HasSubstr("without dcfs"))));
}

TEST(KernelPinProblems, ATargetThatNamesDcfsInItsDataReachesIt) {
  Rules rules = Native();
  rules["//t:daemon_image"] = MakeRule("genrule", {std::string(kDcfs)});
  // An image the guest boots with the daemon in it, named by `data` only.
  AddTarget(rules, "//t:x_test", "6_18", {}, {"//t:daemon_image"});
  EXPECT_THAT(KernelPinProblems(Pin(), Defined(), rules, World()),
              ElementsAre(AllOf(HasSubstr("6_18"), HasSubstr("without dcfs"))));
}

TEST(KernelPinProblems, ATargetWithoutDcfsBesideOneWithItIsEnough) {
  Rules rules = Native();
  AddTarget(rules, "//t:y_test", "6_18", {std::string(kDcfs)});
  EXPECT_THAT(KernelPinProblems(Pin(), Defined(), rules, World()), IsEmpty());
}

TEST(KernelPinProblems, AManualTargetNoJobRunsDoesNotCountAsRunning) {
  KernelPinWorld world = World();
  world.run_every_night.erase("//t:x_test_6_12");
  EXPECT_THAT(KernelPinProblems(Pin(), Defined(), Native(), world),
              ElementsAre(AllOf(HasSubstr("6_12"), HasSubstr("every night"),
                                HasSubstr("fix: "))));
}

TEST(KernelPinProblems, AKernelWithNoTargetIsNamedAndTheOthersAreNot) {
  Rules rules = Native();
  rules.erase("//t:x_test_latest");
  rules.erase("//t:x_test_latest_bin");
  EXPECT_THAT(KernelPinProblems(Pin(), Defined(), rules, World()),
              ElementsAre(AllOf(HasSubstr("latest"),
                                ::testing::Not(HasSubstr("6_12")))));
}

TEST(KernelPinProblems, ACaseOnlyAHostTestHoldsRunsOnNoKernel) {
  Rules rules;
  rules[std::string(kDcfs)] = MakeRule("cc_library", {});
  GuestRule host = MakeRule("cc_test", {"//t:h_bin"});
  rules["//t:h_test"] = host;
  GuestRule binary = MakeRule("cc_binary", {});
  binary.srcs = {std::string(kCaseLabel)};
  rules["//t:h_bin"] = binary;
  EXPECT_THAT(KernelPinProblems(Pin(), Defined(), rules, World()),
              ElementsAre(AllOf(HasSubstr("6_18"), HasSubstr("6_12"),
                                HasSubstr("latest"))));
}

TEST(KernelPinProblems, ACaseInAFileThatNoTargetHoldsRunsOnNoKernel) {
  EXPECT_THAT(
      KernelPinProblems(
          Pin(), {{"XFactsTest.Holds", {"test/qemu/guest/left_out_test.cc"}}},
          Native(), World()),
      ElementsAre(
          AllOf(HasSubstr("6_18"), HasSubstr("6_12"), HasSubstr("latest"))));
}

TEST(KernelPinProblems, ALabelOfTheDcfsSetTheGraphLacksIsAProblem) {
  KernelPinWorld world = World();
  world.dcfs.insert("//dcfs:gone");
  EXPECT_THAT(
      KernelPinProblems({}, {}, Native(), world),
      ElementsAre(AllOf(HasSubstr("//dcfs:gone"), HasSubstr("not in the graph"),
                        HasSubstr("fix: "))));
}

TEST(KernelPinProblems, APinWithNoNameIsRefusedWhereItStands) {
  std::vector<PinnedCase> pins = {{.name = "", .place = "dcfs/a.cc:3"}};
  EXPECT_THAT(
      KernelPinProblems(pins, Defined(), Native(), World()),
      ElementsAre(AllOf(HasSubstr("dcfs/a.cc:3"), HasSubstr("no case name"),
                        HasSubstr("one line"), HasSubstr("fix: "))));
}

TEST(KernelPinProblems, ADisabledCaseOrSuiteIsNeverRun) {
  absl::btree_map<std::string, std::vector<std::string>> defined = {
      {"XFactsTest.DISABLED_Holds", {std::string(kCaseFile)}},
      {"DISABLED_XFactsTest.Holds", {std::string(kCaseFile)}}};
  std::vector<PinnedCase> pins = {
      {.name = "XFactsTest.DISABLED_Holds", .place = "dcfs/a.cc:7"},
      {.name = "DISABLED_XFactsTest.Holds", .place = "dcfs/b.cc:8"}};
  EXPECT_THAT(KernelPinProblems(pins, defined, Native(), World()),
              ElementsAre(AllOf(HasSubstr("dcfs/a.cc:7"),
                                HasSubstr("DISABLED_"), HasSubstr("fix: ")),
                          AllOf(HasSubstr("dcfs/b.cc:8"),
                                HasSubstr("DISABLED_"), HasSubstr("fix: "))));
}

TEST(KernelPinProblems, ATargetThatFiltersTheCasesDoesNotCountAsRunningIt) {
  Rules rules = Native();
  rules["//t:x_test"].args = {"--gtest_filter=Other.*"};
  EXPECT_THAT(KernelPinProblems(Pin(), Defined(), rules, World()),
              ElementsAre(AllOf(HasSubstr("6_18"), HasSubstr("--gtest_filter"),
                                HasSubstr("does not evaluate"))));
}

TEST(KernelPinProblems, TheBinaryOrTheEnvironmentMayCarryTheFilterToo) {
  Rules rules = Native();
  rules["//t:x_test_6_12_bin"].args = {"--gtest_filter=Other.*"};
  rules["//t:x_test_latest"].env_names = {"GTEST_FILTER"};
  EXPECT_THAT(KernelPinProblems(Pin(), Defined(), rules, World()),
              ElementsAre(AllOf(HasSubstr("6_12"), HasSubstr("latest"),
                                HasSubstr("does not evaluate"))));
}

TEST(KernelPinProblems, ANativeTargetWithoutAFilterBesideOneWithIsEnough) {
  Rules rules = Native();
  rules["//t:x_test"].args = {"--gtest_filter=Other.*"};
  AddTarget(rules, "//t:y_test", "6_18");
  EXPECT_THAT(KernelPinProblems(Pin(), Defined(), rules, World()), IsEmpty());
}

// The real tree.

// The manual tests of `rules` that a job of the workflow `ci` runs every
// night: what KernelPinWorld::run_every_night asks for.
absl::btree_set<std::string> ManualTestsOfTheNight(const Rules &rules,
                                                   std::string_view ci,
                                                   const Suites &suites) {
  absl::btree_set<std::string> labels;
  for (const auto &[label, rule] : rules) {
    if (absl::EndsWith(rule.kind, "_test") &&
        absl::c_linear_search(rule.tags, "manual") &&
        !RunnerOf(label, rule, ci, suites, /*nightly=*/true).empty()) {
      labels.insert(label);
    }
  }
  return labels;
}

TEST(ManualTestsOfTheNight, AreThoseANightlyJobSelectsByTagOrSuite) {
  constexpr std::string_view kCi =
      "on:\n  schedule:\n    - cron: \"11 8 * * *\"\n"
      "    - cron: \"0 4 * * 0\"\n"
      "jobs:\n  kernels-nightly:\n"
      "    if: ${{ github.event.schedule == '11 8 * * *' }}\n"
      "    steps:\n      - name: a step\n"
      "        run: go --tag=dcfs-kernel-6-12 --include-manual //t:daily\n"
      "  kernels-weekly:\n"
      "    if: ${{ github.event.schedule == '0 4 * * 0' }}\n"
      "    steps:\n      - name: a step\n"
      "        run: go --tag=dcfs-kernel-7-3 --include-manual\n";
  Rules rules = Native();
  rules["//t:in_a_suite"] = MakeRule("cc_test", {}, {"manual"});
  rules["//t:of_nobody"] = MakeRule("cc_test", {}, {"manual"});
  // The weekly job's target and the one that is not manual are left out.
  EXPECT_THAT(
      ManualTestsOfTheNight(rules, kCi, {{"//t:daily", {"//t:in_a_suite"}}}),
      ElementsAre("//t:in_a_suite", "//t:x_test_6_12"));
}

std::string Slurp(std::string_view variable) {
  absl::StatusOr<std::string> text =
      ReadFileToString(RequiredVariable(variable));
  if (!text.ok()) {
    ADD_FAILURE() << variable << ": " << text.status();
    return "";
  }
  return *text;
}

TEST(IsProductSource, IsASourceOfDcfsThatIsNoTestAndNoTestonly) {
  EXPECT_TRUE(IsProductSource("dcfs/a.cc"));
  EXPECT_TRUE(IsProductSource("dcfs/schema.sql"));
  EXPECT_FALSE(IsProductSource("dcfs/released_schemas/schema_v21.sql"));
  EXPECT_TRUE(IsProductSource("dcfs/a.h"));
  EXPECT_TRUE(IsProductSource("bedrock/a.cc"));
  EXPECT_TRUE(IsProductSource("fusewire/a.cc"));
  EXPECT_FALSE(IsProductSource("dcfs/a_test.cc"));
  EXPECT_FALSE(IsProductSource("bedrock/testonly/files.h"));
  EXPECT_FALSE(IsProductSource("test/qemu/guest/a.cc"));
  EXPECT_FALSE(IsProductSource("dcfs/BUILD.bazel"));
}

// The sources that `variable` names, and those of bedrock and fusewire.
std::vector<std::string> SourcesOf(std::string_view variable) {
  std::vector<std::string> paths =
      absl::StrSplit(RequiredVariable(variable), ' ', absl::SkipEmpty());
  std::vector<std::string> bedrock =
      absl::StrSplit(Slurp("MODULE_FILES"), '\n', absl::SkipEmpty());
  EXPECT_FALSE(bedrock.empty());
  absl::c_move(bedrock, std::back_inserter(paths));
  return paths;
}

TEST(RealTree, EveryPinnedCaseExistsAndRunsWithoutDcfsOnEveryKernel) {
  std::vector<PinnedCase> pins;
  for (const std::string &path : SourcesOf("PRODUCT_SOURCES")) {
    if (!IsProductSource(path)) continue;
    absl::StatusOr<std::string> text = ReadFileToString(path);
    ASSERT_TRUE(text.ok()) << path << ": " << text.status();
    for (PinnedCase &pin : PinnedCasesOf(path, *text)) {
      pins.push_back(std::move(pin));
    }
  }
  absl::btree_map<std::string, std::vector<std::string>> defined;
  for (const std::string &path : SourcesOf("TEST_SOURCES")) {
    absl::StatusOr<std::string> text = ReadFileToString(path);
    ASSERT_TRUE(text.ok()) << path << ": " << text.status();
    for (const std::string &name : DefinedCasesOf(*text)) {
      defined[name].emplace_back(path);
    }
  }
  KernelPinWorld world;
  world.dcfs = DcfsLabelsOf(Slurp("DCFS_LABELS"));
  for (std::string_view name : absl::StrSplit(RequiredVariable("KERNEL_NAMES"),
                                              ' ', absl::SkipEmpty())) {
    world.kernels.names.emplace_back(name);
  }
  world.kernels.default_name = RequiredVariable("DEFAULT_KERNEL");
  std::string module_files = Slurp("MODULE_FILES");
  for (std::string_view path : absl::StrSplit(module_files, '\n')) {
    if (absl::StartsWith(path, "test/bedrock/")) {
      world.bedrock_tests.emplace(path);
    }
  }
  EXPECT_THAT(world.bedrock_tests, Contains("test/bedrock/syscalls_test.cc"));
  ModuleCases fusewire = ModuleCasesOf(Slurp("FUSEWIRE_CASES"));
  // A kernel that dcfs is tested on and fusewire is not would have no facts.
  EXPECT_THAT(fusewire.series,
              ::testing::IsSupersetOf(std::vector<std::string>(
                  absl::StrSplit(RequiredVariable("KERNEL_SERIES"), ' '))));
  world.fusewire = std::move(fusewire.cases);
  Suites suites;
  for (std::string_view word : absl::StrSplit(RequiredVariable("SUITE_TESTS"),
                                              ' ', absl::SkipEmpty())) {
    std::pair<std::string_view, std::string_view> pair =
        absl::StrSplit(word, '=');
    absl::StatusOr<std::string> tests = ReadFileToString(pair.second);
    ASSERT_TRUE(tests.ok()) << pair.second << ": " << tests.status();
    for (std::string_view test :
         absl::StrSplit(*tests, '\n', absl::SkipEmpty())) {
      suites[std::string(pair.first)].insert(std::string(test));
    }
  }
  EXPECT_THAT(world.kernels.names, ElementsAre("6_18", "latest"));
  EXPECT_THAT(pins, ::testing::Not(IsEmpty()));
  Rules rules = ReadGuestGraph(Slurp("TEST_GRAPH"));
  world.run_every_night = ManualTestsOfTheNight(rules, Slurp("CI_YML"), suites);
  EXPECT_THAT(KernelPinProblems(pins, defined, rules, world), IsEmpty());
}

}  // namespace
}  // namespace dcfs
