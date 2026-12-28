// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
// A guest test whose own script or source reads the accelerator carries
// no-remote-exec: under --config=remote it runs on TCG, and a test that takes
// another branch without KVM would pass there without testing what it claims
// (test/qemu/README.md, "Under --config=remote"). Own files: a qemu_test's
// guest script, a qemu_cc_test's binary srcs; a helper that defines a switch
// is not a read of it. A test that sets DCFS_FORCE_TCG runs under TCG
// everywhere, so it needs no tag. Reads //tools:test_graph and
// //tools:no_remote_exec_tests, and the tree's sources from the runfiles
// (//tools:guest_test_sources).
#include <filesystem>
#include <fstream>
#include <optional>
#include <sstream>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

#include "absl/algorithm/container.h"
#include "absl/container/btree_map.h"
#include "absl/container/btree_set.h"
#include "absl/strings/match.h"
#include "absl/strings/str_cat.h"
#include "absl/strings/str_split.h"
#include "gmock/gmock.h"
#include "gtest/gtest.h"
#include "tools/guest_test_graph.h"
#include "tools/test_environment.h"

namespace {

namespace fs = std::filesystem;
using ::dcfs::GuestRule;
using ::dcfs::GuestSwitches;
using ::dcfs::kGuestForceTcg;
using ::dcfs::kGuestRunner;
using ::dcfs::ReadGuestGraph;

constexpr std::string_view kTag = "no-remote-exec";
// The test whose source reads the switches and which sets one itself.
constexpr std::string_view kTcgTest = "//test/qemu:tcg_boot_test";
// The fix clause of an untagged reader; the check and its tests share it.
constexpr std::string_view kUntaggedFix =
    "; fix: stop the test reading the accelerator, so that it runs on the "
    "remote executors. If it must run off them, add the tag to its BUILD "
    "target with a comment naming why, and its line to "
    "tools/cache_trust_allow.txt, by a `Grows:` trailer that "
    "the reviewer judges (test/qemu/README.md, \"Under --config=remote\")";

// One line for each guest test without the tag whose own files read the
// accelerator, naming the file and line.
std::vector<std::string> UntaggedReaders(
    const absl::btree_map<std::string, GuestRule> &rules,
    const absl::btree_set<std::string> &tagged, const fs::path &root) {
  std::vector<std::string> problems;
  dcfs::GuestReader reader(root, GuestSwitches());
  for (const auto &[label, rule] : rules) {
    if (!dcfs::RunsQemu(rule)) continue;
    if (tagged.contains(label) ||
        rule.env_names.contains(std::string(kGuestForceTcg))) {
      // Nothing to read, but the files are still the check's to find.
      dcfs::ExistingGuestOwnFiles(label, rules, reader, &problems);
      continue;
    }
    for (const std::string &read :
         dcfs::AcceleratorReads(label, rules, reader, &problems)) {
      problems.push_back(absl::StrCat(label, " lacks the tag ", kTag, ": ",
                                      read, kUntaggedFix));
    }
  }
  return problems;
}

std::string Label(const std::string &name) {
  return absl::StrCat("//t:", name);
}

std::string Labels(const std::string &list,
                   const std::vector<std::string> &names) {
  std::string out = absl::StrCat("<list name=\"", list, "\">\n");
  for (const std::string &name : names) {
    absl::StrAppend(&out, "<label value=\"", Label(name), "\"/>\n");
  }
  return absl::StrCat(out, "</list>\n");
}

std::string Generated(const std::string &name) {
  return absl::StrCat(R"(<string name="generator_name" value=")", name,
                      "\"/>\n<string name=\"generator_location\" "
                      "value=\"t:1:1\"/>\n");
}

