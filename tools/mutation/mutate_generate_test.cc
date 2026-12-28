// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
// The commands other than `run`, on repositories of a small model ($TINY_TLA)
// and of small C++ files, whose AST the pinned clang prints.
#include <cstddef>
#include <iterator>
#include <memory>
#include <optional>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

#include "absl/algorithm/container.h"
#include "absl/base/nullability.h"
#include "absl/container/btree_map.h"
#include "absl/container/btree_set.h"
#include "absl/status/status.h"
#include "absl/status/status_macros.h"
#include "absl/status/status_matchers.h"
#include "absl/status/statusor.h"
#include "absl/strings/match.h"
#include "absl/strings/str_cat.h"
#include "absl/strings/str_join.h"
#include "absl/strings/str_replace.h"
#include "absl/strings/str_split.h"
#include "bedrock/testonly/assert_ok_and_assign.h"
#include "bedrock/testonly/files.h"
#include "gmock/gmock.h"
#include "gtest/gtest.h"
#include "tools/mutation/candidates.h"
#include "tools/mutation/command_harness.h"
#include "tools/mutation/cpp_mutants.h"
#include "tools/mutation/json_text.h"
#include "tools/mutation/killers.h"
#include "tools/mutation/mutant.h"
#include "tools/mutation/mutant_record.h"
#include "tools/mutation/mutate_commands.h"
#include "tools/mutation/program_host.h"
#include "tools/mutation/rotation.h"
#include "tools/mutation/test_mutants.h"
#include "tools/script_test.h"

namespace dcfs {
namespace {

using ::absl_testing::IsOk;
using ::absl_testing::IsOkAndHolds;
using ::absl_testing::StatusIs;
using ::testing::AllOf;
using ::testing::Contains;
using ::testing::Each;
using ::testing::ElementsAre;
using ::testing::Field;
using ::testing::Gt;
using ::testing::HasSubstr;
using ::testing::IsEmpty;
using ::testing::Le;
using ::testing::Lt;
using ::testing::Ne;
using ::testing::Not;
using ::testing::SizeIs;
using ::testing::StartsWith;
using ::testing::UnorderedElementsAreArray;

constexpr int kGroups = 7;

// Runs generate, and reads what it wrote.
absl::StatusOr<std::vector<PlannedMutant>> Generated(CommandHarness &harness) {
  harness.flags().out = harness.PathOf("mutants.json");
  ASSIGN_OR_RETURN(int code, harness.Run("generate"));
  EXPECT_EQ(code, 0);
  ASSIGN_OR_RETURN(std::string json, ReadFileToString(harness.flags().out));
  return ParseMutants(json);
}

absl::btree_set<std::string> FunctionsOf(
    const std::vector<PlannedMutant> &mutants) {
  absl::btree_set<std::string> functions;
  for (const PlannedMutant &planned : mutants) {
    functions.insert(planned.mutant.function);
  }
  return functions;
}

class GenerateTlaTest : public ::testing::Test {
 protected:
  void SetUp() override {
    ASSERT_OK_AND_ASSIGN(tiny_, ScriptReadFile(ScriptPathFromEnv("TINY_TLA")));
    std::string name =
        ::testing::UnitTest::GetInstance()->current_test_info()->name();
    ASSERT_OK_AND_ASSIGN(
        harness_,
        CommandHarness::Create(
            name, {{"formal/tiny.tla", tiny_},
                   {"formal/MC.cfg", "SPECIFICATION Spec\nVIEW v\n"}}));
    harness_->flags().lang = "tla";
    harness_->flags().scope = harness_->PathOf("scope.txt");
    ASSERT_THAT(WriteStringToFile(harness_->flags().scope,
                                  "# c\nmodule formal/tiny.tla\n"
                                  "module formal/other.tla\n"),
                IsOk());
    harness_->flags().arid = ScriptPathFromEnv("TLA_ARID");
    harness_->flags().sets = ScriptPathFromEnv("TLA_SETS");
  }

  // Every mutant.
  std::vector<PlannedMutant> All() {
    harness_->flags().all = true;
    absl::StatusOr<std::vector<PlannedMutant>> all = Generated(*harness_);
    harness_->flags().all = false;
    EXPECT_THAT(all, IsOk());
    return all.ok() ? *std::move(all) : std::vector<PlannedMutant>();
  }

  // The mutants of each group of the rotation.
  absl::StatusOr<std::vector<absl::btree_set<MutantIdentity>>> EveryGroup() {
    std::vector<absl::btree_set<MutantIdentity>> found;
    for (int group = 1; group <= kGroups; ++group) {
      harness_->flags().group = absl::StrCat(group, "/", kGroups);
      ASSIGN_OR_RETURN(std::vector<PlannedMutant> mine, Generated(*harness_));
      absl::btree_set<MutantIdentity> &identities = found.emplace_back();
      for (const PlannedMutant &planned : mine) {
        identities.insert(IdentityOf(planned));
      }
    }
    harness_->flags().group = {};
    return found;
  }

