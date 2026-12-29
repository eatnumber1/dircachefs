// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
// tools/guest_test_graph.h on small graphs of its own: the XML it reads, the
// files it finds for a guest test and the CPUs it counts.
#include "tools/guest_test_graph.h"

#include <sys/types.h>

#include <optional>
#include <string>
#include <vector>

#include "absl/container/btree_map.h"
#include "absl/status/status_matchers.h"
#include "absl/status/statusor.h"
#include "absl/strings/str_cat.h"
#include "bedrock/backing_syscalls.h"
#include "bedrock/fd.h"
#include "bedrock/testonly/files.h"
#include "gmock/gmock.h"
#include "gtest/gtest.h"
#include "tools/test_environment.h"

namespace {

using dcfs::DirFd;
using ::dcfs::GuestOwnFiles;
using ::dcfs::GuestRule;
using ::dcfs::ReadGuestGraph;
using ::testing::ElementsAre;
using ::testing::HasSubstr;
using ::testing::IsEmpty;
using ::testing::UnorderedElementsAre;

constexpr int kFourCpus = 4;
constexpr int kThreeCpus = 3;

// A rule of the XML: its class, its name and the lines of its attributes.
std::string RuleXml(const std::string &kind, const std::string &name,
                    const std::string &body) {
  return absl::StrCat("<rule class=\"", kind, "\" name=\"", name, "\">\n", body,
                      "</rule>\n");
}

// A list attribute whose items are `<tag value="..."/>`.
std::string ListXml(const std::string &list, const std::string &tag,
                    const std::vector<std::string> &values) {
  std::string xml = absl::StrCat("<list name=\"", list, "\">\n");
  for (const std::string &value : values) {
    absl::StrAppend(&xml, "<", tag, " value=\"", value, "\"/>\n");
  }
  return absl::StrCat(xml, "</list>\n");
}

TEST(ReadGraphTest, OnlyAnOutsListTakesOutputs) {
  absl::btree_map<std::string, GuestRule> rules = ReadGuestGraph(RuleXml(
      "genrule", "//t:g",
      absl::StrCat("<list name=\"outs\">\n<output value=\"//t:a.out\"/>\n",
                   "<label value=\"//t:not_an_output\"/>\n</list>\n",
                   "<list name=\"srcs\">\n<output value=\"//t:b.out\"/>\n",
                   "</list>\n")));
  EXPECT_THAT(rules.at("//t:g").outs, ElementsAre("//t:a.out"));
  EXPECT_THAT(rules.at("//t:g").srcs, IsEmpty());
}

TEST(ReadGraphTest, KeepsWhatAnAliasStandsForAndEachKindOfDep) {
  absl::btree_map<std::string, GuestRule> rules = ReadGuestGraph(absl::StrCat(
      RuleXml("alias", "//t:a", "<label name=\"actual\" value=\"//t:l\"/>\n"),
      RuleXml("cc_library", "//t:l",
              "<list name=\"implementation_deps\">\n"
              "<label value=\"//t:i\"/>\n</list>\n"
              "<list name=\"deps\">\n<label value=\"//t:d\"/>\n</list>\n")));
  EXPECT_EQ(rules.at("//t:a").actual, "//t:l");
  EXPECT_THAT(rules.at("//t:l").implementation_deps, ElementsAre("//t:i"));
  EXPECT_THAT(rules.at("//t:l").deps, ElementsAre("//t:d"));
}

// The cc_binaries a _tla_trace_test's own initramfs packs, less
// bedrock's, which every guest carries, and what is no binary of the graph.
std::string TracedGraph() {
  std::string xml =
      RuleXml("_tla_trace_test", "//t:trace",
              "<string name=\"generator_name\" value=\"x\"/>\n"
              "<label name=\"initramfs\" value=\"//t:own.cpio\"/>\n");
  absl::StrAppend(
      &xml,
      RuleXml("run_program", "//t:img",
              absl::StrCat(ListXml("outs", "output", {"//t:own.cpio"}),
                           ListXml("srcs", "label",
                                   {"//t:bin", "//t:lib", "//t:absent",
                                    "@@bedrock+//test/qemu:cost_report"}))),
      RuleXml(
          "cc_binary", "//t:bin",
          ListXml("srcs", "label",
                  {"//t:bin.cc", "//dcfs/testonly:hypervisor.h", "gen.cc"}) +
              ListXml("deps", "label",
                      {"//t:lib", "//t:lib", "//t:nowhere", "@absl//x"})),
      RuleXml("cc_library", "//t:lib",
              ListXml("srcs", "label", {"//t:lib.cc"}) +
                  ListXml("deps", "label", {"//t:bin"})),
      RuleXml("cc_binary", "@@bedrock+//test/qemu:cost_report",
              ListXml("deps", "label", {"//t:base"})),
      RuleXml("cc_library", "//t:base",
              ListXml("srcs", "label", {"//t:base.cc"})));
  return xml;
}

TEST(OwnFilesTest, ATracedTestOwnsItsBinariesAndTheirLibrariesNotTheBase) {
  absl::btree_map<std::string, GuestRule> rules = ReadGuestGraph(TracedGraph());
  // The shared hypervisor.h defines a switch and gen.cc is no file of the
  // repository: neither is a file of the test; a dep is read once.
  EXPECT_THAT(GuestOwnFiles("//t:trace", rules, "/nowhere"),
              UnorderedElementsAre("//t:bin.cc", "//t:lib.cc"));
}

// A query writes a label of bedrock by its repository's canonical name, and
// this tree by the name in its MODULE.bazel.
TEST(ReadGraphTest, ALabelOfBedrockIsReadAsABuildFileWritesIt) {
  absl::btree_map<std::string, GuestRule> rules = ReadGuestGraph(RuleXml(
      "_host_sh_test", "//t:a_test",
      absl::StrCat(
          ListXml("srcs", "label",
                  {"@@bedrock+//test/qemu:run_qemu_of_a_test"}),
          ListXml("args", "string",
                  {"--modules", "$(location @@bedrock+//test/env:kernel)"}),
          "<rule-input name=\"@@bedrock+//test/env:kernel\"/>\n")));
  const GuestRule &rule = rules.at("//t:a_test");
  EXPECT_TRUE(dcfs::IsGuestTest(rule));
  EXPECT_THAT(rule.args, ElementsAre("--modules",
                                     "$(location @bedrock//test/env:kernel)"));
  EXPECT_THAT(rule.inputs, ElementsAre("@bedrock//test/env:kernel"));
}

class ScriptTest : public ::testing::Test {
 protected:
  // 0755: a directory of the test's own tree.
  static constexpr mode_t kDirectoryMode = 0755;