// The rule qemu_test makes: run_qemu in srcs, files in data, the guest
// script's basename among the args.
std::string ShTest(const std::string &name,
                   const std::vector<std::string> &data,
                   const std::string &script,
                   const std::string &env_name = "") {
  std::string env =
      env_name.empty() ? ""
                       : absl::StrCat("<pair>\n<string value=\"", env_name,
                                      "\"/>\n<string value=\"1\"/>\n</pair>\n");
  std::string args =
      script.empty() ? "" : absl::StrCat("<string value=\"", script, "\"/>\n");
  return absl::StrCat(
      R"(<rule class="_host_sh_test" location="t:1:1" name=")", Label(name),
      "\">\n", Generated(name), "<list name=\"srcs\">\n<label value=\"",
      kGuestRunner, "\"/>\n</list>\n", Labels("data", data),
      "<list name=\"args\">\n", args, "</list>\n<dict name=\"env\">\n", env,
      "</dict>\n</rule>\n");
}

// The binary a qemu_cc_test defines beside its sh_test, and what it links.
std::string Binary(const std::string &name, const std::string &source,
                   const std::vector<std::string> &deps = {}) {
  return absl::StrCat(R"(<rule class="cc_binary" location="t:1:1" name=")",
                      Label(name), "_bin\">\n", Generated(name),
                      Labels("srcs", {source}), Labels("deps", deps),
                      "</rule>\n");
}

std::string Library(const std::string &name,
                    const std::vector<std::string> &srcs,
                    const std::vector<std::string> &hdrs) {
  return absl::StrCat(R"(<rule class="cc_library" location="t:2:1" name=")",
                      Label(name), "\">\n", Generated(name),
                      Labels("srcs", srcs), Labels("hdrs", hdrs), "</rule>\n");
}

std::string ShCase(const std::string &script = "a.sh") {
  return ShTest("a_test", {script}, script);
}

std::string CcCase(const std::vector<std::string> &deps = {}) {
  return absl::StrCat(ShTest("a_test", {}, ""), Binary("a_test", "a.cc", deps));
}

class FixtureTest : public ::testing::Test {
 protected:
  void SetUp() override {
    root_ = fs::path(dcfs::RequiredVariable("TEST_TMPDIR")) /
            ::testing::UnitTest::GetInstance()->current_test_info()->name();
    fs::create_directories(root_ / "t");
  }

  std::vector<std::string> Check(
      const absl::btree_map<std::string, std::string> &files,
      const std::string &xml, const absl::btree_set<std::string> &tagged = {}) {
    // A name with a directory is relative to the root, any other is in t/.
    for (const auto &[name, text] : files) {
      fs::path path =
          !absl::StrContains(name, '/') ? root_ / "t" / name : root_ / name;
      fs::create_directories(path.parent_path());
      std::ofstream(path) << text;
    }
    return UntaggedReaders(ReadGuestGraph(xml), tagged, root_);
  }

  fs::path root_;
};

using ::testing::ElementsAre;
using ::testing::IsEmpty;
using ::testing::SizeIs;

TEST_F(FixtureTest, UntaggedScriptReadingForceTcgFails) {
  EXPECT_THAT(
      Check({{"a.sh", "set -e\nif [ -n \"$DCFS_FORCE_TCG\" ]; then x; fi\n"}},
            ShCase()),
      ElementsAre(absl::StrCat(
          "//t:a_test lacks the tag no-remote-exec: t/a.sh:2 reads "
          "DCFS_FORCE_TCG; fix: stop the test reading the accelerator, so that "
          "it runs on the remote executors. If it must run off them, add the "
          "tag to its BUILD target with a comment naming why, and its line to "
          "tools/cache_trust_allow.txt, by a `Grows:` trailer that "
          "the reviewer judges (test/qemu/README.md, \"Under "
          "--config=remote\")")));
}

TEST_F(FixtureTest, TaggedScriptReadingForceTcgPasses) {
  EXPECT_THAT(Check({{"a.sh", "[ -n \"$DCFS_FORCE_TCG\" ] && x\n"}}, ShCase(),
                    {"//t:a_test"}),
              IsEmpty());
}

TEST_F(FixtureTest, HelperThatDefinesTheSwitchIsNotARead) {
  std::string xml = absl::StrCat(
      ShTest("a_test", {}, ""), Binary("a_test", "a.cc", {"//t:hypervisor"}),
      Library("hypervisor", {}, {"//dcfs/testonly:hypervisor.h"}));
  EXPECT_THAT(Check({{"a.cc", "int main() {}\n"},
                     {"dcfs/testonly/hypervisor.h",
                      "std::string HypervisorSignature();\n"}},
                    xml),
              IsEmpty());
}