  std::string tiny_;
  absl_nonnull std::unique_ptr<CommandHarness> harness_;
};

TEST_F(GenerateTlaTest, WritesTheMutantsOfTheScope) {
  ASSERT_OK_AND_ASSIGN(std::vector<PlannedMutant> mutants,
                       Generated(*harness_));
  EXPECT_THAT(mutants, Not(IsEmpty()));
  for (size_t i = 0; i < mutants.size(); ++i) {
    EXPECT_EQ(mutants[i].language, MutantLanguage::kTla);
    EXPECT_EQ(mutants[i].mutant.file, "formal/tiny.tla");
    EXPECT_EQ(mutants[i].id, static_cast<int>(i) + 1);
  }
  EXPECT_THAT(harness_->log(),
              HasSubstr("formal/other.tla: not in this tree, skipped"));
}

TEST_F(GenerateTlaTest, TakesTheModulesOfTheFlag) {
  harness_->flags().scope = "/nonexistent";
  harness_->flags().modules = {"formal/tiny.tla"};
  EXPECT_THAT(Generated(*harness_), IsOkAndHolds(Not(IsEmpty())));
  harness_->flags().modules = {"formal/nonesuch.tla"};
  EXPECT_THAT(Generated(*harness_), StatusIs(absl::StatusCode::kNotFound));
}

TEST_F(GenerateTlaTest, SamplesBySeedAndWithinTheBounds) {
  harness_->flags().seed = 1;
  harness_->flags().per_function = 2;
  ASSERT_OK_AND_ASSIGN(std::vector<PlannedMutant> one, Generated(*harness_));
  ASSERT_OK_AND_ASSIGN(std::vector<PlannedMutant> again, Generated(*harness_));
  EXPECT_EQ(KeysOf(again), KeysOf(one));
  harness_->flags().seed = 2;
  ASSERT_OK_AND_ASSIGN(std::vector<PlannedMutant> other, Generated(*harness_));
  EXPECT_THAT(KeysOf(other), Ne(KeysOf(one)));
  for (const std::string &function : FunctionsOf(one)) {
    EXPECT_THAT(absl::c_count_if(one,
                                 [&](const PlannedMutant &planned) {
                                   return planned.mutant.function == function;
                                 }),
                Le(2));
  }
  constexpr int kMost = 5;
  harness_->flags().max_mutants = kMost;
  EXPECT_THAT(Generated(*harness_), IsOkAndHolds(SizeIs(kMost)));
}

// The groups are every mutant, each once, and an added definition moves none.
TEST_F(GenerateTlaTest, TheGroupsTileEveryMutant) {
  using Groups = std::vector<absl::btree_set<MutantIdentity>>;
  ASSERT_OK_AND_ASSIGN(Groups before, EveryGroup());
  std::vector<MutantIdentity> tiled;
  for (const auto &group : before) {
    absl::c_copy(group, std::back_inserter(tiled));
  }
  std::vector<MutantIdentity> all;
  for (const PlannedMutant &planned : All()) all.push_back(IdentityOf(planned));
  EXPECT_THAT(tiled, UnorderedElementsAreArray(all));

  ASSERT_THAT(
      WriteStringToFile(
          absl::StrCat(harness_->repository().path(), "/formal/tiny.tla"),
          absl::StrReplaceAll(tiny_,
                              {{"Next == Inc",
                                "Dec ==\n    /\\ x > 0\n    /\\ x' = x - "
                                "1\n    /\\ log' = x\n\nNext == Inc"}})),
      IsOk());
  ASSERT_OK_AND_ASSIGN(Groups after, EveryGroup());
  size_t added = 0;
  for (size_t i = 0; i < before.size(); ++i) {
    EXPECT_TRUE(absl::c_includes(after[i], before[i])) << i + 1;
    added += after[i].size() - before[i].size();
  }
  EXPECT_THAT(added, Gt(0));
}

TEST_F(GenerateTlaTest, AGroupLeavesNoChoice) {
  MutateFlags given = harness_->flags();
  given.group = "1/7";
  for (std::string_view name :
       {"seed", "per_function", "max_mutants", "all", "range"}) {
    MutateFlags &flags = harness_->flags();
    flags = given;
    if (name == "seed") flags.seed = 1;
    if (name == "per_function") flags.per_function = 2;
    if (name == "max_mutants") flags.max_mutants = 1;
    if (name == "all") flags.all = true;
    if (name == "range") flags.range = "HEAD~1..HEAD";
    EXPECT_THAT(Generated(*harness_),
                StatusIs(absl::StatusCode::kInvalidArgument,
                         HasSubstr(absl::StrCat("no --", name))));
  }
  harness_->flags() = given;
  harness_->flags().group = "8/7";
  EXPECT_THAT(Generated(*harness_),
              StatusIs(absl::StatusCode::kInvalidArgument));
}

TEST_F(GenerateTlaTest, LooksAtTheEquivalentsOfItsLanguageAlone) {
  std::vector<PlannedMutant> mutants = All();
  ASSERT_THAT(mutants, Not(IsEmpty()));
  Mutant first = mutants[0].mutant;
  harness_->flags().equivalent = harness_->PathOf("equivalent.txt");
  std::string of_cpp = OneSpaced(
      R"js({"file": "dcfs/x.cc", "function": "F", "op": "negate-if",
            "before": "a", "after": "b", "reason": "C++"})js");
  auto entry = [&](std::string_view function) {
    JsonObject json;
    json.AddText("file", first.file);
    json.AddText("function", function);
    json.AddText("op", first.op);
    json.AddText("before", first.before);
    json.AddText("after", first.replacement);
    json.AddNumber("nth", first.nth);
    json.AddText("reason", "why");
    return absl::StrCat(json.ToString(), "\n");
  };
  ASSERT_THAT(WriteStringToFile(harness_->flags().equivalent,
                                absl::StrCat(entry(first.function), of_cpp)),
              IsOk());
  ASSERT_OK_AND_ASSIGN(mutants, Generated(*harness_));
  EXPECT_THAT(harness_->log(), Not(HasSubstr("matches no mutant")));
  EXPECT_EQ(absl::c_count_if(mutants,
                             [](const PlannedMutant &planned) {
                               return planned.reason == "why";
                             }),
            1);
  ASSERT_THAT(WriteStringToFile(harness_->flags().equivalent, entry("gone")),
              IsOk());
  EXPECT_THAT(Generated(*harness_), IsOk());
  EXPECT_THAT(harness_->log(), HasSubstr("matches no mutant"));
}

TEST_F(GenerateTlaTest, TakesTheDefinitionsThatTheRangeTouches) {
  ASSERT_THAT(harness_->repository().Commit(
                  {{"formal/tiny.tla",
                    absl::StrReplaceAll(tiny_, {{"Logged == log <= 3",
                                                 "Logged == log <= 2"}})}}),
              IsOk());
  harness_->flags().range = "HEAD~1..HEAD";
  ASSERT_OK_AND_ASSIGN(std::vector<PlannedMutant> mutants,
                       Generated(*harness_));
  EXPECT_THAT(FunctionsOf(mutants), ElementsAre("Logged"));
  // A clone may lack the base, and the log says that the run is narrower.
  harness_->flags().range = "0000000000000000000000000000000000000000..HEAD";
  ASSERT_OK_AND_ASSIGN(mutants, Generated(*harness_));
  EXPECT_THAT(FunctionsOf(mutants), ElementsAre("Logged"));
  EXPECT_THAT(harness_->log(), HasSubstr("is not in this checkout"));
}

TEST_F(GenerateTlaTest, ReportsEachStepThatFails) {
  harness_->host().Fake(
      "gate", [](const ProgramRequest &) { return ProgramOutcome(); });
  ASSERT_THAT(harness_->repository().Commit(
                  {{"formal/tiny.tla",
                    absl::StrReplaceAll(tiny_, {{"x < 3", "x < 4"}})}}),
              IsOk());
  harness_->flags().range = "HEAD~1..HEAD";
  harness_->flags().out = harness_->PathOf("mutants.json");
  harness_->ExpectEachFailedStepIsReported("generate");
  harness_->flags().max_mutants = 1;
  harness_->ExpectEachFailedStepIsReported("changed");
}

TEST_F(GenerateTlaTest, ReportsEachFileThatIsBad) {
  harness_->flags().out = harness_->PathOf("mutants.json");
  harness_->ExpectEachBadFileIsReported(
      "generate", {&MutateFlags::scope, &MutateFlags::arid, &MutateFlags::sets,
                   &MutateFlags::equivalent, &MutateFlags::lang,
                   &MutateFlags::group, &MutateFlags::range});
  harness_->flags().range = "HEAD..HEAD";
  harness_->ExpectEachBadFileIsReported(
      "changed", {&MutateFlags::arid, &MutateFlags::equivalent});
}

TEST_F(GenerateTlaTest, ReportsAModuleThatCannotBeRead) {
  std::string formal = absl::StrCat(harness_->repository().path(), "/formal/");
  std::string file = absl::StrCat(formal, "tiny.tla");
  ASSERT_THAT(
      WriteStringToFile(
          file, absl::StrCat(tiny_, "\n\\* mutation: arid begin why\n")),
      IsOk());
  EXPECT_THAT(Generated(*harness_), StatusIs(absl::StatusCode::kInvalidArgument,
                                             HasSubstr("formal/tiny.tla: ")));
  // A directory has the name of a configuration, or of a module of this one.
  ASSERT_THAT(WriteStringToFile(file, tiny_), IsOk());
  ASSERT_THAT(MakeDirectory(absl::StrCat(formal, "odd.cfg")), IsOk());
  EXPECT_THAT(Generated(*harness_), Not(IsOk()));
  ASSERT_THAT(MakeDirectory(absl::StrCat(formal, "sub.tla")), IsOk());
  ASSERT_THAT(WriteStringToFile(file, "EXTENDS sub\n\nA == 1\n"), IsOk());
  EXPECT_THAT(Generated(*harness_), Not(IsOk()));
}

TEST_F(GenerateTlaTest, ChangedRunsWhatTheRangeTouches) {
  harness_->host().Fake(
      "gate", [](const ProgramRequest &) { return ProgramOutcome(); });
  harness_->flags().max_mutants = 0;
  harness_->flags().range = "HEAD~1..HEAD";
  ASSERT_THAT(harness_->repository().Commit({{"README", "x\n"}}), IsOk());
  EXPECT_THAT(harness_->Run("changed"), IsOkAndHolds(0));
  EXPECT_THAT(harness_->printed(),
              HasSubstr("no mutants: the range touches no function"));
  EXPECT_THAT(harness_->host().CallsOf("gate"), IsEmpty());

  ASSERT_THAT(harness_->repository().Commit(
                  {{"formal/tiny.tla",
                    absl::StrReplaceAll(tiny_, {{"x < 3", "x < 4"},
                                                {"log <= 3", "log <= 2"}})}}),
              IsOk());
  harness_->flags().shard = "1/2";
  EXPECT_THAT(harness_->Run("changed"), IsOkAndHolds(0));
  ASSERT_OK_AND_ASSIGN(std::string json,
                       ReadFileToString(absl::StrCat(harness_->flags().result,
                                                     ".mutants.json")));
  ASSERT_OK_AND_ASSIGN(std::vector<PlannedMutant> mutants, ParseMutants(json));
  EXPECT_THAT(FunctionsOf(mutants), ElementsAre("Inc", "Logged"));
  EXPECT_THAT(harness_->Results(),
              IsOkAndHolds(SizeIs((mutants.size() + 1) / 2)));

  harness_->flags().max_mutants = 1;
  harness_->flags().shard = {};
  EXPECT_THAT(harness_->Run("changed"), IsOkAndHolds(0));
  EXPECT_THAT(harness_->Results(), IsOkAndHolds(SizeIs(1)));
  EXPECT_THAT(harness_->log(), HasSubstr(" not run (over the budget)"));
}

// The model of dcfs, whose mutants the rotation has shared out since
// 2026-12-24.
TEST(RealScopeTest, TheGroupsOfTheModelsAreEven) {
  std::vector<std::string> paths =
      absl::StrSplit(ScriptEnv("SCOPE_MODULES"), ' ');
  absl::btree_map<std::string, std::string> files;
  for (const std::string &path : paths) {
    ASSERT_OK_AND_ASSIGN(files[path], ScriptReadFile(path));
  }
  ASSERT_OK_AND_ASSIGN(std::unique_ptr<CommandHarness> harness,
                       CommandHarness::Create("real", files));
  harness->flags().lang = "tla";
  harness->flags().scope = ScriptPathFromEnv("TLA_SCOPE");
  harness->flags().arid = ScriptPathFromEnv("TLA_ARID");
  harness->flags().sets = ScriptPathFromEnv("TLA_SETS");
  std::vector<double> sizes;
  double sum = 0;
  for (int group = 1; group <= kGroups; ++group) {
    harness->flags().group = absl::StrCat(group, "/", kGroups);
    ASSERT_OK_AND_ASSIGN(std::vector<PlannedMutant> mine, Generated(*harness));
    sizes.push_back(static_cast<double>(mine.size()));
    sum += sizes.back();
  }
  // The whole scope, not a corner of it.
  EXPECT_THAT(harness->log(), Not(HasSubstr("not in this tree")));
  EXPECT_THAT(sum, Gt(5000));
  EXPECT_THAT(sizes,
              Each(AllOf(Gt(0.75 * sum / kGroups), Lt(1.25 * sum / kGroups))));
}

TEST(RealScopeTest, HasTheModelsAndNotTheirHarness) {
  ASSERT_OK_AND_ASSIGN(std::string text,
                       ScriptReadFile(ScriptPathFromEnv("TLA_SCOPE")));
  ASSERT_OK_AND_ASSIGN(std::vector<std::string> modules, ParseTlaScope(text));
  EXPECT_THAT(modules, Contains("formal/dcfs.tla"));
  EXPECT_THAT(modules, Contains("formal/Trace.tla"));
  EXPECT_THAT(modules,
              Each(AllOf(Not(HasSubstr("/MC")), Not(HasSubstr("known_bugs")))));
  EXPECT_THAT(ParseTlaScope("file x y\n"),
              StatusIs(absl::StatusCode::kInvalidArgument));
  ASSERT_OK_AND_ASSIGN(text, ScriptReadFile(ScriptPathFromEnv("CPP_SCOPE")));
  ASSERT_OK_AND_ASSIGN(std::vector<CppScopeFile> files, ParseCppScope(text));
  EXPECT_THAT(files, Contains(Field(&CppScopeFile::file, "dcfs/backing.cc")));
  EXPECT_THAT(files,
              Contains(Field(&CppScopeFile::file, "dcfs/dir_cache_fs.cc")));
}

TEST(DefaultPhasesTest, AreTheTiersOfTheLanguage) {
  EXPECT_THAT(
      DefaultPhases(MutantLanguage::kTla, /*small_only=*/false),
      ElementsAre(
          ElementsAre("--build_tests_only", "--config=fast", "//formal/..."),
          ElementsAre("--build_tests_only", "--test_size_filters=small,medium",
                      "//formal/...")));
  EXPECT_THAT(DefaultPhases(MutantLanguage::kTla, /*small_only=*/true),
              ElementsAre(ElementsAre("--build_tests_only", "--config=fast",
                                      "//formal/...")));
  EXPECT_THAT(DefaultPhases(MutantLanguage::kCpp, /*small_only=*/true),
              Contains(ElementsAre("--build_tests_only", "--config=fast",
                                   "//dcfs/...")));
  EXPECT_THAT(ParsePhases("--config=fast //a/... ; //b:c"),
              ElementsAre(ElementsAre("--config=fast", "//a/..."),
                          ElementsAre("//b:c")));
}

TEST(CompileArgumentsTest, TakesTheActionOfTheBuiltConfiguration) {
  std::string actions = R"js({"actions": [
      {"arguments": ["clang", "-isystem", "bazel-out/k8-opt/bin/k/include",
                     "-c", "f/w.cc", "-o", "bazel-out/k8-opt/bin/w.o"]},
      {"arguments": ["clang", "-isystem", "bazel-out/k8/bin/k/include", "-MD",
                     "-MF", "bazel-out/k8/bin/w.d", "-c", "f/w.cc", "-o",
                     "bazel-out/k8/bin/w.o"]}]})js";
  EXPECT_THAT(CompileArguments(actions, "bazel-out/k8/bin", "f/w.cc"),
              IsOkAndHolds(ElementsAre("clang", "-isystem",
                                       "bazel-out/k8/bin/k/include")));
  EXPECT_THAT(CompileArguments(actions, "bazel-out/k8-dbg/bin", "f/w.cc"),
              StatusIs(absl::StatusCode::kNotFound));
  EXPECT_THAT(CompileArguments(actions, "bazel-out/k8/bin", "f/other.cc"),
              StatusIs(absl::StatusCode::kNotFound));
}