  void SetUp() override {
    absl::StatusOr<std::string> root = dcfs::MakeTempDirectory(
        dcfs::RequiredVariable("TEST_TMPDIR"), "guest_graph_");
    ASSERT_THAT(root, absl_testing::IsOk());
    root_ = *root;
    guest_ = absl::StrCat(root_, "/test/qemu/guest");
    for (const std::string &dir : {absl::StrCat(root_, "/test"),
                                   absl::StrCat(root_, "/test/qemu"), guest_}) {
      ASSERT_THAT(dcfs::BackingMkdirat(DirFd::kCwd, dir, kDirectoryMode),
                  absl_testing::IsOk());
    }
    ASSERT_THAT(dcfs::WriteStringToFile(
                    guest_ + "/a.sh", ". ./missing.sh\n. lib.sh\necho done\n"),
                absl_testing::IsOk());
    ASSERT_THAT(dcfs::WriteStringToFile(guest_ + "/lib.sh", "echo lib\n"),
                absl_testing::IsOk());
    rules_ = ReadGuestGraph(
        RuleXml("sh_test", "//t:script_test",
                "<string name=\"guest_script\" value=\"a.sh\"/>\n"));
  }

  void TearDown() override { dcfs::RemoveAll(root_); }

  std::string root_;
  std::string guest_;
  absl::btree_map<std::string, GuestRule> rules_;
};

TEST_F(ScriptTest, ASourcedFileThatIsNoFileOfTheTreeIsAProblem) {
  std::vector<std::string> problems;
  EXPECT_THAT(GuestOwnFiles("//t:script_test", rules_, root_, &problems),
              UnorderedElementsAre("//test/qemu:guest/a.sh",
                                   "//test/qemu:guest/lib.sh"));
  EXPECT_THAT(problems, ElementsAre(HasSubstr("sources missing.sh")));
}

TEST_F(ScriptTest, WithNoProblemsListASourcedFileThatIsMissingIsDropped) {
  EXPECT_THAT(GuestOwnFiles("//t:script_test", rules_, root_),
              UnorderedElementsAre("//test/qemu:guest/a.sh",
                                   "//test/qemu:guest/lib.sh"));
}

// A systemd test's program may be a binary of the image (qemu_test's
// guest_binary): no guest script is in its args or its data, so it has no
// script closure, and no script's sourced files to follow.
TEST_F(ScriptTest, ATestWithABinaryOfTheImageOwnsNoScript) {
  absl::btree_map<std::string, GuestRule> rules = ReadGuestGraph(RuleXml(
      "_host_sh_test", "//t:binary_test",
      absl::StrCat(
          ListXml("data", "label", {"//t:image", "//t:scripts__none.cpio.gz"}),
          ListXml("args", "string",
                  {"--systemd-image", "$(location //t:image)",
                   "/usr/local/bin/prog"}))));
  std::vector<std::string> problems;
  EXPECT_THAT(GuestOwnFiles("//t:binary_test", rules, root_, &problems),
              IsEmpty());
  EXPECT_THAT(problems, IsEmpty());
}

TEST_F(ScriptTest, AUmlTargetWithABinaryOfTheImageOwnsNoScript) {
  absl::btree_map<std::string, GuestRule> rules = ReadGuestGraph(
      RuleXml("cc_test", "//t:binary_uml",
              ListXml("args", "string",
                      {"--label", "//t:binary_uml", "--needs", "--provides",
                       "--e2e", "/usr/local/bin/prog"})));
  ASSERT_TRUE(dcfs::IsUmlGuestTest(rules.at("//t:binary_uml")));
  EXPECT_EQ(dcfs::E2eScript(rules.at("//t:binary_uml")), "/usr/local/bin/prog");
  dcfs::GuestReader reader(root_, {});
  std::vector<std::string> problems;
  EXPECT_THAT(
      dcfs::ExistingGuestOwnFiles("//t:binary_uml", rules, reader, &problems),
      IsEmpty());
  EXPECT_THAT(problems, IsEmpty());
}

// What uml_test_target (test/qemu/qemu_test.bzl) makes of a guest: a cc_test
// of the UML runner whose --label is the row label of the test.
std::string UmlXml(const std::string &name, const std::string &label,
                   const std::vector<std::string> &data) {
  return RuleXml(
      "cc_test", name,
      absl::StrCat(
          ListXml("data", "label", data),
          ListXml("args", "string",
                  {"--label", label, "--needs", "$(rootpath //t:needs)",
                   "--provides", "$(rootpath //t:provides)", "--e2e", "a.sh",
                   "--scripts", "$(rootpath //t:scripts_a.cpio.gz)"})));
}

// A guest that has no QEMU target is a guest test of its own, under its own
// label; one that has one is a second way of running that target, whose rows
// the target bears.
TEST(UmlGuestTest, OnlyATargetWithNoQemuTargetIsAGuestTestOfItsOwn) {
  absl::btree_map<std::string, GuestRule> rules = ReadGuestGraph(absl::StrCat(
      UmlXml("//t:only_uml", "//t:only_uml", {}),
      UmlXml("//t:both_uml", "//t:both", {}),
      RuleXml("cc_test", "//t:plain", ListXml("args", "string", {"--label"}))));
  EXPECT_TRUE(dcfs::IsUmlGuestTest(rules.at("//t:only_uml")));
  EXPECT_TRUE(dcfs::IsGuestTest(rules.at("//t:only_uml")));
  EXPECT_FALSE(dcfs::IsUmlGuestTest(rules.at("//t:both_uml")));
  EXPECT_FALSE(dcfs::IsGuestTest(rules.at("//t:both_uml")));
  EXPECT_FALSE(dcfs::IsUmlGuestTest(rules.at("//t:plain")));
  EXPECT_FALSE(dcfs::RunsQemu(rules.at("//t:only_uml")));
}

// Arguments that end where a value should follow, or that lack what the
// runner is always given, are not a UML guest, and own no script.
TEST_F(ScriptTest, ARunnerCallThatIsCutShortIsNoGuestAndOwnsNoScript) {
  absl::btree_map<std::string, GuestRule> rules = ReadGuestGraph(absl::StrCat(
      RuleXml("cc_test", "//t:no_label",
              ListXml("args", "string", {"--needs", "--provides"})),
      RuleXml("cc_test", "//t:label_last",
              ListXml("args", "string", {"--needs", "--provides", "--label"})),
      RuleXml(
          "cc_test", "//t:no_needs",
          ListXml("args", "string", {"--label", "//t:no_needs", "--provides"})),
      RuleXml(
          "cc_test", "//t:no_provides",
          ListXml("args", "string", {"--label", "//t:no_provides", "--needs"})),
      RuleXml("cc_test", "//t:no_script",
              ListXml("args", "string",
                      {"--label", "//t:no_script", "--needs", "--provides"})),
      RuleXml("cc_test", "//t:script_last",
              ListXml("args", "string",
                      {"--label", "//t:script_last", "--needs", "--provides",
                       "--e2e"})),
      RuleXml(
          "_host_sh_test", "//t:label_of_sh",
          ListXml("args", "string",
                  {"--label", "//t:label_of_sh", "--needs", "--provides"}))));
  for (std::string label : {"//t:no_label", "//t:label_last", "//t:no_needs",
                            "//t:no_provides", "//t:label_of_sh"}) {
    EXPECT_FALSE(dcfs::IsUmlGuestTest(rules.at(label))) << label;
  }
  for (std::string label : {"//t:no_script", "//t:script_last"}) {
    ASSERT_TRUE(dcfs::IsUmlGuestTest(rules.at(label))) << label;
    EXPECT_THAT(GuestOwnFiles(label, rules, root_), IsEmpty()) << label;
  }
}

TEST(UmlGuestTest, ItsModulesBundleIsTheArchiveInItsData) {
  absl::btree_map<std::string, GuestRule> rules = ReadGuestGraph(
      UmlXml("//t:a_uml", "//t:a_uml", {"//t:modules_dm_delay.cpio.gz"}));
  EXPECT_EQ(dcfs::GuestModulesBundle(rules.at("//t:a_uml")),
            std::optional<std::string>("dm_delay"));
}

// The script a UML target runs is named by --e2e: its own file, and the files
// that script sources.
TEST_F(ScriptTest, AUmlTargetOwnsItsE2eScriptAndWhatItSources) {
  rules_ = ReadGuestGraph(UmlXml("//t:a_uml", "//t:a_uml", {}));
  EXPECT_THAT(GuestOwnFiles("//t:a_uml", rules_, root_),
              UnorderedElementsAre("//test/qemu:guest/a.sh",
                                   "//test/qemu:guest/lib.sh"));
}

// A target made in a list comprehension has the binary `<name>_bin` and the
// UML target `<name>_uml`, whose generator is not the binary's: the binary is
// the one named for the label without its `_uml`. One of its name that a call
// elsewhere in the file made (`m_test_uml_bin`) is not.
TEST(UmlGuestTest, AComprehensionTargetOwnsTheBinaryNamedForItsName) {
  absl::btree_map<std::string, GuestRule> rules = ReadGuestGraph(absl::StrCat(
      RuleXml("cc_test", "//t:m_test_uml",
              absl::StrCat("<string name=\"generator_name\" value=\"one\"/>\n",
                           ListXml("args", "string",
                                   {"--label", "//t:m_test_uml", "--needs",
                                    "--provides", "--time-travel=ext"}))),
      RuleXml(
          "cc_binary", "//t:m_test_bin",
          absl::StrCat("<string name=\"generator_name\" value=\"other\"/>\n",
                       ListXml("srcs", "label", {"//t:m.cc"}))),
      RuleXml(
          "cc_binary", "//t:n_test_bin",
          absl::StrCat("<string name=\"generator_name\" value=\"other\"/>\n",
                       ListXml("srcs", "label", {"//t:n.cc"}))),
      RuleXml("cc_binary", "//t:m_test_uml_bin",
              absl::StrCat("<string name=\"generator_location\" "
                           "value=\"BUILD.bazel:9\"/>\n",
                           ListXml("srcs", "label", {"//t:elsewhere.cc"})))));
  EXPECT_THAT(GuestOwnFiles("//t:m_test_uml", rules, "/nowhere"),
              ElementsAre("//t:m.cc"));
}

// A UML guest test whose own source no rule or script gives is a problem,
// not an empty list that reads as "needs nothing".
TEST(UmlGuestTest, ATestWithNoOwnSourceIsAProblem) {
  absl::btree_map<std::string, GuestRule> rules = ReadGuestGraph(
      RuleXml("cc_test", "//t:m_test_uml",
              ListXml("args", "string",
                      {"--label", "//t:m_test_uml", "--needs", "--provides"})));
  ASSERT_TRUE(dcfs::IsUmlGuestTest(rules.at("//t:m_test_uml")));
  dcfs::GuestReader reader("/nowhere", {});
  std::vector<std::string> problems;
  EXPECT_THAT(
      dcfs::ExistingGuestOwnFiles("//t:m_test_uml", rules, reader, &problems),
      IsEmpty());
  EXPECT_THAT(problems, ElementsAre(HasSubstr("//t:m_test_uml: no own source "
                                              "file of its binary or its "
                                              "script was found")));
}

// A program of the guest's image, which qemu_test's guest_binary names by its
// path, is no script of the tree and no missing source.
TEST(UmlGuestTest, AProgramOfTheImageHasNoOwnSource) {
  absl::btree_map<std::string, GuestRule> rules =
      ReadGuestGraph(RuleXml("cc_test", "//t:p_uml",
                             ListXml("args", "string",
                                     {"--label", "//t:p_uml", "--needs",
                                      "--provides", "--e2e", "/opt/program"})));
  ASSERT_TRUE(dcfs::IsUmlGuestTest(rules.at("//t:p_uml")));
  dcfs::GuestReader reader("/nowhere", {});
  std::vector<std::string> problems;
  EXPECT_THAT(
      dcfs::ExistingGuestOwnFiles("//t:p_uml", rules, reader, &problems),
      IsEmpty());
  EXPECT_THAT(problems, IsEmpty());
}

TEST(CpusTest, TheCountOfTheCpuTagOrOne) {
  GuestRule rule;
  EXPECT_EQ(dcfs::GuestCpus(rule), 1);
  rule.tags = {"local", "cpu:many"};
  EXPECT_EQ(dcfs::GuestCpus(rule), 1);
  rule.tags = {"local", "cpu:many", "cpu:4"};
  EXPECT_EQ(dcfs::GuestCpus(rule), kFourCpus);
  rule.tags = {"cpu:3"};
  EXPECT_EQ(dcfs::GuestCpus(rule), kThreeCpus);
}

}  // namespace