TEST_F(FixtureTest, ATestSpecificFileNamedLikeADefiningOneIsRead) {
  EXPECT_THAT(Check({{"a.sh", ". \"$(dirname \"$0\")/init\"\n"},
                     {"init", "echo \"$DCFS_ACCEL\"\n"}},
                    ShCase()),
              ElementsAre(absl::StrCat(
                  "//t:a_test lacks the tag no-remote-exec: t/init:1 "
                  "reads DCFS_ACCEL",
                  kUntaggedFix)));
}

TEST_F(FixtureTest, ScriptSourcingAGuestHelperTheInitramfsInstallsReadsIt) {
  EXPECT_THAT(
      Check({{"a.sh", ". \"$(dirname \"$0\")/helper.sh\"\n"},
             {"test/qemu/guest/helper.sh", "echo \"$DCFS_ACCEL\"\n"}},
            ShCase()),
      ElementsAre(absl::StrCat("//t:a_test lacks the tag no-remote-exec: "
                               "test/qemu/guest/helper.sh:1 reads DCFS_ACCEL",
                               kUntaggedFix)));
}

TEST_F(FixtureTest, ScriptSourcingATestSpecificHelperReadsThroughIt) {
  EXPECT_THAT(
      Check({{"a.sh", ". \"$(dirname \"$0\")/helper.sh\"\n"},
             {"helper.sh", "echo \"$DCFS_ACCEL\"\n"}},
            ShCase()),
      ElementsAre(absl::StrCat(
          "//t:a_test lacks the tag no-remote-exec: t/helper.sh:1 reads "
          "DCFS_ACCEL",
          kUntaggedFix)));
}

TEST_F(FixtureTest, CcTestReadsThroughItsBinarySources) {
  EXPECT_THAT(
      Check({{"a.cc", "int f() { return HypervisorSignature().size(); }\n"},
             {"b.cc", "#include \"x\"\n"}},
            absl::StrCat(CcCase(), ShTest("b_test", {}, ""),
                         Binary("b_test", "b.cc"))),
      ElementsAre(absl::StrCat(
          "//t:a_test lacks the tag no-remote-exec: t/a.cc:1 reads the "
          "CPUID hypervisor signature",
          kUntaggedFix)));
}

TEST_F(FixtureTest, CcTestReadsThroughATestSpecificLibrary) {
  EXPECT_THAT(
      Check(
          {{"a.cc", "int main() {}\n"},
           {"lib.cc", "bool f() { return access(\"/dev/kvm\", W_OK); }\n"},
           {"lib.h", "int f();\n"}},
          absl::StrCat(CcCase({"lib"}), Library("lib", {"lib.cc"}, {"lib.h"}))),
      ElementsAre(absl::StrCat(
          "//t:a_test lacks the tag no-remote-exec: t/lib.cc:1 reads "
          "/dev/kvm",
          kUntaggedFix)));
}

TEST_F(FixtureTest, CommentsDoNotRead) {
  EXPECT_THAT(
      Check({{"a.sh", "# under DCFS_ACCEL=tcg this is skipped\n"}}, ShCase()),
      IsEmpty());
  EXPECT_THAT(Check({{"a.cc",
                      "// /dev/kvm\n/* DCFS_ACCEL\n * /dev/kvm\n"
                      "   __cpuid */\nint x;\n"}},
                    CcCase()),
              IsEmpty());
}

TEST_F(FixtureTest, ACaseOrDereferenceStartingWithStarIsCode) {
  EXPECT_THAT(
      Check({{"a.sh", "case \"$c\" in\n*\" dcfs_accel=tcg \"*) x ;;\n"}},
            ShCase()),
      SizeIs(1));
  EXPECT_THAT(Check({{"a.cc", "  *sig = HypervisorSignature();\n"}}, CcCase()),
              SizeIs(1));
}