TEST(CompileArgumentsTest, PassesOverWhatIsNotOfItsKind) {
  EXPECT_THAT(CompileArguments("{}", "out", "a.cc"),
              StatusIs(absl::StatusCode::kInternal));
  EXPECT_THAT(
      CompileArguments(
          R"js({"actions": [{}, {"arguments": [1, "a.cc", "out/x"]}]})js",
          "out", "a.cc"),
      IsOkAndHolds(ElementsAre("a.cc", "out/x")));
}

constexpr std::string_view kCppSource =
    "#include \"dcfs/a.h\"\n"
    "namespace dcfs {\n"
    "bool Less(int a, int b) {\n"
    "  if (a < b) return true;\n"
    "  return false;\n"
    "}\n"
    "}  // namespace dcfs\n";

class GenerateCppTest : public ::testing::Test {
 protected:
  void SetUp() override { Create("// Copyright\n"); }

  void Create(std::string_view header) {
    std::string name =
        ::testing::UnitTest::GetInstance()->current_test_info()->name();
    ASSERT_OK_AND_ASSIGN(
        harness_,
        CommandHarness::Create(name, {{"dcfs/a.cc", std::string(kCppSource)},
                                      {"dcfs/a.h", std::string(header)},
                                      {"dcfs/b.cc", "int b;\n"},
                                      {"dcfs/stray.cc", "int stray;\n"},
                                      {"tools/mutation/scope.txt",
                                       "file dcfs/a.cc //dcfs:a\n  all\n"},
                                      {"tools/mutation/arid.txt", ""}}));
    harness_->flags().all = true;
    harness_->flags().problems_out = harness_->PathOf("problems.txt");
    harness_->flags().skipped_out = harness_->PathOf("skipped.json");
    harness_->host().Fake("gate", [this](const ProgramRequest &request) {
      return Bazel(request);
    });
    harness_->host().Fake("clang", [this](const ProgramRequest &request) {
      return Clang(request);
    });
  }

