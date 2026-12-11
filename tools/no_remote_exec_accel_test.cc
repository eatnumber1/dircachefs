// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
// A guest test whose own script or source reads the accelerator carries
// no-remote-exec: under --config=remote it runs on TCG, and a test that takes
// another branch without KVM would pass there without testing what it claims
// (test/qemu/README.md, "Under --config=remote"). Own files: a qemu_test's
// guest script, a qemu_cc_test's binary srcs; a helper that defines a switch
// is not a read of it. A test that sets DCFS_FORCE_TCG runs under TCG
// everywhere, so it needs no tag. Reads //tools:test_graph and
// //tools:no_remote_exec_tests, and the real tree through MODULE.bazel.
#include <cstdlib>
#include <filesystem>
#include <fstream>
#include <map>
#include <set>
#include <sstream>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

#include "absl/algorithm/container.h"
#include "absl/strings/ascii.h"
#include "absl/strings/match.h"
#include "absl/strings/str_cat.h"
#include "absl/strings/str_replace.h"
#include "absl/strings/str_split.h"
#include "absl/strings/strip.h"
#include "gmock/gmock.h"
#include "gtest/gtest.h"

namespace {

namespace fs = std::filesystem;

constexpr std::string_view kRunner = "//test/qemu:scripts/run-qemu.sh";
constexpr std::string_view kTag = "no-remote-exec";
constexpr std::string_view kForceTcg = "DCFS_FORCE_TCG";

// Every way a guest script or program learns which accelerator it runs under
// (what run-qemu.sh decides in its "using tcg" branch and hands on): the
// host's variable that forces TCG, the guest's copy of the choice (guest/init
// exports DCFS_ACCEL from dcfs_accel= on the kernel command line, which
// strace_lib.sh's budget_unheld_reason reads too), and what the guest sees of
// the hypervisor. A line reads a switch when it holds all the words of one.
struct Switch {
  std::string_view name;
  std::vector<std::string_view> words;
};

const std::vector<Switch> &Switches() {
  static const auto *const kSwitches = new std::vector<Switch>{
      {"DCFS_FORCE_TCG", {"DCFS_FORCE_TCG"}},
      {"DCFS_ACCEL", {"DCFS_ACCEL"}},
      {"dcfs_accel= on the kernel command line", {"dcfs_accel"}},
      {"the budget exemption for TCG", {"budget_unheld_reason"}},
      {"/dev/kvm", {"/dev/kvm"}},
      {"run-qemu.sh's \"using tcg\" line", {"using tcg"}},
      {"the CPUID hypervisor signature", {"HypervisorSignature"}},
      {"the CPUID hypervisor signature", {"__cpuid"}},
      {"the CPUID hypervisor signature", {"<cpuid.h>"}},
      {"the CPUID hypervisor signature", {"KVMKVMKVM"}},
      {"the CPUID hypervisor signature", {"TCGTCG"}},
      {"the hypervisor flag of /proc/cpuinfo", {"cpuinfo", "hypervisor"}},
  };
  return *kSwitches;
}

struct Rule {
  std::string kind;
  std::string generator;
  std::string location;
  std::vector<std::string> srcs;
  std::vector<std::string> hdrs;
  std::vector<std::string> deps;
  std::vector<std::string> data;
  std::vector<std::string> args;
  std::set<std::string> env_names;
};

// The text of the first attribute `key="..."` of an XML line, unescaped.
std::string Attribute(std::string_view line, std::string_view key) {
  const std::string open = absl::StrCat(key, "=\"");
  const size_t start = line.find(open);
  if (start == std::string_view::npos) return "";
  const size_t from = start + open.size();
  const size_t end = line.find('"', from);
  return absl::StrReplaceAll(
      line.substr(from, end - from),
      {{"&quot;", "\""}, {"&lt;", "<"}, {"&gt;", ">"}, {"&amp;", "&"}});
}

std::map<std::string, Rule> ReadGraph(const std::string &xml) {
  std::map<std::string, Rule> rules;
  Rule *rule = nullptr;
  std::string list;
  bool in_env = false;
  bool key_next = false;
  for (std::string_view raw : absl::StrSplit(xml, '\n')) {
    const std::string_view line = absl::StripAsciiWhitespace(raw);
    if (absl::StartsWith(line, "<rule ")) {
      rule = &rules[Attribute(line, " name")];
      rule->kind = Attribute(line, "class");
    } else if (line == "</rule>") {
      rule = nullptr;
    } else if (rule == nullptr) {
      continue;
    } else if (absl::StartsWith(line, "<list ") &&
               !absl::EndsWith(line, "/>")) {
      list = Attribute(line, "name");
    } else if (line == "</list>") {
      list.clear();
    } else if (absl::StartsWith(line, "<dict name=\"env\"")) {
      in_env = !absl::EndsWith(line, "/>");
    } else if (line == "</dict>") {
      in_env = false;
    } else if (in_env && line == "<pair>") {
      key_next = true;
    } else if (in_env && absl::StartsWith(line, "<string ")) {
      if (key_next) rule->env_names.insert(Attribute(line, "value"));
      key_next = false;
    } else if (absl::StartsWith(line, "<label ") ||
               absl::StartsWith(line, "<string value=")) {
      std::vector<std::string> *to = list == "srcs"   ? &rule->srcs
                                     : list == "hdrs" ? &rule->hdrs
                                     : list == "deps" ? &rule->deps
                                     : list == "data" ? &rule->data
                                     : list == "args" ? &rule->args
                                                      : nullptr;
      if (to != nullptr) to->push_back(Attribute(line, "value"));
    } else if (absl::StartsWith(line, "<string name=\"generator_name\"")) {
      rule->generator = Attribute(line, "value");
    } else if (absl::StartsWith(line, "<string name=\"generator_location\"")) {
      rule->location = Attribute(line, "value");
    }
  }
  return rules;
}

std::string Basename(const std::string &label) {
  return fs::path(label.substr(label.find(':') + 1)).filename().string();
}

// The files that define a switch, which a test only uses: every test links or
// sources them, so a read there is not a read by the test.
bool DefinesSwitch(const std::string &label) {
  static const auto *const kDefiners = new std::set<std::string>{
      "//test/qemu:guest/strace_lib.sh", "//test/qemu:guest/init",
      "//dcfs/testonly:hypervisor.h", "//test/qemu:scripts/run-qemu.sh"};
  return kDefiners->contains(label);
}

fs::path PathOf(const std::string &label, const fs::path &root) {
  const size_t colon = label.find(':');
  return root / label.substr(2, colon - 2) / label.substr(colon + 1);
}

// The file a shell line sources (`. file` or `source file`), by its basename,
// or "".
std::string Sourced(std::string_view raw) {
  std::string_view line = absl::StripAsciiWhitespace(raw);
  if (!absl::ConsumePrefix(&line, ". ") &&
      !absl::ConsumePrefix(&line, "source ")) {
    return "";
  }
  line = absl::StripAsciiWhitespace(line);
  while (absl::ConsumeSuffix(&line, "\"") || absl::ConsumeSuffix(&line, ";")) {
  }
  return std::string(line.substr(
      line.rfind('/') == std::string_view::npos ? 0 : line.rfind('/') + 1));
}

// The labels of the sources of one guest test. A qemu_cc_test's: the srcs of
// the cc_binary its macro call defines beside it, and the srcs and hdrs of the
// libraries of the repository it links. A qemu_test's: its guest script and
// the files in its `data` that the script sources, as far as they go.
std::vector<std::string> OwnFiles(const std::string &label,
                                  const std::map<std::string, Rule> &rules,
                                  const fs::path &root) {
  const Rule &test = rules.at(label);
  const std::string package = label.substr(0, label.find(':') + 1);
  std::vector<std::string> files;
  std::set<std::string> seen;
  std::vector<std::string> pending;
  for (const auto &[other, rule] : rules) {
    if (rule.kind == "cc_binary" && absl::StartsWith(other, package) &&
        rule.generator == test.generator && rule.location == test.location) {
      pending.push_back(other);
    }
  }
  while (!pending.empty()) {
    const std::string rule_label = pending.back();
    pending.pop_back();
    if (!seen.insert(rule_label).second || !rules.contains(rule_label))
      continue;
    const Rule &rule = rules.at(rule_label);
    for (const auto *list : {&rule.srcs, &rule.hdrs}) {
      for (const std::string &file : *list) {
        if (absl::StartsWith(file, "//") && !DefinesSwitch(file)) {
          files.push_back(file);
        }
      }
    }
    for (const std::string &dep : rule.deps) {
      if (absl::StartsWith(dep, "//")) pending.push_back(dep);
    }
  }
  if (!seen.empty()) return files;
  for (const std::string &data : test.data) {
    if (absl::c_linear_search(test.args, Basename(data)))
      pending.push_back(data);
  }
  while (!pending.empty()) {
    const std::string file = pending.back();
    pending.pop_back();
    if (!seen.insert(file).second) continue;
    files.push_back(file);
    std::ifstream in(PathOf(file, root));
    std::string line;
    while (std::getline(in, line)) {
      const std::string name = Sourced(line);
      if (name.empty()) continue;
      // The initramfs installs guest/*.sh in the guest, so a sourced name
      // is one of those or a file beside the script that sources it.
      const std::string colon_path = file.substr(file.find(':') + 1);
      const size_t slash = colon_path.rfind('/');
      const std::string beside = absl::StrCat(
          file.substr(0, file.find(':') + 1),
          slash == std::string::npos ? "" : colon_path.substr(0, slash + 1),
          name);
      for (const std::string &candidate :
           {absl::StrCat("//test/qemu:guest/", name), beside}) {
        if (!DefinesSwitch(candidate) && fs::exists(PathOf(candidate, root))) {
          pending.push_back(candidate);
        }
      }
    }
  }
  return files;
}

bool IsCxx(const fs::path &path) {
  const std::string ext = path.extension().string();
  return ext == ".cc" || ext == ".h" || ext == ".c";
}

// "file:line: reads SWITCH" for each code line of the file that reads one; a
// comment is not a read. A shell comment starts with `#`; in C and C++ `#`
// starts a directive and a comment is `//` or a `/* */` block, so a line
// starting with `*` is code in shell (a case pattern) and in C++ (a
// dereference) alike.
std::vector<std::string> Reads(const fs::path &path, const fs::path &root) {
  const bool cxx = IsCxx(path);
  std::vector<std::string> reads;
  std::ifstream in(path);
  std::string raw;
  bool in_block = false;
  for (int number = 1; std::getline(in, raw); ++number) {
    const std::string_view line = absl::StripLeadingAsciiWhitespace(raw);
    if (cxx) {
      if (in_block) {
        in_block = !absl::StrContains(line, "*/");
        continue;
      }
      if (absl::StartsWith(line, "//")) continue;
      if (absl::StartsWith(line, "/*")) {
        in_block = !absl::StrContains(line, "*/");
        continue;
      }
    } else if (absl::StartsWith(line, "#")) {
      continue;
    }
    for (const Switch &s : Switches()) {
      if (absl::c_all_of(s.words, [&](std::string_view w) {
            return absl::StrContains(line, w);
          })) {
        reads.push_back(absl::StrCat(fs::relative(path, root).string(), ":",
                                     number, " reads ", s.name));
      }
    }
  }
  return reads;
}

// One line for each guest test without the tag whose own files read the
// accelerator, naming the file and line.
std::vector<std::string> UntaggedReaders(
    const std::map<std::string, Rule> &rules,
    const std::set<std::string> &tagged, const fs::path &root) {
  std::vector<std::string> problems;
  for (const auto &[label, rule] : rules) {
    if (rule.kind != "sh_test" || !absl::c_linear_search(rule.srcs, kRunner) ||
        tagged.contains(label) ||
        rule.env_names.contains(std::string(kForceTcg))) {
      continue;
    }
    for (const std::string &file : OwnFiles(label, rules, root)) {
      // A label that is a rule is a generated file: not a source to read.
      if (!absl::StartsWith(file, "//") || rules.contains(file)) continue;
      const fs::path path = PathOf(file, root);
      if (!fs::exists(path)) {
        problems.push_back(
            absl::StrCat(label, ": its own file ", file, " does not exist"));
        continue;
      }
      for (const std::string &read : Reads(path, root)) {
        problems.push_back(
            absl::StrCat(label, " lacks the tag ", kTag, ": ", read));
      }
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
  return absl::StrCat("<string name=\"generator_name\" value=\"", name,
                      "\"/>\n<string name=\"generator_location\" "
                      "value=\"t:1:1\"/>\n");
}

// The rule qemu_test makes: run-qemu.sh in srcs, files in data, the guest
// script's basename among the args.
std::string ShTest(const std::string &name,
                   const std::vector<std::string> &data,
                   const std::string &script,
                   const std::string &env_name = "") {
  const std::string env =
      env_name.empty() ? ""
                       : absl::StrCat("<pair>\n<string value=\"", env_name,
                                      "\"/>\n<string value=\"1\"/>\n</pair>\n");
  const std::string args =
      script.empty() ? "" : absl::StrCat("<string value=\"", script, "\"/>\n");
  return absl::StrCat(
      "<rule class=\"sh_test\" location=\"t:1:1\" name=\"", Label(name),
      "\">\n", Generated(name), "<list name=\"srcs\">\n<label value=\"",
      kRunner, "\"/>\n</list>\n", Labels("data", data),
      "<list name=\"args\">\n", args, "</list>\n<dict name=\"env\">\n", env,
      "</dict>\n</rule>\n");
}

// The binary a qemu_cc_test defines beside its sh_test, and what it links.
std::string Binary(const std::string &name, const std::string &source,
                   const std::vector<std::string> &deps = {}) {
  return absl::StrCat("<rule class=\"cc_binary\" location=\"t:1:1\" name=\"",
                      Label(name), "_bin\">\n", Generated(name),
                      Labels("srcs", {source}), Labels("deps", deps),
                      "</rule>\n");
}

std::string Library(const std::string &name,
                    const std::vector<std::string> &srcs,
                    const std::vector<std::string> &hdrs) {
  return absl::StrCat("<rule class=\"cc_library\" location=\"t:2:1\" name=\"",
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
    root_ = fs::path(std::getenv("TEST_TMPDIR")) /
            ::testing::UnitTest::GetInstance()->current_test_info()->name();
    fs::create_directories(root_ / "t");
  }

  std::vector<std::string> Check(
      const std::map<std::string, std::string> &files, const std::string &xml,
      const std::set<std::string> &tagged = {}) {
    // A name with a directory is relative to the root, any other is in t/.
    for (const auto &[name, text] : files) {
      const fs::path path = name.find('/') == std::string::npos
                                ? root_ / "t" / name
                                : root_ / name;
      fs::create_directories(path.parent_path());
      std::ofstream(path) << text;
    }
    return UntaggedReaders(ReadGraph(xml), tagged, root_);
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
      ElementsAre("//t:a_test lacks the tag no-remote-exec: "
                  "t/a.sh:2 reads DCFS_FORCE_TCG"));
}

TEST_F(FixtureTest, TaggedScriptReadingForceTcgPasses) {
  EXPECT_THAT(Check({{"a.sh", "[ -n \"$DCFS_FORCE_TCG\" ] && x\n"}}, ShCase(),
                    {"//t:a_test"}),
              IsEmpty());
}

TEST_F(FixtureTest, HelperThatDefinesTheSwitchIsNotARead) {
  EXPECT_THAT(Check({{"a.sh", ". \"$(dirname \"$0\")/strace_lib.sh\"\n"},
                     {"test/qemu/guest/strace_lib.sh",
                      "budget_unheld_reason() { echo TCG; }\n"}},
                    ShCase()),
              IsEmpty());
}

TEST_F(FixtureTest, ATestSpecificFileNamedLikeADefiningOneIsRead) {
  EXPECT_THAT(Check({{"a.sh", ". \"$(dirname \"$0\")/strace_lib.sh\"\n"},
                     {"strace_lib.sh", "echo \"$DCFS_ACCEL\"\n"}},
                    ShCase()),
              ElementsAre("//t:a_test lacks the tag no-remote-exec: "
                          "t/strace_lib.sh:1 reads DCFS_ACCEL"));
}

TEST_F(FixtureTest, ScriptSourcingAGuestHelperTheInitramfsInstallsReadsIt) {
  EXPECT_THAT(Check({{"a.sh", ". \"$(dirname \"$0\")/helper.sh\"\n"},
                     {"test/qemu/guest/helper.sh", "echo \"$DCFS_ACCEL\"\n"}},
                    ShCase()),
              ElementsAre("//t:a_test lacks the tag no-remote-exec: "
                          "test/qemu/guest/helper.sh:1 reads DCFS_ACCEL"));
}

TEST_F(FixtureTest, ScriptSourcingATestSpecificHelperReadsThroughIt) {
  EXPECT_THAT(Check({{"a.sh", ". \"$(dirname \"$0\")/helper.sh\"\n"},
                     {"helper.sh", "echo \"$DCFS_ACCEL\"\n"}},
                    ShCase()),
              ElementsAre("//t:a_test lacks the tag no-remote-exec: "
                          "t/helper.sh:1 reads DCFS_ACCEL"));
}

TEST_F(FixtureTest, CcTestReadsThroughItsBinarySources) {
  EXPECT_THAT(
      Check({{"a.cc", "int f() { return HypervisorSignature().size(); }\n"},
             {"b.cc", "#include \"x\"\n"}},
            absl::StrCat(CcCase(), ShTest("b_test", {}, ""),
                         Binary("b_test", "b.cc"))),
      ElementsAre("//t:a_test lacks the tag no-remote-exec: "
                  "t/a.cc:1 reads the CPUID hypervisor signature"));
}

TEST_F(FixtureTest, CcTestReadsThroughATestSpecificLibrary) {
  EXPECT_THAT(
      Check(
          {{"a.cc", "int main() {}\n"},
           {"lib.cc", "bool f() { return access(\"/dev/kvm\", W_OK); }\n"},
           {"lib.h", "int f();\n"}},
          absl::StrCat(CcCase({"lib"}), Library("lib", {"lib.cc"}, {"lib.h"}))),
      ElementsAre("//t:a_test lacks the tag no-remote-exec: "
                  "t/lib.cc:1 reads /dev/kvm"));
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

TEST_F(FixtureTest, AHashLineIsCodeInCxx) {
  EXPECT_THAT(Check({{"a.cc", "#include <cpuid.h>\n"}}, CcCase()), SizeIs(1));
}

TEST_F(FixtureTest, ATestThatForcesTcgReadsNothingThatCanDiffer) {
  EXPECT_THAT(Check({{"a.cc", "auto s = HypervisorSignature();\n"}},
                    absl::StrCat(ShTest("a_test", {}, "", "DCFS_FORCE_TCG"),
                                 Binary("a_test", "a.cc"))),
              IsEmpty());
}

TEST_F(FixtureTest, AnOwnFileThatDoesNotExistIsAProblem) {
  EXPECT_THAT(Check({}, ShCase()),
              ElementsAre("//t:a_test: its own file //t:a.sh does not exist"));
}

// One line for each switch of the table, so that removing one fails.
TEST_F(FixtureTest, EachSwitchIsFound) {
  const std::vector<std::pair<std::string, std::string>> cases = {
      {"sh", "[ -n \"$DCFS_FORCE_TCG\" ]"},
      {"sh", "echo \"$DCFS_ACCEL\""},
      {"sh", "grep dcfs_accel=tcg /proc/cmdline"},
      {"sh", "budget_unheld_reason \"$x\""},
      {"sh", "[ -w /dev/kvm ]"},
      {"sh", "echo using tcg"},
      {"cc", "auto s = HypervisorSignature();"},
      {"cc", "__cpuid(1, a, b, c, d);"},
      {"cc", "#include <cpuid.h>"},
      {"cc", "constexpr char kSig[] = \"KVMKVMKVM\";"},
      {"cc", "constexpr char kSig[] = \"TCGTCGTCGTCG\";"},
      {"sh", "grep hypervisor /proc/cpuinfo"},
  };
  EXPECT_EQ(cases.size(), Switches().size());
  for (const auto &[kind, text] : cases) {
    SCOPED_TRACE(text);
    const std::string file = kind == "sh" ? "a.sh" : "a.cc";
    EXPECT_THAT(Check({{file, absl::StrCat(text, "\n")}},
                      kind == "sh" ? ShCase() : CcCase()),
                SizeIs(1));
  }
}

std::string Slurp(const char *variable) {
  const char *path = std::getenv(variable);
  EXPECT_NE(path, nullptr) << variable;
  std::ifstream in(path == nullptr ? "" : path);
  EXPECT_TRUE(in.is_open()) << variable;
  std::stringstream text;
  text << in.rdbuf();
  return text.str();
}

class RealTreeTest : public ::testing::Test {
 protected:
  void SetUp() override {
    const char *anchor = std::getenv("MODULE_BAZEL");
    ASSERT_NE(anchor, nullptr);
    root_ = fs::canonical(anchor).parent_path();
    for (std::string_view line : absl::StrSplit(Slurp("TAGGED_TESTS"), '\n')) {
      if (!line.empty()) tagged_.insert(std::string(line));
    }
    rules_ = ReadGraph(Slurp("TEST_GRAPH"));
    ASSERT_TRUE(absl::c_any_of(rules_, [](const auto &entry) {
      return absl::c_linear_search(entry.second.srcs, kRunner);
    }));
  }

  fs::path root_;
  std::set<std::string> tagged_;
  std::map<std::string, Rule> rules_;
};

TEST_F(RealTreeTest, EveryTestThatReadsTheAcceleratorIsTagged) {
  EXPECT_THAT(UntaggedReaders(rules_, tagged_, root_), IsEmpty())
      << "guest tests that read the accelerator and lack the tag";
}

// Positive control: the check sees what the hand-made tags are for, so a
// clean run above is not a check that reads nothing.
TEST_F(RealTreeTest, WithNoTagsItFindsTheTestsThatReadTheAccelerator) {
  EXPECT_THAT(UntaggedReaders(rules_, {}, root_),
              ::testing::IsSupersetOf(
                  {::testing::HasSubstr(
                       "//test/qemu:kvm_boot_test lacks the tag "
                       "no-remote-exec: test/qemu/guest/kvm_boot_test.cc:"),
                   ::testing::HasSubstr(
                       "//test/qemu:cancel_test lacks the tag "
                       "no-remote-exec: test/qemu/guest/cancel.sh:")}));
}

}  // namespace
