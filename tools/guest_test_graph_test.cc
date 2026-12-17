// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
// tools/guest_test_graph.h on small graphs of its own: the XML it reads, the
// files it finds for a guest test and the CPUs it counts.
#include "tools/guest_test_graph.h"

#include <sys/types.h>

#include <map>
#include <string>
#include <vector>

#include "absl/status/status_matchers.h"
#include "absl/status/statusor.h"
#include "absl/strings/str_cat.h"
#include "dcfs/backing_syscalls.h"
#include "dcfs/fd.h"
#include "dcfs/testonly/files.h"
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
  std::map<std::string, GuestRule> rules = ReadGuestGraph(RuleXml(
      "genrule", "//t:g",
      absl::StrCat("<list name=\"outs\">\n<output value=\"//t:a.out\"/>\n",
                   "<label value=\"//t:not_an_output\"/>\n</list>\n",
                   "<list name=\"srcs\">\n<output value=\"//t:b.out\"/>\n",
                   "</list>\n")));
  EXPECT_THAT(rules.at("//t:g").outs, ElementsAre("//t:a.out"));
  EXPECT_THAT(rules.at("//t:g").srcs, IsEmpty());
}

// The cc_binaries a _tla_trace_test's own initramfs packs, less the ones the
// shared traced initramfs packs and what is no binary of the graph.
std::string TracedGraph(bool with_base) {
  std::string xml =
      RuleXml("_tla_trace_test", "//t:trace",
              "<string name=\"generator_name\" value=\"x\"/>\n"
              "<label name=\"initramfs\" value=\"//t:own.cpio\"/>\n");
  absl::StrAppend(
      &xml,
      RuleXml("genrule", "//t:img",
              absl::StrCat(ListXml("outs", "output", {"//t:own.cpio"}),
                           ListXml("srcs", "label",
                                   {"//t:bin", "//t:lib", "//t:absent",
                                    "//t:base_bin"}))),
      RuleXml(
          "cc_binary", "//t:bin",
          ListXml("srcs", "label",
                  {"//t:bin.cc", "//dcfs/testonly:hypervisor.h", "gen.cc"}) +
              ListXml("deps", "label",
                      {"//t:lib", "//t:lib", "//t:nowhere", "@absl//x"})),
      RuleXml("cc_library", "//t:lib",
              ListXml("srcs", "label", {"//t:lib.cc"}) +
                  ListXml("deps", "label", {"//t:bin"})),
      RuleXml("cc_binary", "//t:base_bin",
              ListXml("srcs", "label", {"//t:base.cc"})));
  if (with_base) {
    absl::StrAppend(&xml, RuleXml("genrule", "//test/qemu:initramfs_traced",
                                  ListXml("srcs", "label", {"//t:base_bin"})));
  }
  return xml;
}

TEST(OwnFilesTest, ATracedTestOwnsItsBinariesAndTheirLibrariesNotTheBase) {
  std::map<std::string, GuestRule> rules = ReadGuestGraph(TracedGraph(true));
  // The shared hypervisor.h defines a switch and gen.cc is no file of the
  // repository: neither is a file of the test; a dep is read once.
  EXPECT_THAT(GuestOwnFiles("//t:trace", rules, "/nowhere"),
              UnorderedElementsAre("//t:bin.cc", "//t:lib.cc"));
}

TEST(OwnFilesTest, WithNoSharedInitramfsEveryPackedBinaryIsOwn) {
  std::map<std::string, GuestRule> rules = ReadGuestGraph(TracedGraph(false));
  EXPECT_THAT(GuestOwnFiles("//t:trace", rules, "/nowhere"),
              UnorderedElementsAre("//t:bin.cc", "//t:lib.cc", "//t:base.cc"));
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
      ASSERT_THAT(
          dcfs::backing::BackingMkdirat(DirFd::Cwd(), dir, kDirectoryMode),
          absl_testing::IsOk());
    }
    ASSERT_THAT(dcfs::WriteStringToFile(
                    guest_ + "/a.sh",
                    ". ./missing.sh\n. lib.sh\n. strace_lib.sh\necho done\n"),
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
  std::map<std::string, GuestRule> rules_;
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
  std::map<std::string, GuestRule> rules = ReadGuestGraph(RuleXml(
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