  absl::StatusOr<ProgramOutcome> Bazel(const ProgramRequest &request) {
    std::string command = absl::StrJoin(request.argv, " ");
    if (absl::StrContains(command, " info execution_root")) {
      return ProgramOutcome{
          .output = absl::StrCat(harness_->repository().path(), "\n")};
    }
    if (absl::StrContains(command, " info bazel-bin")) {
      return ProgramOutcome{.output = "/x/bazel-out/k8/bin\n"};
    }
    if (!nonsense_of_.empty() && absl::StrContains(command, nonsense_of_)) {
      return ProgramOutcome{.output = "nonsense\n"};
    }
    if (absl::StrContains(command, " aquery ")) return Actions(command);
    if (absl::StrContains(command, " query ")) return Query();
    if (!absl::StrContains(command, " build ")) return ProgramOutcome();
    prepared_.push_back(request.argv.back());
    return ProgramOutcome{.exit_code = build_exit_code_, .output = "boom"};
  }

  static ProgramOutcome Actions(std::string_view command) {
    // `//dcfs:a)` compiles dcfs/a.cc.
    std::string label(command.substr(command.find("//") + 2));
    std::string source =
        absl::StrReplaceAll(label.substr(0, label.find(')')), {{":", "/"}});
    return {.output = absl::StrCat(
                R"js({"actions": [{"arguments": ["clang", "-I.", "-c",
                      ")js",
                source, R"js(.cc", "-o", "bazel-out/k8/bin/o.o"]}]})js")};
  }

  static ProgramOutcome Query() {
    std::string printed;
    for (std::string_view name : {"a", "b"}) {
      absl::StrAppend(
          &printed, R"js({"rule": {"name": "//dcfs:)js", name,
          R"js(", "ruleClass": "cc_library", "attribute": [{"name": "srcs", )js",
          R"js("stringListValue": ["//dcfs:)js", name, ".cc\"",
          name == "a" ? ", \"//dcfs:a.h\"" : "", "]}]}}\n");
    }
    return {.output = printed};
  }

  absl::StatusOr<ProgramOutcome> Clang(const ProgramRequest &request) const {
    if (nonsense_of_ == "clang") return ProgramOutcome{.output = "nonsense"};
    if (clang_refuses_ && request.argv.back() == "dcfs/b.cc") {
      return ProgramOutcome{.exit_code = 1};
    }
    ASSIGN_OR_RETURN(std::string clang,
                     ProgramOfEnv("CLANG_FILES", "/bin/clang"));
    std::vector<std::string> arguments = {"--no-default-config", "-nostdinc",
                                          "-std=c++20"};
    arguments.insert(arguments.end(), request.argv.begin() + 1,
                     request.argv.end());
    ASSIGN_OR_RETURN(ScriptOutcome printed,
                     RunScript(clang, arguments,
                               {.capture = ScriptCapture::kStdout,
                                .directory = request.directory}));
    return ProgramOutcome{.exit_code = printed.exit_code,
                          .output = std::move(printed.output)};
  }

  std::string Problems() {
    absl::StatusOr<std::string> text =
        ReadFileToString(harness_->flags().problems_out);
    EXPECT_THAT(text, IsOk());
    return text.ok() ? *text : "";
  }

  absl_nonnull std::unique_ptr<CommandHarness> harness_;
  std::vector<std::string> prepared_;  // the targets, as they were built
  int build_exit_code_ = 0;
  bool clang_refuses_ = false;  // to parse b.cc
  // Part of the command that prints no JSON, if any.
  std::string_view nonsense_of_;
};