// A thousand guest tests link the same shared files: a check that read each
// file once for each test took 234 s under MSan (CI run 51236694270).
TEST_F(FixtureTest, AReaderReadsAFileOnce) {
  Check({{"a.sh", "x=$DCFS_FORCE_TCG\n"}}, ShCase());
  dcfs::GuestReader reader(root_, GuestSwitches());
  EXPECT_THAT(reader.ReadsOf("//t:a.sh"),
              ElementsAre("t/a.sh:1 reads DCFS_FORCE_TCG"));
  Check({{"a.sh", "x=1\ny=$DCFS_ACCEL\n"}}, ShCase());
  EXPECT_THAT(reader.ReadsOf("//t:a.sh"),
              ElementsAre("t/a.sh:1 reads DCFS_FORCE_TCG"));
  EXPECT_THAT(dcfs::GuestReader(root_, GuestSwitches()).ReadsOf("//t:a.sh"),
              ElementsAre("t/a.sh:2 reads DCFS_ACCEL"));
}

TEST_F(FixtureTest, AReaderReportsItsOwnSwitchesOnly) {
  Check({{"a.sh", "x=$DCFS_FORCE_TCG\ny=$DCFS_ACCEL\n"}}, ShCase());
  std::vector<dcfs::GuestSwitch> only_accel = {
      {.name = "DCFS_ACCEL", .words = {"DCFS_ACCEL"}}};
  EXPECT_THAT(dcfs::GuestReader(root_, GuestSwitches()).ReadsOf("//t:a.sh"),
              SizeIs(2));
  EXPECT_THAT(dcfs::GuestReader(root_, only_accel).ReadsOf("//t:a.sh"),
              ElementsAre("t/a.sh:2 reads DCFS_ACCEL"));
}

TEST_F(FixtureTest, AHashLineIsCodeInCxx) {
  EXPECT_THAT(Check({{"a.cc", "#include <cpuid.h>\n"}}, CcCase()), SizeIs(1));
}

// The rule of a cc_library of the package `package`, with one source.
std::string LibraryIn(const std::string &package, const std::string &name,
                      const std::string &source) {
  return absl::StrCat(
      R"(<rule class="cc_library" location="t:2:1" name="//)", package, ":",
      name, "\">\n", Generated(name), "<list name=\"srcs\">\n<label value=\"//",
      package, ":", source,
      "\"/>\n</list>\n<list name=\"hdrs\">\n</list>\n</rule>\n");
}

// A test that links the library `dep` (a label).
std::string CcCaseLinking(const std::string &dep) {
  return absl::StrCat(
      ShTest("a_test", {}, ""),
      R"(<rule class="cc_binary" location="t:1:1" name="//t:a_test_bin">)",
      "\n", Generated("a_test"), Labels("srcs", {"a.cc"}),
      "<list name=\"deps\">\n<label value=\"", dep, "\"/>\n</list>\n</rule>\n");
}

// The one file that reads valgrind's brand and feature leaves is declared
// (DefinesSwitch); the same code under another name is a read.
TEST_F(FixtureTest, TheDeclaredCpuidFileIsNoReadAndItsCopyIs) {
  constexpr char kCode[] =
      "#include <cpuid.h>\n__get_cpuid(1, &a, &b, &c, &d);\n";
  EXPECT_THAT(Check({{"a.cc", "int main() {}\n"},
                     {"dcfs/testonly/synthetic_cpu.cc", kCode}},
                    absl::StrCat(CcCaseLinking("//dcfs/testonly:synthetic_cpu"),
                                 LibraryIn("dcfs/testonly", "synthetic_cpu",
                                           "synthetic_cpu.cc"))),
              IsEmpty());
  EXPECT_THAT(
      Check(
          {{"a.cc", "int main() {}\n"}, {"dcfs/testonly/other_cpu.cc", kCode}},
          absl::StrCat(
              CcCaseLinking("//dcfs/testonly:other_cpu"),
              LibraryIn("dcfs/testonly", "other_cpu", "other_cpu.cc"))),
      ElementsAre(absl::StrCat("//t:a_test lacks the tag no-remote-exec: "
                               "dcfs/testonly/other_cpu.cc:1 "
                               "reads the CPUID hypervisor signature",
                               kUntaggedFix)));
}

