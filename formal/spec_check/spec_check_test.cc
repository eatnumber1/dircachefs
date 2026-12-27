// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
// Runs the checks with $SANY_DUMP over the modules in testdata: a known-bad one
// for each failure that a check has to find, and known-good ones.
#include "formal/spec_check/spec_check.h"

#include <initializer_list>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

#include "absl/status/status_macros.h"
#include "absl/status/status_matchers.h"
#include "absl/status/statusor.h"
#include "absl/strings/str_cat.h"
#include "bedrock/testonly/assert_ok_and_assign.h"
#include "formal/spec_check/tlc_runs.h"
#include "gmock/gmock.h"
#include "gtest/gtest.h"
#include "tools/script_test.h"

namespace dcfs {
namespace {

using ::absl_testing::IsOkAndHolds;
using ::testing::ElementsAre;
using ::testing::IsEmpty;
using ::testing::MatchesRegex;
using ::testing::Not;
using ::testing::UnorderedElementsAreArray;

constexpr std::string_view kTestdata = "formal/spec_check/testdata/";

// The run of the module `spec`, a path in testdata without its ending, with the
// configuration `config` beside it, or if that is empty the one of its name.
TlcRun RunOf(std::string_view spec,
             std::initializer_list<std::string_view> sources = {},
             std::string_view config = "") {
  std::string_view directory = spec.substr(0, spec.rfind('/') + 1);
  TlcRun run = {.spec = absl::StrCat(kTestdata, spec, ".tla"),
                .config = config.empty() ? absl::StrCat(kTestdata, spec, ".cfg")
                                         : absl::StrCat(kTestdata, directory,
                                                        config, ".cfg"),
                .sources = {},
                .target = {}};
  for (std::string_view source : sources) {
    run.sources.push_back(absl::StrCat(kTestdata, directory, source, ".tla"));
  }
  return run;
}

absl::StatusOr<std::vector<SpecFinding>> Check(
    const std::vector<TlcRun> &runs) {
  // Each call has a directory of its own.
  static int calls = 0;
  ASSIGN_OR_RETURN(std::string work,
                   ScriptNewDirectory(absl::StrCat("work", ++calls)));
  ASSIGN_OR_RETURN(SpecsRead read,
                   CheckSpecs(ScriptPathFromEnv("SANY_DUMP"), work, runs));
  return std::move(read.findings);
}

// Each finding as `CHECK FILE:LINE NAME`, FILE without its directory.
absl::StatusOr<std::vector<std::string>> Findings(
    const std::vector<TlcRun> &runs) {
  ASSIGN_OR_RETURN(std::vector<SpecFinding> findings, Check(runs));
  std::vector<std::string> all;
  all.reserve(findings.size());
  for (const SpecFinding &finding : findings) {
    std::string_view file = finding.file;
    file.remove_prefix(file.rfind('/') + 1);
    all.push_back(absl::StrCat(finding.check, " ", file, ":", finding.line, " ",
                               finding.name));
  }
  return all;
}

// The messages of the findings of `run` that are about `name`. An author acts
// on the whole of one.
absl::StatusOr<std::vector<std::string>> Messages(const TlcRun &run,
                                                  std::string_view name) {
  ASSIGN_OR_RETURN(std::vector<SpecFinding> findings, Check({run}));
  std::vector<std::string> messages;
  for (const SpecFinding &finding : findings) {
    if (finding.name == name) messages.push_back(finding.message);
  }
  return messages;
}

TEST(SpecCheckTest, GoodModulesHaveNoFindings) {
  EXPECT_THAT(Findings({RunOf("good/Good", {"GoodBase", "GoodInner"})}),
              IsOkAndHolds(IsEmpty()));
  // The configuration replaces the step that has no frame by FALSE.
  EXPECT_THAT(Findings({RunOf("good/FrameFalse")}), IsOkAndHolds(IsEmpty()));
  // A record with a prime in it is a value, and a tuple is no property.
  EXPECT_THAT(Findings({RunOf("good/RecordArgument")}),
              IsOkAndHolds(IsEmpty()));
}

TEST(SpecCheckTest, AnInvariantOfOneConfigurationIsNoOrphan) {
  EXPECT_THAT(Findings({RunOf("good/Union", {}, "UnionLeft"),
                        RunOf("good/Union", {}, "UnionRight")}),
              IsOkAndHolds(IsEmpty()));
  EXPECT_THAT(Findings({RunOf("good/Union", {}, "UnionLeft")}),
              IsOkAndHolds(ElementsAre("properties Union.tla:8 Right")));
}

struct BadCase {
  std::string_view spec;
  std::vector<std::string_view> sources;
  std::vector<std::string> findings;
};

TEST(SpecCheckTest, EachBadModuleHasItsFindings) {
  std::vector<BadCase> cases = {
      {.spec = "ConstantsUnassigned",
       .sources = {},
       .findings = {"constants ConstantsUnassigned.tla:2 B"}},
      // As MC.tla extends dcfs.tla, whose constant LongNames configurations
      // once lacked.
      {.spec = "ConstantsExtended",
       .sources = {"ConstantsBase"},
       .findings = {"constants ConstantsBase.tla:2 LongNames"}},
      // A constant that an instance takes from the module it is in.
      {.spec = "ConstantsInstance",
       .sources = {"ConstantsInner"},
       .findings = {"constants ConstantsInstance.tla:3 K"}},
      {.spec = "FrameMissing",
       .sources = {},
       .findings = {"frame FrameMissing.tla:6 y"}},
      {.spec = "FrameBranch",
       .sources = {},
       .findings = {"frame FrameBranch.tla:8 y"}},
      {.spec = "FrameHelper",
       .sources = {},
       .findings = {"frame FrameHelper.tla:6 z"}},
      {.spec = "FrameReplaced",
       .sources = {},
       .findings = {"frame FrameReplaced.tla:6 y"}},
      {.spec = "FrameRecursive",
       .sources = {},
       .findings = {"frame FrameRecursive.tla:6 Loop"}},
      // FALSE as a value, in a set and in a conjunction that is a value.
      {.spec = "FalseValue",
       .sources = {},
       .findings = {"frame FalseValue.tla:6 y"}},
      {.spec = "FalseSet",
       .sources = {},
       .findings = {"frame FalseSet.tla:5 y"}},
      {.spec = "FalseConjunct",
       .sources = {},
       .findings = {"frame FalseConjunct.tla:7 y"}},
      // What the configuration puts in the place of a definition is read.
      {.spec = "ReplacedNext",
       .sources = {},
       .findings = {"frame ReplacedNext.tla:7 y"}},
      {.spec = "ReplacedUnchanged",
       .sources = {},
       .findings = {"frame ReplacedUnchanged.tla:8 y"}},
      {.spec = "ReplacedTemporal",
       .sources = {},
       .findings = {"frame ReplacedTemporal.tla:8 y"}},
      {.spec = "Orphans",
       .sources = {},
       .findings = {"properties Orphans.tla:6 Unchecked",
                    "properties Orphans.tla:7 Eventually"}},
      {.spec = "Dangling",
       .sources = {},
       .findings = {"properties Dangling.cfg:3 Ghost",
                    "properties Dangling.cfg:4 NoSuchDef",
                    "properties Dangling.cfg:5 NoSuchInv",
                    "properties Dangling.cfg:6 NoSuchProp",
                    "properties Dangling.cfg:7 Takes"}},
      // Only a definition that nothing reaches uses it.
      {.spec = "HiddenOrphan",
       .sources = {},
       .findings = {"properties HiddenOrphan.tla:7 Hidden"}},
      // The Inv that is checked is the root module's.
      {.spec = "SameName",
       .sources = {"SameNameInner"},
       .findings = {"properties SameNameInner.tla:3 Inv"}},
      // What cannot be read is a finding.
      {.spec = "Broken",
       .sources = {},
       .findings = {"read Broken.tla:4 Broken.tla"}},
      {.spec = "Aliased",
       .sources = {},
       .findings = {"read Aliased.cfg:2 Aliased.cfg"}},
      {.spec = "ArgAction",
       .sources = {},
       .findings = {"frame ArgAction.tla:5 A"}},
      {.spec = "ArgForwarded",
       .sources = {},
       .findings = {"frame ArgForwarded.tla:6 B"}},
      {.spec = "Labelled",
       .sources = {},
       .findings = {"frame Labelled.tla:5 LabelNode"}},
      {.spec = "ParamApplied",
       .sources = {},
       .findings = {"frame ParamApplied.tla:6 F"}},
      {.spec = "NoSquare",
       .sources = {},
       .findings = {"frame NoSquare.tla:5 Spec"}},
      {.spec = "ModuleConstant",
       .sources = {},
       .findings = {"read ModuleConstant.cfg:4 Inner"}},
      {.spec = "ModuleOverride",
       .sources = {},
       .findings = {"read ModuleOverride.cfg:3 Inner"}},
  };
  for (const BadCase &bad : cases) {
    SCOPED_TRACE(bad.spec);
    TlcRun run = RunOf(absl::StrCat("bad/", bad.spec));
    for (std::string_view source : bad.sources) {
      run.sources.push_back(absl::StrCat(kTestdata, "bad/", source, ".tla"));
    }
    EXPECT_THAT(Findings({run}),
                IsOkAndHolds(UnorderedElementsAreArray(bad.findings)));
  }
}

TEST(SpecCheckTest, AFindingSaysWhereItIsAndWhatToDo) {
  TlcRun run = RunOf("bad/ConstantsUnassigned");
  ASSERT_OK_AND_ASSIGN(std::vector<SpecFinding> findings, Check({run}));
  ASSERT_THAT(findings, Not(IsEmpty()));
  EXPECT_THAT(FormatSpecFinding(findings.front()),
              MatchesRegex(".*ConstantsUnassigned.tla:2: \\[constants\\] "
                           "constant B .*"));
  EXPECT_THAT(
      Messages(run, "B"),
      IsOkAndHolds(ElementsAre(absl::StrCat(
          "constant B is assigned by neither `=` nor `<-` in ", run.config,
          "; fix: assign it a value in that configuration, or remove the "
          "constant from the spec; see "
          "docs/rules/style/tla-conventions.md"))));
  run = RunOf("bad/Dangling");
  EXPECT_THAT(
      Messages(run, "Ghost"),
      IsOkAndHolds(ElementsAre(absl::StrCat(
          run.config,
          " names Ghost, which no module declares as a constant; fix: "
          "declare or define it in the spec's modules, or remove the name "
          "from the configuration; see "
          "docs/rules/style/tla-conventions.md"))));
  run = RunOf("bad/ModuleConstant");
  EXPECT_THAT(
      Messages(run, "Inner"),
      IsOkAndHolds(ElementsAre(absl::StrCat(
          run.config,
          " uses Inner (module_constant), which the checks do not read; fix: "
          "remove that entry from the configuration; see "
          "docs/rules/style/tla-conventions.md"))));
  EXPECT_THAT(
      Messages(RunOf("bad/FrameMissing"), "y"),
      IsOkAndHolds(ElementsAre(
          "action Bad does not prime y or list it in UNCHANGED; fix: prime it "
          "in that action, or list it in its UNCHANGED")));
  EXPECT_THAT(
      Messages(RunOf("bad/Orphans"), "Unchecked"),
      IsOkAndHolds(ElementsAre(
          "Unchecked is an invariant or temporal property no configuration "
          "checks and no definition a configuration reaches uses; fix: name "
          "it on an INVARIANT or PROPERTY line of a configuration, or delete "
          "the definition; see docs/rules/style/tla-conventions.md")));
}

}  // namespace
}  // namespace dcfs