TEST_F(GenerateCppTest, MutatesTheFilesOfTheScope) {
  ASSERT_OK_AND_ASSIGN(std::vector<PlannedMutant> mutants,
                       Generated(*harness_));
  ASSERT_THAT(mutants, Not(IsEmpty()));
  EXPECT_THAT(FunctionsOf(mutants), ElementsAre("Less"));
  EXPECT_EQ(mutants[0].target, "//dcfs:a");
  EXPECT_THAT(prepared_, ElementsAre("//dcfs:a"));
  // The headers that a build with a remote cache makes must be here.
  EXPECT_THAT(harness_->host().CallsOf("gate"),
              Contains(AllOf(HasSubstr("--output_groups=compilation_"
                                       "prerequisites_INTERNAL_"),
                             HasSubstr("--remote_download_toplevel"))));
}

TEST_F(GenerateCppTest, TakesOnlyTheOperatorsOfTheFlag) {
  harness_->flags().operators = {"drop-branch"};
  harness_->flags().equivalent = harness_->PathOf("equivalent.txt");
  ASSERT_THAT(
      WriteStringToFile(harness_->flags().equivalent,
                        OneSpaced(R"js({"file": "dcfs/a.cc", "function": "Less",
                          "op": "relational >", "before": ">", "after": ">=",
                          "reason": "r"})js")),
      IsOk());
  ASSERT_OK_AND_ASSIGN(std::vector<PlannedMutant> mutants,
                       Generated(*harness_));
  EXPECT_THAT(mutants, SizeIs(2));
  for (const PlannedMutant &planned : mutants) {
    EXPECT_TRUE(planned.drops_branch());
  }
  // An entry of an operator that was not asked for tells nothing.
  EXPECT_THAT(harness_->log(), Not(HasSubstr("matches no mutant")));
  harness_->flags().operators = {"nonesuch"};
  EXPECT_THAT(Generated(*harness_),
              StatusIs(absl::StatusCode::kInvalidArgument));
}