TEST_F(FixtureTest, ATestThatForcesTcgReadsNothingThatCanDiffer) {
  EXPECT_THAT(Check({{"a.cc", "auto s = HypervisorSignature();\n"}},
                    absl::StrCat(ShTest("a_test", {}, "", "DCFS_FORCE_TCG"),
                                 Binary("a_test", "a.cc"))),
              IsEmpty());
}

// formal/trace.bzl's _tla_trace_test boots QEMU through run_qemu without
// being an sh_test and without a binary under its own generator: its unit
// binary is packed by the rule that makes its initramfs, its guest script is
// a file of test/qemu/guest.
std::string TraceRule(const std::string &attributes) {
  return absl::StrCat(
      R"(<rule class="_tla_trace_test" location="t:1:1" name=")",
      Label("a_test"), "\">\n", Generated("a_test"),
      "<label name=\"modules\" value=\"//t:modules_fuse.cpio.gz\"/>\n",
      attributes, "</rule>\n");
}

std::string Genrule(const std::string &name, const std::string &src,
                    const std::string &out) {
  return absl::StrCat(
      R"(<rule class="genrule" location="t:5:1" name=")", Label(name), "\">\n",
      Labels("srcs", {src}),
      out.empty() ? ""
                  : absl::StrCat("<list name=\"outs\">\n<output value=\"", out,
                                 "\"/>\n</list>\n"),
      "</rule>\n");
}

TEST_F(FixtureTest, ATlaTraceTestReadsThroughItsInitramfsBinary) {
  std::string xml = absl::StrCat(
      TraceRule("<label name=\"initramfs\" value=\"//t:unit.cpio.gz\"/>\n"),
      Genrule("unit_initramfs", "other_bin", "//t:unit.cpio.gz"),
      Binary("other", "a.cc"));
  EXPECT_THAT(
      Check({{"a.cc", "int f() { return HypervisorSignature(); }\n"}}, xml),
      ElementsAre(absl::StrCat(
          "//t:a_test lacks the tag no-remote-exec: t/a.cc:1 reads the "
          "CPUID hypervisor signature",
          kUntaggedFix)));
  EXPECT_THAT(Check({{"a.cc", "int f() { return HypervisorSignature(); }\n"}},
                    xml, {"//t:a_test"}),
              IsEmpty());
}

TEST(ReadGraph, ATlaTraceTestIsAUnitGuestOnlyWhereUnitIsTrue) {
  auto unit =
      ReadGuestGraph(TraceRule("<boolean name=\"unit\" value=\"true\"/>\n"));
  EXPECT_TRUE(unit.at(Label("a_test")).unit);
  auto e2e =
      ReadGuestGraph(TraceRule("<boolean name=\"unit\" value=\"false\"/>\n"));
  EXPECT_FALSE(e2e.at(Label("a_test")).unit);
  EXPECT_FALSE(ReadGuestGraph(TraceRule("")).at(Label("a_test")).unit);
}

TEST_F(FixtureTest, ATlaTraceTestDoesNotReadTheBinariesEveryTracedGuestHas) {
  std::string base =
      "<rule class=\"cc_binary\" location=\"t:5:1\" "
      "name=\"@@bedrock+//t:base_bin\">\n"
      "<list name=\"deps\">\n<label value=\"//t:base\"/>\n</list>\n"
      "</rule>\n";
  std::string unit =
      "<rule class=\"genrule\" location=\"t:6:1\" name=\"//t:unit_initramfs\">"
      "\n<list name=\"srcs\">\n<label value=\"//t:other_bin\"/>\n"
      "<label value=\"@@bedrock+//t:base_bin\"/>\n</list>\n<list "
      "name=\"outs\">\n"
      "<output value=\"//t:unit.cpio.gz\"/>\n</list>\n</rule>\n";
  std::string xml = absl::StrCat(
      TraceRule("<label name=\"initramfs\" value=\"//t:unit.cpio.gz\"/>\n"),
      base, unit, Binary("other", "a.cc"), Library("base", {"b.cc"}, {}));
  EXPECT_THAT(Check({{"a.cc", "int f() { return HypervisorSignature(); }\n"},
                     {"b.cc", "int g() { return HypervisorSignature(); }\n"}},
                    xml),
              ElementsAre(absl::StrCat(
                  "//t:a_test lacks the tag no-remote-exec: t/a.cc:1 reads the "
                  "CPUID hypervisor signature",
                  kUntaggedFix)));
}