TEST_F(GenerateCppTest, TakesTheFilesOfTheGraph) {
  harness_->flags().from_graph = true;
  ASSERT_OK_AND_ASSIGN(std::vector<PlannedMutant> mutants,
                       Generated(*harness_));
  EXPECT_THAT(FunctionsOf(mutants), ElementsAre("Less"));
  // A file without a branch is no problem.
  EXPECT_THAT(Problems(), StartsWith("dcfs/stray.cc: no rule owns it"));
  EXPECT_THAT(harness_->log(), HasSubstr("dcfs/a.h: 0 functions, 0 mutants"));
  // Of the targets, a.cc and a.h share one.
  EXPECT_THAT(prepared_, ElementsAre("//dcfs:a", "//dcfs:b"));
}

TEST_F(GenerateCppTest, ReportsEachStepThatFails) {
  harness_->flags().out = harness_->PathOf("mutants.json");
  harness_->ExpectEachFailedStepIsReported("generate");
  harness_->flags().from_graph = true;
  harness_->ExpectEachFailedStepIsReported("generate");
}

TEST_F(GenerateCppTest, ReportsEachFileThatIsBad) {
  harness_->flags().out = harness_->PathOf("mutants.json");
  harness_->ExpectEachBadFileIsReported(
      "generate",
      {&MutateFlags::scope, &MutateFlags::arid, &MutateFlags::equivalent,
       &MutateFlags::lang, &MutateFlags::group, &MutateFlags::range});
}

TEST_F(GenerateCppTest, NamesAFileOfTheGraphThatClangRefuses) {
  harness_->flags().from_graph = true;
  clang_refuses_ = true;
  EXPECT_THAT(Generated(*harness_), IsOkAndHolds(Not(IsEmpty())));
  EXPECT_THAT(Problems(), HasSubstr("dcfs/b.cc: could not be parsed"));
}

// The header is included where an #if is false.
TEST_F(GenerateCppTest, NamesAHeaderWhoseBranchesClangDoesNotSee) {
  Create("#if 0\ninline int f(int x) { if (x) return 1; }\n#endif\n");
  harness_->flags().from_graph = true;
  EXPECT_THAT(Generated(*harness_), IsOk());
  EXPECT_THAT(Problems(), HasSubstr("dcfs/a.h: its text has an `if (`"));
}

TEST_F(GenerateCppTest, MutatesAHeaderWithFunctions) {
  Create(
      "namespace dcfs {\n"
      "inline bool InHeader(int a) {\n"
      "  if (a < 3) return true;\n"
      "  return false;\n"
      "}\n"
      "}  // namespace dcfs\n");
  harness_->flags().from_graph = true;
  ASSERT_OK_AND_ASSIGN(std::vector<PlannedMutant> mutants,
                       Generated(*harness_));
  EXPECT_THAT(FunctionsOf(mutants), Contains("InHeader"));
}

TEST_F(GenerateCppTest, ReportsAProgramThatPrintsNonsense) {
  harness_->flags().from_graph = true;
  for (std::string_view command : {" aquery ", " query ", "clang"}) {
    nonsense_of_ = command;
    EXPECT_THAT(Generated(*harness_), Not(IsOk())) << command;
  }
}

TEST_F(GenerateCppTest, PassesOverAnIncludeThatIsNotThere) {
  ASSERT_THAT(WriteStringToFile(
                  absl::StrCat(harness_->repository().path(), "/dcfs/a.cc"),
                  "#if 0\n#include \"dcfs/gone.h\"\n#endif\nint a;\n"),
              IsOk());
  harness_->flags().from_graph = true;
  EXPECT_THAT(Generated(*harness_), IsOk());
  EXPECT_THAT(Problems(), HasSubstr("dcfs/a.h: "));
}

TEST_F(GenerateCppTest, AFileOfTheScopeMustBeThere) {
  std::string scope =
      absl::StrCat(harness_->repository().path(), "/tools/mutation/scope.txt");
  ASSERT_THAT(WriteStringToFile(scope, "file dcfs/gone.cc //dcfs:a\n  all\n"),
              IsOk());
  EXPECT_THAT(Generated(*harness_), StatusIs(absl::StatusCode::kNotFound));
}

// clang prints the declarations of the scope alone.
TEST_F(GenerateCppTest, TheNamespaceOfBedrockIsItsOwn) {
  std::string root = harness_->repository().path();
  ASSERT_THAT(ScriptWriteFile(absl::StrCat(root, "/bedrock/b.cc"),
                              "namespace bedrock {\n"
                              "bool Same(int a) { return a == 1; }\n"
                              "}  // namespace bedrock\n"),
              IsOk());
  ASSERT_THAT(WriteStringToFile(absl::StrCat(root, "/tools/mutation/scope.txt"),
                                "file bedrock/b.cc //bedrock:b\n  all\n"),
              IsOk());
  EXPECT_THAT(Generated(*harness_), IsOk());
  EXPECT_THAT(harness_->host().CallsOf("clang"),
              Contains(HasSubstr("-ast-dump-filter=bedrock::")));
}

TEST_F(GenerateCppTest, AFileOfTheScopeMustParse) {
  ASSERT_THAT(WriteStringToFile(absl::StrCat(harness_->repository().path(),
                                             "/tools/mutation/scope.txt"),
                                "file dcfs/b.cc //dcfs:b\n  all\n"),
              IsOk());
  clang_refuses_ = true;
  EXPECT_THAT(Generated(*harness_),
              StatusIs(absl::StatusCode::kInternal, HasSubstr("dcfs/b.cc")));
}

TEST_F(GenerateCppTest, AFailedBuildIsAnError) {
  harness_->flags().from_graph = true;
  build_exit_code_ = 1;
  EXPECT_THAT(Generated(*harness_),
              StatusIs(absl::StatusCode::kInternal, HasSubstr("boom")));
}