TEST_F(FixtureTest, ATlaTraceTestReadsItsGuestScriptNotTheSharedInitramfs) {
  std::string xml = absl::StrCat(
      TraceRule("<label name=\"initramfs\" value=\"//t:initramfs_shared\"/>\n"
                "<string name=\"guest_script\" value=\"a.sh\"/>\n"),
      Genrule("initramfs_shared", "other_bin", ""), Binary("other", "a.cc"));
  EXPECT_THAT(
      Check({{"a.cc", "int f() { return HypervisorSignature(); }\n"},
             {"test/qemu/guest/a.sh", "echo \"$DCFS_ACCEL\"\n"}},
            xml),
      ElementsAre(absl::StrCat(
          "//t:a_test lacks the tag no-remote-exec: test/qemu/guest/a.sh:1 "
          "reads DCFS_ACCEL",
          kUntaggedFix)));
}

TEST_F(FixtureTest, AnOwnFileThatDoesNotExistIsAProblem) {
  EXPECT_THAT(Check({}, ShCase()),
              ElementsAre("//t:a_test: its own file //t:a.sh does not exist"));
}

// An own file that is not in the runfiles is a problem for a test that sets
// DCFS_FORCE_TCG too: it reads nothing, but its files are still the check's.
TEST_F(FixtureTest, AnOwnFileOfATestThatForcesTcgIsStillRequired) {
  EXPECT_THAT(Check({}, ShTest("a_test", {"a.sh"}, "a.sh", "DCFS_FORCE_TCG")),
              ElementsAre("//t:a_test: its own file //t:a.sh does not exist"));
}

// A script that sources a file the tree does not have is a problem, not a
// script that reads less.
TEST_F(FixtureTest, ASourcedFileThatDoesNotExistIsAProblem) {
  EXPECT_THAT(Check({{"a.sh", ". lib_gone.sh\n"}}, ShCase()),
              ElementsAre("//t:a_test: //t:a.sh sources lib_gone.sh, which "
                          "is no file of the tree"));
}

// On a local run the runfiles are symlinks into the checkout: a read is named
// by its path under the root, not by where the link leads.
TEST_F(FixtureTest, ASymlinkedFileIsNamedByItsPathUnderTheRoot) {
  fs::path checkout = root_.parent_path() / "checkout_elsewhere";
  fs::create_directories(checkout);
  std::ofstream(checkout / "a.sh") << "[ -n \"$DCFS_FORCE_TCG\" ]\n";
  fs::remove(root_ / "t" / "a.sh");
  fs::create_symlink(checkout / "a.sh", root_ / "t" / "a.sh");
  EXPECT_THAT(UntaggedReaders(ReadGuestGraph(ShCase()), {}, root_),
              ElementsAre(absl::StrCat(
                  "//t:a_test lacks the tag no-remote-exec: t/a.sh:1 reads "
                  "DCFS_FORCE_TCG",
                  kUntaggedFix)));
}

// The lines of the file a switch excepts are not reads of it, and of the
// others they are.
TEST_F(FixtureTest, AnExceptedFileReadsTheOtherSwitches) {
  Check({{"a.sh", "x=$DCFS_FORCE_TCG\ny=$DCFS_ACCEL\n"}}, ShCase());
  std::vector<dcfs::GuestSwitch> switches = {
      {.name = "one", .words = {"DCFS_FORCE_TCG"}, .except_in = "t/a.sh"},
      {.name = "other", .words = {"DCFS_ACCEL"}}};
  EXPECT_THAT(dcfs::GuestReader(root_, switches).ReadsOf("//t:a.sh"),
              ElementsAre("t/a.sh:2 reads other"));
}