TEST_F(GenerateCppTest, CountsTheBranchesThatHaveNoMutant) {
  ASSERT_THAT(WriteStringToFile(
                  absl::StrCat(harness_->repository().path(), "/dcfs/a.cc"),
                  "namespace dcfs {\n"
                  "int F() {\n"
                  "  if constexpr (sizeof(int) < 3) return 1;\n"
                  "  return 2;\n"
                  "}\n"
                  "}  // namespace dcfs\n"),
              IsOk());
  harness_->flags().operators = {"drop-branch"};
  EXPECT_THAT(Generated(*harness_), IsOkAndHolds(IsEmpty()));
  EXPECT_THAT(ReadFileToString(harness_->flags().skipped_out),
              IsOkAndHolds(HasSubstr("if constexpr")));
  // The report counts them.
  harness_->flags().plan_skipped = harness_->flags().skipped_out;
  std::string results = harness_->PathOf("none.json");
  ASSERT_THAT(WriteStringToFile(results, "[]"), IsOk());
  EXPECT_THAT(harness_->Run("report", {results}), IsOkAndHolds(0));
  EXPECT_THAT(harness_->printed(), HasSubstr(" branches not mutated"));
}

class ReportCommandTest : public ::testing::Test {
 protected:
  void SetUp() override {
    std::string name =
        ::testing::UnitTest::GetInstance()->current_test_info()->name();
    ASSERT_OK_AND_ASSIGN(harness_,
                         CommandHarness::Create(name, {{"README", "x\n"}}));
    MutateFlags &flags = harness_->flags();
    flags.shards_dir = harness_->PathOf("shards");
    flags.groups_dir = harness_->PathOf("groups");
    flags.merged_out = harness_->PathOf("merged.json");
    flags.survivors_out = harness_->PathOf("survivors.txt");
    flags.badge_out = harness_->PathOf("badge.md");
    flags.group = "2/7";
    ASSERT_THAT(MakeDirectory(flags.shards_dir), IsOk());
    ASSERT_THAT(MakeDirectory(flags.groups_dir), IsOk());
  }

  static MutantResult Result(MutantStatus status, int line) {
    return {.planned =
                TestMutant({.line = line, .before = absl::StrCat("x", line)}),
            .status = status,
            .seconds = 1};
  }

  // The one shard of the language, which did the first `done` of its mutants.
  void PutShard(std::string_view language, std::vector<MutantResult> results,
                size_t done) {
    std::vector<PlannedMutant> mutants;
    mutants.reserve(results.size());
    for (const MutantResult &result : results) {
      mutants.push_back(result.planned);
    }
    std::string stem = absl::StrCat(harness_->flags().shards_dir, "/rotation-",
                                    language, "-1of1");
    ASSERT_THAT(ScriptWriteFile(absl::StrCat(stem, ".manifest.json"),
                                ManifestJson(ManifestOf(mutants, mutants))),
                IsOk());
    results.resize(done);
    ASSERT_THAT(
        ScriptWriteFile(absl::StrCat(stem, ".json"), ResultsJson(results)),
        IsOk());
  }

  void PutGroup(int group, const std::vector<MutantResult> &results) {
    ASSERT_THAT(ScriptWriteFile(absl::StrCat(harness_->flags().groups_dir, "/",
                                             group, "/group.json"),
                                ResultsJson(results)),
                IsOk());
  }

  absl_nonnull std::unique_ptr<CommandHarness> harness_;
};

const MutantStatus kKilled = MutantStatus::kKilled;
const MutantStatus kSurvived = MutantStatus::kSurvived;

TEST_F(ReportCommandTest, ReportMergesFiles) {
  std::vector<std::string> files;
  for (int line : {1, 2}) {
    files.push_back(harness_->PathOf(absl::StrCat(line, ".json")));
    std::vector<MutantResult> results = {Result(kSurvived, line)};
    ASSERT_THAT(WriteStringToFile(files.back(), ResultsJson(results)), IsOk());
  }
  harness_->flags().shards_dir = {};
  EXPECT_THAT(harness_->Run("report", files), IsOkAndHolds(0));
  EXPECT_THAT(harness_->printed(),
              HasSubstr("| **all** | 0 | 2 | 0 | 0 | 0 | 0 | 2 |"));
  EXPECT_THAT(ReadFileToString(harness_->flags().merged_out),
              IsOkAndHolds(HasSubstr("x2")));
  EXPECT_THAT(harness_->Run("report"),
              StatusIs(absl::StatusCode::kInvalidArgument));
}

TEST_F(ReportCommandTest, ReportOfShardsSaysWhatIsMissing) {
  harness_->flags().plan_problems = harness_->PathOf("problems.txt");
  ASSERT_THAT(WriteStringToFile(harness_->flags().plan_problems,
                                "dcfs/stray.cc: no rule owns it\n"),
              IsOk());
  std::vector<MutantResult> results = {Result(kKilled, 1), Result(kKilled, 2)};
  PutShard("cpp", results, 2);
  EXPECT_THAT(harness_->Run("report"), IsOkAndHolds(0));
  EXPECT_THAT(harness_->printed(),
              AllOf(HasSubstr("dcfs/stray.cc: no rule owns it"),
                    Not(HasSubstr("incomplete"))));
  PutShard("cpp", results, 1);
  EXPECT_THAT(harness_->Run("report"), IsOkAndHolds(1));
  EXPECT_THAT(harness_->printed(),
              HasSubstr("cpp shard 1 of 1 is missing 1 of its 2 mutants"));
}

TEST_F(ReportCommandTest, RotationReplacesTheGroupsLastResults) {
  PutGroup(1, {Result(kKilled, 1), Result(kSurvived, 2)});
  PutGroup(2, {Result(kSurvived, 2)});
  PutShard("cpp", {Result(kSurvived, 1)}, 1);
  PutShard("tla", {}, 0);
  harness_->flags().previous_label = "last week";
  EXPECT_THAT(harness_->Run("rotation"), IsOkAndHolds(0));
  EXPECT_THAT(harness_->printed(), AllOf(HasSubstr("group 2 (last week)"),
                                         HasSubstr("New survivors (1)"),
                                         HasSubstr("Survivors gone (1)")));
  EXPECT_THAT(
      ReadFileToString(harness_->flags().badge_out),
      IsOkAndHolds(AllOf(HasSubstr("| **all** | 1 | 2 | 0 | 0 | 0 | 0 | 3 |"),
                         HasSubstr("Rests on 2 of 7 groups: 1, 2."))));
  EXPECT_THAT(ReadFileToString(harness_->flags().survivors_out),
              IsOkAndHolds(HasSubstr("SURVIVOR dcfs/a.cc:1")));
  EXPECT_THAT(ReadFileToString(harness_->flags().merged_out),
              IsOkAndHolds(HasSubstr("survived")));
}

TEST_F(ReportCommandTest, AnIncompleteRotationKeepsTheLastResults) {
  std::vector<MutantResult> results = {Result(kKilled, 1), Result(kKilled, 2)};
  PutGroup(2, results);
  PutShard("cpp", results, 1);
  PutShard("tla", {}, 0);
  EXPECT_THAT(harness_->Run("rotation"), IsOkAndHolds(kMutateError));
  EXPECT_THAT(harness_->printed(), HasSubstr("Not compared"));
  EXPECT_THAT(
      ReadFileToString(harness_->flags().badge_out),
      IsOkAndHolds(HasSubstr("| **all** | 2 | 0 | 0 | 0 | 0 | 0 | 2 |")));
  EXPECT_THAT(ReadFileToString(harness_->flags().merged_out), Not(IsOk()));
}

TEST_F(ReportCommandTest, ReportsEachFileThatIsBad) {
  PutShard("cpp", {}, 0);
  PutShard("tla", {}, 0);
  harness_->ExpectEachBadFileIsReported(
      "rotation", {&MutateFlags::group, &MutateFlags::shards_dir});
  harness_->flags().groups_dir = harness_->PathOf("bad");
  EXPECT_THAT(harness_->Run("rotation"), Not(IsOk()));
  harness_->ExpectEachBadFileIsReported(
      "report", {&MutateFlags::plan_skipped, &MutateFlags::shards_dir});
  harness_->flags().plan_problems = harness_->flags().shards_dir;
  EXPECT_THAT(harness_->Run("report"), Not(IsOk()));
  harness_->flags().shards_dir = {};
  EXPECT_THAT(harness_->Run("report", {harness_->PathOf("gone")}), Not(IsOk()));
  EXPECT_THAT(harness_->Run("report", {harness_->PathOf("bad")}), Not(IsOk()));
}

TEST_F(ReportCommandTest, ReportCountsTheSkippedThatHaveANumber) {
  PutShard("cpp", {}, 0);
  harness_->flags().plan_skipped = harness_->PathOf("skipped.json");
  ASSERT_THAT(WriteStringToFile(harness_->flags().plan_skipped,
                                R"js({"why": 3, "odd": "x"})js"),
              IsOk());
  EXPECT_THAT(harness_->Run("report"), IsOkAndHolds(0));
  EXPECT_THAT(harness_->printed(),
              AllOf(HasSubstr("why"), Not(HasSubstr("odd"))));
}

TEST_F(ReportCommandTest, ReachNamesATestOfAnotherTree) {
  MutateFlags &flags = harness_->flags();
  flags.testlogs = harness_->PathOf("testlogs");
  flags.bep = harness_->PathOf("bep.json");
  flags.out = harness_->PathOf("reach.json");
  EXPECT_THAT(harness_->Run("reach"), StatusIs(absl::StatusCode::kNotFound));
  std::string events;
  for (std::string_view test : {"moved", "without_lines"}) {
    absl::StrAppend(&events, R"js({"id": {"testSummary": {"label": "//dcfs:)js",
                    test, R"js("}}, "testSummary": {"overallStatus": )js",
                    "\"PASSED\"}}\n");
  }
  ASSERT_THAT(WriteStringToFile(flags.bep, events), IsOk());
  ASSERT_THAT(
      ScriptWriteFile(absl::StrCat(flags.testlogs, "/dcfs/moved/coverage.dat"),
                      "SF:dcfs/gone.cc\nDA:2,1\nend_of_record\n"),
      IsOk());
  EXPECT_THAT(harness_->Run("reach"), IsOkAndHolds(0));
  EXPECT_THAT(harness_->log(),
              AllOf(HasSubstr("//dcfs:moved: coverage.dat is not of this tree"),
                    HasSubstr("0 tests with lines, 2 unknown")));
}

TEST_F(ReportCommandTest, ReachReadsTheTestsOfTheRun) {
  MutateFlags &flags = harness_->flags();
  flags.testlogs = harness_->PathOf("testlogs");
  flags.bep = harness_->PathOf("bep.json");
  flags.out = harness_->PathOf("reach.json");
  ASSERT_THAT(harness_->repository().Commit({{"dcfs/a.cc", "1\n2\n"}}), IsOk());
  ASSERT_THAT(
      ScriptWriteFile(absl::StrCat(flags.testlogs, "/dcfs/x_test/coverage.dat"),
                      "SF:dcfs/a.cc\nDA:2,1\nend_of_record\n"),
      IsOk());
  ASSERT_THAT(
      WriteStringToFile(
          flags.bep,
          OneSpaced(R"js({"id": {"testSummary": {"label": "//dcfs:x_test"}},
                          "testSummary": {"overallStatus": "PASSED"}})js")),
      IsOk());
  EXPECT_THAT(harness_->Run("reach"), IsOkAndHolds(0));
  EXPECT_THAT(harness_->log(),
              HasSubstr("reach: 1 tests with lines, 0 unknown, 1 lines"));
  EXPECT_THAT(ReadFileToString(flags.out),
              IsOkAndHolds(HasSubstr("dcfs/a.cc:2")));
}

TEST_F(ReportCommandTest, RefusesWhatItDoesNotKnow) {
  EXPECT_THAT(harness_->Run("nonesuch"),
              StatusIs(absl::StatusCode::kInvalidArgument));
  EXPECT_THAT(harness_->Run("run", {"file"}),
              StatusIs(absl::StatusCode::kInvalidArgument));
  EXPECT_THAT(harness_->Run("generate"),
              StatusIs(absl::StatusCode::kInvalidArgument, HasSubstr("--out")));
}

}  // namespace
}  // namespace dcfs