// One line for each switch of the table, so that removing one fails.
TEST_F(FixtureTest, EachSwitchIsFound) {
  std::vector<std::pair<std::string, std::string>> cases = {
      {"sh", "[ -n \"$DCFS_FORCE_TCG\" ]"},
      {"sh", "echo \"$DCFS_ACCEL\""},
      {"sh", "grep dcfs_accel=tcg /proc/cmdline"},
      {"sh", "[ -w /dev/kvm ]"},
      {"sh", "echo using tcg"},
      {"cc", "auto s = HypervisorSignature();"},
      {"cc", "__cpuid(1, a, b, c, d);"},
      {"cc", "#include <cpuid.h>"},
      {"cc", R"(__asm__ volatile("cpuid" : "=a"(a) : "a"(leaf));)"},
      {"cc", "constexpr char kSig[] = \"KVMKVMKVM\";"},
      {"cc", "constexpr char kSig[] = \"TCGTCGTCGTCG\";"},
      {"sh", "grep hypervisor /proc/cpuinfo"},
  };
  EXPECT_EQ(cases.size(), GuestSwitches().size());
  for (const auto &[kind, text] : cases) {
    SCOPED_TRACE(text);
    std::string file = kind == "sh" ? "a.sh" : "a.cc";
    EXPECT_THAT(Check({{file, absl::StrCat(text, "\n")}},
                      kind == "sh" ? ShCase() : CcCase()),
                SizeIs(1));
  }
}

std::string Slurp(std::string_view variable) {
  std::ifstream in(dcfs::RequiredVariable(variable));
  EXPECT_TRUE(in.is_open()) << variable;
  std::stringstream text;
  text << in.rdbuf();
  return text.str();
}

class RealTreeTest : public ::testing::Test {
 protected:
  void SetUp() override {
    // The root of the runfiles, where Bazel declared the tree's files; not
    // canonical, which would leave them for the real checkout.
    std::optional<std::string> anchor = dcfs::TestVariable("TREE_ANCHOR");
    if (!anchor.has_value()) FAIL() << "TREE_ANCHOR is not set";
    root_ = fs::absolute(*anchor).parent_path();
    for (std::string_view line : absl::StrSplit(Slurp("TAGGED_TESTS"), '\n')) {
      if (!line.empty()) tagged_.insert(std::string(line));
    }
    rules_ = ReadGuestGraph(Slurp("TEST_GRAPH"));
    ASSERT_TRUE(absl::c_any_of(rules_, [](const auto &entry) {
      return absl::c_linear_search(entry.second.srcs, kGuestRunner);
    }));
  }

  fs::path root_;
  absl::btree_set<std::string> tagged_;
  absl::btree_map<std::string, GuestRule> rules_;
};

TEST_F(RealTreeTest, EveryTestThatReadsTheAcceleratorIsTagged) {
  EXPECT_THAT(UntaggedReaders(rules_, tagged_, root_), IsEmpty())
      << "guest tests that read the accelerator and lack the tag";
}

// Positive control: the check sees what the hand-made tags are for, so a
// clean run above is not a check that reads nothing. No test needs the tag
// today: tcg_boot_test reads the switches and sets DCFS_FORCE_TCG
// itself, so it is read here as if its target did not set it.
TEST_F(RealTreeTest, WithNoTagsItFindsTheTestsThatReadTheAccelerator) {
  ASSERT_TRUE(rules_.at(std::string(kTcgTest))
                  .env_names.contains(std::string(kGuestForceTcg)));
  absl::btree_map<std::string, GuestRule> without_env = rules_;
  without_env.at(std::string(kTcgTest))
      .env_names.erase(std::string(kGuestForceTcg));
  EXPECT_THAT(UntaggedReaders(without_env, {}, root_),
              ::testing::IsSupersetOf({::testing::HasSubstr(
                  "//test/qemu:tcg_boot_test lacks the tag "
                  "no-remote-exec: "
                  "test/qemu/guest/tcg_boot_test.cc:")}));
}

}  // namespace
