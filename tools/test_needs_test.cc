// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
// test/qemu/test_needs.txt says what each guest test needs of the machine it
// runs on (the header of the file lists the needs). A need that the test's
// own sources, its arguments or the budget list show is derived here, so a
// guest test cannot read the accelerator, hold I/O budgets, use BPF kprobes
// or load a kernel module without declaring it; a need that only a reader can
// judge (smp, real_time) is listed by hand with its evidence, and every test
// with two or more CPUs is accounted for by `smp` or `cpus_faster`.
// Reads //tools:test_graph and test/qemu/guest/io_budgets.txt, and the real
// tree through MODULE.bazel.
#include <algorithm>
#include <cstdlib>
#include <filesystem>
#include <fstream>
#include <map>
#include <optional>
#include <set>
#include <sstream>
#include <string>
#include <string_view>
#include <vector>

#include "absl/algorithm/container.h"
#include "absl/strings/ascii.h"
#include "absl/strings/match.h"
#include "absl/strings/str_cat.h"
#include "absl/strings/str_join.h"
#include "absl/strings/str_split.h"
#include "absl/strings/strip.h"
#include "gmock/gmock.h"
#include "gtest/gtest.h"
#include "tools/guest_test_graph.h"

namespace {

namespace fs = std::filesystem;
using guest_graph::Rule;
using ::testing::ElementsAre;
using ::testing::IsEmpty;
using ::testing::SizeIs;

// The modules every guest test loads for its filesystems and disks; a row
// names the modules beyond these.
const std::set<std::string> &Baseline() {
  static const auto *const kModules =
      new std::set<std::string>{"ext4", "fuse", "virtio_blk"};
  return *kModules;
}

// Module names as the bundle a qemu_test loads spells them
// (modules_<name>_<name>.cpio.gz); names contain underscores.
const std::vector<std::string> &KnownModules() {
  static const auto *const kModules = new std::vector<std::string>{
      "dm_log_writes", "dm_snapshot", "dm_flakey", "dm_delay", "virtio_scsi",
      "virtio_blk",    "overlay",     "lockd",     "btrfs",    "nfsv3",
      "nfsv4",         "nfsd",        "sd_mod",    "ext4",     "fuse",
      "loop",          "xfs"};
  return *kModules;
}

// The needs a row may name. cpus_faster is not a need: it marks a test with
// two or more CPUs that keeps them because it is faster or behaves differently
// with one, and needs no real parallelism.
const std::set<std::string> &Vocabulary() {
  static const auto *const kNeeds = [] {
    auto *needs = new std::set<std::string>{
        "cpus_faster",   "held_budgets", "kernel_min_6_18", "killable_machine",
        "kprobes",       "kvm",          "nfs_server",      "real_time",
        "scsi",          "smp",          "stable_timing",   "systemd_image",
        "virtio_devices"};
    for (const std::string &module : KnownModules()) {
      if (!Baseline().contains(module)) needs->insert("module_" + module);
    }
    return needs;
  }();
  return *kNeeds;
}

// Needs the check derives both ways: a row exists exactly when the derivation
// finds the need (one module_<name> for each module of the bundle beyond the
// baseline). The others are derived one way (a derived need needs its row) or
// are hand-listed.
bool IsExact(const std::string &need) {
  static const auto *const kNeeds = new std::set<std::string>{
      "held_budgets", "killable_machine", "kprobes",       "nfs_server",
      "scsi",         "systemd_image",    "virtio_devices"};
  return kNeeds->contains(need) || absl::StartsWith(need, "module_");
}

struct Row {
  int line = 0;
  std::string label;
  std::string need;
  std::string evidence;
};

// The rows of the file and a problem for each line that is not one.
std::vector<Row> ParseRows(const std::string &text,
                           std::vector<std::string> *problems) {
  std::vector<Row> rows;
  int number = 0;
  for (std::string_view line : absl::StrSplit(text, '\n')) {
    ++number;
    if (line.empty() || line.front() == '#') continue;
    std::vector<std::string> fields = absl::StrSplit(line, " | ");
    if (fields.size() != 3 || !absl::StartsWith(fields[0], "//") ||
        fields[1].empty() || fields[2].empty()) {
      problems->push_back(absl::StrCat(
          "line ", number, ": not `//label | need | evidence`: ", line));
      continue;
    }
    rows.push_back({number, fields[0], fields[1], fields[2]});
  }
  return rows;
}

// Whether a bundle name is made of known modules, and which.
bool BundleModules(const std::string &bundle, std::set<std::string> *modules) {
  std::string_view rest = bundle;
  while (!rest.empty()) {
    const auto module = absl::c_find_if(KnownModules(), [&](const auto &m) {
      return absl::StartsWith(rest, m) &&
             (rest.size() == m.size() || rest[m.size()] == '_');
    });
    if (module == KnownModules().end()) return false;
    modules->insert(*module);
    rest.remove_prefix(std::min(rest.size(), module->size() + 1));
  }
  return true;
}

// What the sources of a test show it needs: need -> evidence.
std::map<std::string, std::string> Derived(
    const std::string &label, const std::map<std::string, Rule> &rules,
    const std::set<std::string> &budgeted, const fs::path &root,
    std::vector<std::string> *problems) {
  const Rule &rule = rules.at(label);
  std::map<std::string, std::string> needs;
  if (!rule.env_names.contains(std::string(guest_graph::kForceTcg))) {
    const std::vector<std::string> reads =
        guest_graph::AcceleratorReads(label, rules, root, problems);
    if (!reads.empty()) needs["kvm"] = reads.front();
  }
  if (budgeted.contains(label)) needs["held_budgets"] = "io_budgets.txt";
  static const auto *const kKprobes = new std::vector<guest_graph::Switch>{
      {"a kprobe", {"kprobe"}}, {"the BPF cost attribution", {"cost_bpf"}}};
  for (const std::string &file : guest_graph::OwnFiles(label, rules, root)) {
    const fs::path path = guest_graph::PathOf(file, root);
    if (!absl::StartsWith(file, "//") || rules.contains(file) ||
        !fs::exists(path)) {
      continue;
    }
    const std::vector<std::string> reads =
        guest_graph::Reads(path, root, *kKprobes);
    if (!reads.empty()) needs["kprobes"] = reads.front();
  }
  // The attribution tool and its BPF programs reach a test through its data
  // or through the initramfs genrule qemu_cc_test makes beside it.
  std::vector<std::string> inputs = rule.inputs;
  if (const guest_graph::Rule *initramfs =
          guest_graph::InitramfsOf(label, rules);
      initramfs != nullptr) {
    inputs.insert(inputs.end(), initramfs->inputs.begin(),
                  initramfs->inputs.end());
  }
  for (const std::string &input : inputs) {
    if (input == "//test/qemu:cost_attribution" ||
        input == "//test/qemu:initramfs_read_attribution") {
      needs["kprobes"] = absl::StrCat("input ", input);
    }
  }
  std::set<std::string> modules;
  if (const std::optional<std::string> bundle =
          guest_graph::ModulesBundle(rule);
      !bundle.has_value()) {
    problems->push_back(absl::StrCat(label, " has no modules bundle"));
  } else if (!BundleModules(*bundle, &modules)) {
    problems->push_back(
        absl::StrCat(label, ": the modules bundle ", *bundle,
                     " names a module this check does not know"));
    modules.clear();
  }
  for (const std::string &module : modules) {
    if (!Baseline().contains(module)) {
      needs["module_" + module] =
          absl::StrCat("the modules bundle has ", module);
    }
  }
  if (modules.contains("virtio_scsi")) needs["scsi"] = "virtio_scsi";
  if (modules.contains("nfsd")) needs["nfs_server"] = "nfsd";
  if (absl::c_linear_search(rule.args, "--flight-check")) {
    needs["virtio_devices"] = "--flight-check";
  }
  if (absl::c_linear_search(rule.args, "--power-cut")) {
    needs["killable_machine"] = "--power-cut";
  }
  if (absl::c_linear_search(rule.args, "--systemd-image")) {
    needs["systemd_image"] = "--systemd-image";
  }
  return needs;
}

// One line for each way the file and the tree disagree.
std::vector<std::string> Problems(const std::map<std::string, Rule> &rules,
                                  const std::string &text,
                                  const std::set<std::string> &budgeted,
                                  const fs::path &root) {
  std::vector<std::string> problems;
  const std::vector<Row> rows = ParseRows(text, &problems);
  std::map<std::string, std::map<std::string, const Row *>> declared;
  std::string previous;
  std::set<std::string> lines;
  for (const Row &row : rows) {
    const std::string line =
        absl::StrCat(row.label, " | ", row.need, " | ", row.evidence);
    if (!previous.empty() && line < previous) {
      problems.push_back(absl::StrCat("line ", row.line, ": ", row.label,
                                      " is out of order: sort the rows"));
    }
    previous = line;
    const auto rule = rules.find(row.label);
    if (rule == rules.end() || !guest_graph::IsGuestTest(rule->second)) {
      problems.push_back(absl::StrCat("line ", row.line, ": ", row.label,
                                      " is not a guest test (stale row)"));
      continue;
    }
    if (!Vocabulary().contains(row.need)) {
      problems.push_back(absl::StrCat("line ", row.line, ": ", row.label,
                                      ": unknown need ", row.need));
      continue;
    }
    if (!declared[row.label].emplace(row.need, &row).second) {
      problems.push_back(absl::StrCat("line ", row.line, ": ", row.label,
                                      " declares ", row.need, " twice"));
    }
  }
  for (const auto &[label, rule] : rules) {
    if (!guest_graph::IsGuestTest(rule)) continue;
    const std::map<std::string, const Row *> none;
    const auto found = declared.find(label);
    const auto &mine = found == declared.end() ? none : found->second;
    const std::map<std::string, std::string> derived =
        Derived(label, rules, budgeted, root, &problems);
    for (const auto &[need, evidence] : derived) {
      const auto row = mine.find(need);
      if (row == mine.end()) {
        problems.push_back(
            absl::StrCat(label, " lacks need ", need, ": ", evidence));
      }
    }
    for (const auto &[need, row] : mine) {
      if (IsExact(need) && !derived.contains(need)) {
        problems.push_back(absl::StrCat("line ", row->line, ": ", label,
                                        " declares ", need,
                                        " that nothing in it shows"));
      }
    }
    const bool smp = mine.contains("smp");
    const bool spare = mine.contains("cpus_faster");
    if (guest_graph::Cpus(rule) >= 2 && smp == spare) {
      problems.push_back(absl::StrCat(label, " has ", guest_graph::Cpus(rule),
                                      " CPUs: declare exactly ",
                                      "one of smp and cpus_faster"));
    }
    if (guest_graph::Cpus(rule) < 2 && (smp || spare)) {
      problems.push_back(absl::StrCat(
          label, " has fewer than 2 CPUs: no smp or ", "cpus_faster row"));
    }
  }
  return problems;
}

constexpr std::string_view kManualSuite = "manual_guest_tests_suite(";

// The parentheses of one BUILD line, outside strings and comments, applied to
// `depth`. Sets `closed` when the depth returns to zero and `code_after` when
// code follows the closing parenthesis on the line.
struct LineScan {
  int depth = 0;
  bool closed = false;
  bool code_after = false;
};

LineScan Scan(std::string_view line, int depth) {
  LineScan scan{depth, false, false};
  char quote = 0;
  for (size_t i = 0; i < line.size(); ++i) {
    const char c = line[i];
    if (quote != 0) {
      if (c == '\\') {
        ++i;
      } else if (c == quote) {
        quote = 0;
      }
    } else if (c == '#') {
      break;
    } else if (scan.closed) {
      scan.code_after = scan.code_after || !absl::ascii_isspace(c);
    } else if (c == '"' || c == '\'') {
      quote = c;
    } else if (c == '(') {
      ++scan.depth;
    } else if (c == ')' && --scan.depth == 0) {
      scan.closed = true;
    }
  }
  return scan;
}

// One line for each package whose BUILD.bazel does not end with a call of the
// macro that lists its manual guest tests. native.existing_rules() sees only
// the targets declared above the call, so a target after it would be missed.
// The call ends where its parentheses close.
std::vector<std::string> ManualSuiteProblems(
    const fs::path &root, const std::vector<std::string> &packages) {
  std::vector<std::string> problems;
  for (const std::string &package : packages) {
    const std::string build = absl::StrCat(package, "/BUILD.bazel");
    std::ifstream in(root / build);
    if (!in.is_open()) {
      problems.push_back(absl::StrCat(build, " does not exist"));
      continue;
    }
    int calls = 0;
    bool in_call = false;
    bool after = false;
    int depth = 0;
    std::string line;
    while (std::getline(in, line)) {
      if (!in_call && absl::StartsWith(line, kManualSuite)) {
        ++calls;
        in_call = true;
        depth = 0;
      } else if (!in_call) {
        if (calls > 0 && !line.empty() && line.front() != '#') after = true;
        continue;
      }
      const LineScan scan = Scan(line, depth);
      depth = scan.depth;
      after = after || scan.code_after;
      if (scan.closed) in_call = false;
    }
    if (calls == 0) {
      problems.push_back(
          absl::StrCat(build, " does not call manual_guest_tests_suite"));
    } else if (calls > 1) {
      problems.push_back(absl::StrCat(
          build, " calls manual_guest_tests_suite more than once"));
    } else if (after) {
      problems.push_back(
          absl::StrCat(build,
                       ": a target is declared after "
                       "manual_guest_tests_suite, which would miss it"));
    }
  }
  return problems;
}

std::string Label(const std::string &name) {
  return absl::StrCat("//t:", name);
}

struct Guest {
  std::string name = "a_test";
  std::string bundle = "ext4_fuse_virtio_blk";
  int cpus = 1;
  std::string script = "a.sh";
  std::vector<std::string> flags;
  std::vector<std::string> data;
  std::string env;
  bool trace = false;        // a _tla_trace_test, which has no sh_test script
  std::string trace_source;  // the unit binary in a trace test's initramfs
  std::string trace_script;  // its guest_script, with the shared initramfs
  bool no_bundle = false;    // no modules bundle
};

// The rule formal/trace.bzl's _tla_trace_test makes: no srcs, no args, the
// modules bundle in an attribute.
std::string TraceXml(const Guest &guest) {
  const std::string modules =
      guest.no_bundle
          ? ""
          : absl::StrCat("<label name=\"modules\" value=\"//t:modules_",
                         guest.bundle, ".cpio.gz\"/>\n");
  // As the real rules do: a unit test's initramfs is built by a genrule from
  // a binary of its own; a script test's is the shared initramfs_traced,
  // named by its rule.
  std::string initramfs;
  std::string rules;
  if (!guest.trace_source.empty()) {
    initramfs = "<label name=\"initramfs\" value=\"//t:unit.cpio.gz\"/>\n";
    rules = absl::StrCat(
        "<rule class=\"genrule\" location=\"t:5:1\" "
        "name=\"//t:unit_initramfs\">"
        "\n<list name=\"srcs\">\n<label value=\"//t:unit_bin\"/>\n</list>\n"
        "<list name=\"outs\">\n<output value=\"//t:unit.cpio.gz\"/>\n</list>\n"
        "</rule>\n",
        "<rule class=\"cc_binary\" location=\"t:6:1\" name=\"//t:unit_bin\">\n",
        "<string name=\"generator_name\" value=\"unit\"/>\n",
        "<string name=\"generator_location\" value=\"t:6:1\"/>\n",
        "<list name=\"srcs\">\n<label value=\"//t:", guest.trace_source,
        "\"/>\n</list>\n</rule>\n");
  }
  std::string script;
  if (!guest.trace_script.empty()) {
    initramfs = "<label name=\"initramfs\" value=\"//t:initramfs_traced\"/>\n";
    script = absl::StrCat("<string name=\"guest_script\" value=\"",
                          guest.trace_script, "\"/>\n");
    rules = absl::StrCat(
        "<rule class=\"genrule\" location=\"t:5:1\" "
        "name=\"//t:initramfs_traced\">\n<list name=\"srcs\">\n"
        "<label value=\"//t:shared_bin\"/>\n</list>\n</rule>\n"
        "<rule class=\"cc_binary\" location=\"t:6:1\" "
        "name=\"//t:shared_bin\">\n"
        "<string name=\"generator_name\" value=\"shared\"/>\n"
        "<string name=\"generator_location\" value=\"t:6:1\"/>\n"
        "<list name=\"srcs\">\n<label value=\"//t:shared.cc\"/>\n</list>\n"
        "</rule>\n");
  }
  return absl::StrCat(
      "<rule class=\"_tla_trace_test\" location=\"t:1:1\" name=\"",
      Label(guest.name),
      "\">\n<list name=\"tags\">\n<string value=\"cpu:", guest.cpus,
      "\"/>\n</list>\n<string name=\"generator_name\" value=\"", guest.name,
      "\"/>\n<string name=\"generator_location\" ", "value=\"t:1:1\"/>\n",
      modules, initramfs, script, "</rule>\n", rules);
}

std::string Xml(const Guest &guest) {
  if (guest.trace) return TraceXml(guest);
  std::string args = absl::StrCat(
      "<string value=\"--modules\"/>\n", "<string value=\"$(location ",
      guest.no_bundle ? "//t:vmlinuz"
                      : absl::StrCat(":modules_", guest.bundle, ".cpio.gz"),
      ")\"/>\n");
  for (const std::string &flag : guest.flags) {
    absl::StrAppend(&args, "<string value=\"", flag, "\"/>\n");
  }
  absl::StrAppend(&args, "<string value=\"", guest.script, "\"/>\n");
  std::string data =
      absl::StrCat("<label value=\"", guest_graph::kRunner, "\"/>\n");
  std::string files;
  std::string inputs;
  for (const std::string &file : guest.data) {
    absl::StrAppend(&files, "<label value=\"", file, "\"/>\n");
    absl::StrAppend(&inputs, "<rule-input name=\"", file, "\"/>\n");
  }
  const std::string env =
      guest.env.empty()
          ? ""
          : absl::StrCat("<pair>\n<string value=\"", guest.env,
                         "\"/>\n<string value=\"1\"/>\n</pair>\n");
  return absl::StrCat(
      "<rule class=\"sh_test\" location=\"t:1:1\" name=\"", Label(guest.name),
      "\">\n<list name=\"tags\">\n<string value=\"cpu:", guest.cpus,
      "\"/>\n</list>\n<string name=\"generator_name\" value=\"", guest.name,
      "\"/>\n<string name=\"generator_location\" value=\"t:1:1\"/>\n",
      "<list name=\"srcs\">\n", data, "</list>\n<list name=\"data\">\n",
      "<label value=\"//t:", guest.script, "\"/>\n", files,
      "</list>\n<list name=\"args\">\n", args, "</list>\n",
      "<dict name=\"env\">\n", env, "</dict>\n", inputs, "</rule>\n");
}

class FixtureTest : public ::testing::Test {
 protected:
  void SetUp() override {
    root_ = fs::path(std::getenv("TEST_TMPDIR")) /
            ::testing::UnitTest::GetInstance()->current_test_info()->name();
    fs::create_directories(root_ / "t");
  }

  // The problems of one tree: guests, files (a name without a directory is in
  // t/), the text of the file, and the budgeted labels.
  std::vector<std::string> Check(
      const std::vector<Guest> &guests,
      const std::map<std::string, std::string> &files, const std::string &text,
      const std::set<std::string> &budgeted = {},
      const std::string &extra_xml = "") {
    for (const auto &[name, content] : files) {
      const fs::path path = name.find('/') == std::string::npos
                                ? root_ / "t" / name
                                : root_ / name;
      fs::create_directories(path.parent_path());
      std::ofstream(path) << content;
    }
    std::string xml = extra_xml;
    for (const Guest &guest : guests) absl::StrAppend(&xml, Xml(guest));
    return Problems(guest_graph::ReadGraph(xml), text, budgeted, root_);
  }

  fs::path root_;
};

const std::map<std::string, std::string> kQuiet = {{"a.sh", "echo hi\n"}};

TEST_F(FixtureTest, ACleanTreePasses) {
  EXPECT_THAT(Check({Guest{}}, kQuiet, "# header\n"), IsEmpty());
}

TEST_F(FixtureTest, AStaleRowFails) {
  EXPECT_THAT(
      Check({Guest{}}, kQuiet, "//t:gone_test | kvm | read /dev/kvm\n"),
      ElementsAre("line 1: //t:gone_test is not a guest test (stale row)"));
}

TEST_F(FixtureTest, AnAcceleratorReaderWithNoRowFails) {
  EXPECT_THAT(
      Check({Guest{}}, {{"a.sh", "[ -w /dev/kvm ] || exit 1\n"}}, ""),
      ElementsAre("//t:a_test lacks need kvm: t/a.sh:1 reads /dev/kvm"));
}

TEST_F(FixtureTest, AnAcceleratorReaderWithItsRowPasses) {
  EXPECT_THAT(Check({Guest{}}, {{"a.sh", "[ -w /dev/kvm ] || exit 1\n"}},
                    "//t:a_test | kvm | reads /dev/kvm\n"),
              IsEmpty());
}

TEST_F(FixtureTest, ATestThatForcesTcgNeedsNoKvm) {
  Guest guest;
  guest.env = "DCFS_FORCE_TCG";
  EXPECT_THAT(Check({guest}, {{"a.sh", "[ -w /dev/kvm ]\n"}}, ""), IsEmpty());
}

TEST_F(FixtureTest, ABudgetedTestWithNoRowFails) {
  EXPECT_THAT(Check({Guest{}}, kQuiet, "", {"//t:a_test"}),
              ElementsAre("//t:a_test lacks need held_budgets: "
                          "io_budgets.txt"));
}

TEST_F(FixtureTest, ABudgetedTestWithItsRowPasses) {
  EXPECT_THAT(
      Check({Guest{}}, kQuiet, "//t:a_test | held_budgets | io_budgets.txt\n",
            {"//t:a_test"}),
      IsEmpty());
}

TEST_F(FixtureTest, ARowForNeedsNothingShowsFails) {
  EXPECT_THAT(Check({Guest{}}, kQuiet, "//t:a_test | held_budgets | x\n"),
              ElementsAre("line 1: //t:a_test declares held_budgets that "
                          "nothing in it shows"));
}

TEST_F(FixtureTest, KprobesInOwnSourcesNeedARow) {
  EXPECT_THAT(
      Check({Guest{}}, {{"a.sh", "echo p > $T/kprobe_events\n"}}, ""),
      ElementsAre("//t:a_test lacks need kprobes: t/a.sh:1 reads a kprobe"));
  EXPECT_THAT(Check({Guest{}}, {{"a.sh", "# a kprobe in a comment\n"}}, ""),
              IsEmpty());
}

TEST_F(FixtureTest, TheCostAttributionBinaryNeedsKprobes) {
  Guest guest;
  guest.data = {"//test/qemu:cost_attribution"};
  EXPECT_THAT(Check({guest}, kQuiet, ""),
              ElementsAre("//t:a_test lacks need kprobes: input "
                          "//test/qemu:cost_attribution"));
}

TEST_F(FixtureTest, TheCostAttributionBinaryInTheInitramfsNeedsKprobes) {
  const std::string initramfs =
      "<rule class=\"genrule\" location=\"t:1:1\" name=\"//t:a_test_initramfs"
      "\">\n<rule-input name=\"//test/qemu:cost_attribution\"/>\n</rule>\n";
  EXPECT_THAT(Check({Guest{}}, kQuiet, "", {}, initramfs),
              ElementsAre("//t:a_test lacks need kprobes: input "
                          "//test/qemu:cost_attribution"));
}

TEST_F(FixtureTest, EachModuleBeyondTheBaselineNeedsItsOwnRow) {
  Guest guest;
  guest.bundle = "dm_flakey_ext4_fuse_loop_virtio_blk_xfs";
  EXPECT_THAT(Check({guest}, kQuiet, ""),
              ElementsAre("//t:a_test lacks need module_dm_flakey: the "
                          "modules bundle has dm_flakey",
                          "//t:a_test lacks need module_loop: the modules "
                          "bundle has loop",
                          "//t:a_test lacks need module_xfs: the modules "
                          "bundle has xfs"));
  EXPECT_THAT(Check({guest}, kQuiet,
                    "//t:a_test | module_dm_flakey | x\n"
                    "//t:a_test | module_loop | x\n"
                    "//t:a_test | module_xfs | x\n"),
              IsEmpty());
  EXPECT_THAT(Check({guest}, kQuiet,
                    "//t:a_test | module_btrfs | x\n"
                    "//t:a_test | module_dm_flakey | x\n"
                    "//t:a_test | module_loop | x\n"
                    "//t:a_test | module_xfs | x\n"),
              ElementsAre("line 1: //t:a_test declares module_btrfs that "
                          "nothing in it shows"));
}

TEST_F(FixtureTest, TheBaselineModulesNeedNoRow) {
  EXPECT_THAT(Check({Guest{}}, kQuiet, ""), IsEmpty());
}

TEST_F(FixtureTest, AModuleTheCheckDoesNotKnowIsAProblem) {
  Guest guest;
  guest.bundle = "ext4_fuse_tcp_virtio_blk";
  EXPECT_THAT(Check({guest}, kQuiet, ""),
              ElementsAre("//t:a_test: the modules bundle "
                          "ext4_fuse_tcp_virtio_blk names a module this "
                          "check does not know"));
}

TEST_F(FixtureTest, ScsiAndNfsServerComeFromTheBundle) {
  Guest guest;
  guest.bundle = "ext4_fuse_nfsd_virtio_blk_virtio_scsi";
  const std::string modules =
      "//t:a_test | module_nfsd | x\n//t:a_test | module_virtio_scsi | x\n";
  EXPECT_THAT(Check({guest}, kQuiet,
                    absl::StrCat(modules, "//t:a_test | nfs_server | nfsd\n",
                                 "//t:a_test | scsi | virtio_scsi\n")),
              IsEmpty());
  EXPECT_THAT(Check({guest}, kQuiet, modules),
              ElementsAre("//t:a_test lacks need nfs_server: nfsd",
                          "//t:a_test lacks need scsi: virtio_scsi"));
}

TEST_F(FixtureTest, RunnerFlagsGiveTheirNeeds) {
  Guest guest;
  guest.flags = {"--flight-check", "--power-cut", "--systemd-image"};
  EXPECT_THAT(Check({guest}, kQuiet, ""),
              ElementsAre("//t:a_test lacks need killable_machine: --power-cut",
                          "//t:a_test lacks need systemd_image: "
                          "--systemd-image",
                          "//t:a_test lacks need virtio_devices: "
                          "--flight-check"));
}

// The binary beside a rule, as qemu_cc_test makes it.
std::string BinaryXml(const std::string &name, const std::string &source) {
  return absl::StrCat(
      "<rule class=\"cc_binary\" location=\"t:1:1\" name=\"", Label(name),
      "_bin\">\n<string name=\"generator_name\" value=\"", name,
      "\"/>\n<string name=\"generator_location\" value=\"t:1:1\"/>\n",
      "<list name=\"srcs\">\n<label value=\"//t:", source,
      "\"/>\n</list>\n</rule>\n");
}

TEST_F(FixtureTest, ATlaTraceTestIsAGuestTestWithItsModulesAttribute) {
  Guest guest;
  guest.trace = true;
  guest.bundle = "ext4_fuse_virtio_blk_xfs";
  EXPECT_THAT(Check({guest}, kQuiet, ""),
              ElementsAre("//t:a_test lacks need module_xfs: the modules "
                          "bundle has xfs"));
  EXPECT_THAT(Check({guest}, kQuiet, "//t:a_test | module_xfs | x\n"),
              IsEmpty());
}

// A real trace test has no binary under its own generator: its own files are
// the sources of the binary its initramfs genrule packs, and its guest script.
TEST_F(FixtureTest, ATlaTraceTestReadsTheAcceleratorThroughItsInitramfs) {
  Guest guest;
  guest.trace = true;
  guest.trace_source = "a.cc";
  EXPECT_THAT(
      Check({guest}, {{"a.cc", "bool k = access(\"/dev/kvm\", 0);\n"}}, ""),
      ElementsAre("//t:a_test lacks need kvm: t/a.cc:1 reads /dev/kvm"));
}

TEST_F(FixtureTest, ATlaTraceTestReadsTheAcceleratorThroughItsGuestScript) {
  Guest guest;
  guest.trace = true;
  guest.trace_script = "a.sh";
  EXPECT_THAT(Check({guest},
                    {{"test/qemu/guest/a.sh", "[ -w /dev/kvm ]\n"},
                     {"shared.cc", "bool k = access(\"/dev/kvm\", 0);\n"}},
                    ""),
              ElementsAre("//t:a_test lacks need kvm: "
                          "test/qemu/guest/a.sh:1 reads /dev/kvm"));
}

TEST_F(FixtureTest, AGuestTestWithoutAModulesBundleIsAProblem) {
  Guest guest;
  guest.no_bundle = true;
  EXPECT_THAT(Check({guest}, kQuiet, ""),
              ElementsAre("//t:a_test has no modules bundle"));
  guest.trace = true;
  EXPECT_THAT(Check({guest}, kQuiet, ""),
              ElementsAre("//t:a_test has no modules bundle"));
}

// Removing a need from IsExact must fail one of these.
TEST_F(FixtureTest, ADerivedNeedWithNothingBehindItFails) {
  for (const std::string need :
       {"held_budgets", "killable_machine", "kprobes", "nfs_server", "scsi",
        "systemd_image", "virtio_devices", "module_xfs"}) {
    SCOPED_TRACE(need);
    EXPECT_THAT(
        Check({Guest{}}, kQuiet, absl::StrCat("//t:a_test | ", need, " | x\n")),
        ElementsAre(absl::StrCat("line 1: //t:a_test declares ", need,
                                 " that nothing in it shows")));
  }
}

TEST_F(FixtureTest, ARowForARuleThatIsNotAGuestTestIsStale) {
  EXPECT_THAT(
      Check({Guest{}}, {{"a.sh", "echo hi\n"}, {"a.cc", "int x;\n"}},
            "//t:a_test_bin | kvm | x\n", {}, BinaryXml("a_test", "a.cc")),
      ElementsAre("line 1: //t:a_test_bin is not a guest test "
                  "(stale row)"));
}

TEST_F(FixtureTest, ATestWithTwoCpusIsAccountedFor) {
  Guest guest;
  guest.cpus = 2;
  EXPECT_THAT(Check({guest}, kQuiet, ""),
              ElementsAre("//t:a_test has 2 CPUs: declare exactly one of smp "
                          "and cpus_faster"));
  EXPECT_THAT(Check({guest}, kQuiet, "//t:a_test | smp | two readers\n"),
              IsEmpty());
  EXPECT_THAT(
      Check({guest}, kQuiet, "//t:a_test | cpus_faster | one process\n"),
      IsEmpty());
  EXPECT_THAT(Check({guest}, kQuiet,
                    "//t:a_test | cpus_faster | x\n"
                    "//t:a_test | smp | y\n"),
              ElementsAre("//t:a_test has 2 CPUs: declare exactly one of smp "
                          "and cpus_faster"));
}

TEST_F(FixtureTest, ATestWithOneCpuDoesNotDeclareSmp) {
  EXPECT_THAT(Check({Guest{}}, kQuiet, "//t:a_test | smp | x\n"),
              ElementsAre("//t:a_test has fewer than 2 CPUs: no smp or "
                          "cpus_faster row"));
}

TEST_F(FixtureTest, AnUnknownNeedFails) {
  EXPECT_THAT(Check({Guest{}}, kQuiet, "//t:a_test | fast | x\n"),
              ElementsAre("line 1: //t:a_test: unknown need fast"));
}

TEST_F(FixtureTest, RowsOutOfOrderFail) {
  EXPECT_THAT(Check({Guest{}}, kQuiet,
                    "//t:a_test | stable_timing | b\n"
                    "//t:a_test | real_time | a\n"),
              ElementsAre("line 2: //t:a_test is out of order: sort the "
                          "rows"));
}

TEST_F(FixtureTest, ADuplicateFails) {
  EXPECT_THAT(Check({Guest{}}, kQuiet,
                    "//t:a_test | real_time | a\n"
                    "//t:a_test | real_time | b\n"),
              ElementsAre("line 2: //t:a_test declares real_time twice"));
}

TEST_F(FixtureTest, AMalformedRowFails) {
  EXPECT_THAT(Check({Guest{}}, kQuiet, "//t:a_test | real_time\n"),
              ElementsAre("line 1: not `//label | need | evidence`: "
                          "//t:a_test | real_time"));
}

class ManualSuiteTest : public ::testing::Test {
 protected:
  void SetUp() override {
    root_ = fs::path(std::getenv("TEST_TMPDIR")) /
            ::testing::UnitTest::GetInstance()->current_test_info()->name();
    fs::create_directories(root_ / "p");
  }

  std::vector<std::string> Check(const std::string &build) {
    std::ofstream(root_ / "p" / "BUILD.bazel") << build;
    return ManualSuiteProblems(root_, {"p"});
  }

  fs::path root_;
};

const char kCall[] =
    "manual_guest_tests_suite(\n    name = \"every_manual_test\",\n"
    "    visibility = [\"//tools:__pkg__\"],\n)\n";

TEST_F(ManualSuiteTest, ACallAtTheEndPasses) {
  EXPECT_THAT(Check(absl::StrCat("qemu_test(name = \"a\")\n\n", kCall)),
              IsEmpty());
  EXPECT_THAT(Check(absl::StrCat(kCall, "\n# a trailing comment\n\n")),
              IsEmpty());
}

TEST_F(ManualSuiteTest, ATargetAfterTheCallFails) {
  EXPECT_THAT(Check(absl::StrCat(kCall, "\nqemu_cc_test(name = \"late\")\n")),
              ElementsAre("p/BUILD.bazel: a target is declared after "
                          "manual_guest_tests_suite, which would miss it"));
  EXPECT_THAT(Check(absl::StrCat(kCall,
                                 "\n[\n    qemu_test(name = x)\n"
                                 "    for x in []\n]\n")),
              SizeIs(1));
}

TEST_F(ManualSuiteTest, ACallEndsWhereItsParenthesesCloseNotAtALineOfItsOwn) {
  EXPECT_THAT(Check("manual_guest_tests_suite(name = \"every_manual_test\")\n"
                    "qemu_test(name = \"late\")\n"),
              ElementsAre("p/BUILD.bazel: a target is declared after "
                          "manual_guest_tests_suite, which would miss it"));
  EXPECT_THAT(Check("manual_guest_tests_suite(\n    name = \"x\",\n)  # note\n"
                    "\n# done\n"),
              IsEmpty());
  EXPECT_THAT(Check("manual_guest_tests_suite(name = \"x\")  # (note\n"),
              IsEmpty());
}

TEST_F(ManualSuiteTest, ParenthesesInStringsAndCommentsDoNotCount) {
  EXPECT_THAT(Check("manual_guest_tests_suite(\n"
                    "    name = \"a)b\",  # a ) in a comment\n"
                    "    visibility = ['//tools:__pkg__'],\n)\n"),
              IsEmpty());
  EXPECT_THAT(Check("manual_guest_tests_suite(\n    name = \"a(b\",\n)\n"
                    "qemu_test(name = \"late\")\n"),
              SizeIs(1));
}

TEST_F(ManualSuiteTest, APackageWithoutTheCallFails) {
  EXPECT_THAT(Check("qemu_test(name = \"a\")\n"),
              ElementsAre("p/BUILD.bazel does not call "
                          "manual_guest_tests_suite"));
}

TEST_F(ManualSuiteTest, ATwoCallsFail) {
  EXPECT_THAT(Check(absl::StrCat(kCall, kCall)),
              ElementsAre("p/BUILD.bazel calls manual_guest_tests_suite "
                          "more than once"));
}

TEST_F(ManualSuiteTest, AMissingBuildFileIsAProblem) {
  EXPECT_THAT(ManualSuiteProblems(root_, {"gone"}),
              ElementsAre("gone/BUILD.bazel does not exist"));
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
    rules_ = guest_graph::ReadGraph(
        absl::StrCat(Slurp("TEST_GRAPH"), Slurp("MANUAL_TEST_GRAPH")));
    for (std::string_view line : absl::StrSplit(Slurp("IO_BUDGETS"), '\n')) {
      if (absl::StartsWith(line, "//")) {
        budgeted_.insert(std::string(*absl::StrSplit(line, ' ').begin()));
      }
    }
    ASSERT_FALSE(budgeted_.empty());
  }

  fs::path root_;
  std::map<std::string, Rule> rules_;
  std::set<std::string> budgeted_;
};

TEST_F(RealTreeTest, TheNeedsFileMatchesTheTree) {
  EXPECT_THAT(Problems(rules_, Slurp("TEST_NEEDS"), budgeted_, root_),
              IsEmpty());
}

TEST_F(RealTreeTest, TheTlaTraceTestsAreGuestTests) {
  for (const char *label :
       {"//dcfs:dir_cache_fs_trace_a_test", "//test/qemu:trace_create_test"}) {
    ASSERT_TRUE(rules_.contains(label)) << label;
    EXPECT_TRUE(guest_graph::IsGuestTest(rules_.at(label))) << label;
  }
}

// Every package that defines tests (tools/test_scope_test makes that the list
// TEST_ROOT_PACKAGES) ends its BUILD.bazel with the manual suite, so a manual
// guest test in any of them is in //tools:manual_test_graph. A genquery cannot
// find them itself: its scope takes labels, not package patterns.
TEST_F(RealTreeTest, EveryTestPackageEndsWithTheManualSuite) {
  std::vector<std::string> packages;
  bool in_list = false;
  for (std::string_view line : absl::StrSplit(Slurp("TEST_ROOTS_BZL"), '\n')) {
    if (line == "TEST_ROOT_PACKAGES = [") {
      in_list = true;
    } else if (line == "]") {
      in_list = false;
    } else if (in_list && absl::ConsumePrefix(&line, "    \"") &&
               absl::ConsumeSuffix(&line, "\",")) {
      packages.emplace_back(line);
    }
  }
  ASSERT_THAT(packages, ::testing::Contains("test/qemu"));
  EXPECT_THAT(ManualSuiteProblems(root_, packages), IsEmpty());
}

// A test tagged manual is in no test_suite a wildcard expands, so the graph of
// every_test leaves it out: it has a graph of its own.
TEST_F(RealTreeTest, TheManualGuestTestsAreInTheGraph) {
  for (const char *label :
       {"//test/qemu:bench_write_test", "//test/qemu:stress_random_test_ext4",
        "//test/qemu:xfstests_slow_1_test_ext4",
        "//test/qemu:memory_selection_test_unit_fixture_test"}) {
    ASSERT_TRUE(rules_.contains(label)) << label;
    EXPECT_TRUE(guest_graph::IsGuestTest(rules_.at(label))) << label;
  }
}

// A trace test has no binary of its own generator, so its own files come from
// its initramfs and its guest script.
TEST_F(RealTreeTest, TheOwnFilesOfTheTlaTraceTestsAreRead) {
  EXPECT_THAT(
      guest_graph::OwnFiles("//dcfs:dir_cache_fs_trace_a_test", rules_, root_),
      ::testing::Contains("//dcfs:dir_cache_fs_test.cc"));
  EXPECT_THAT(
      guest_graph::OwnFiles("//test/qemu:trace_create_test", rules_, root_),
      ::testing::Contains("//test/qemu:guest/create.sh"));
}

// Positive control: the derivation finds what the file is for, so a clean
// run above is not a check that sees nothing.
TEST_F(RealTreeTest, WithNoRowsItFindsTheNeeds) {
  EXPECT_THAT(
      Problems(rules_, "", budgeted_, root_),
      ::testing::IsSupersetOf(
          {::testing::HasSubstr("//test/qemu:kvm_boot_test lacks need kvm"),
           ::testing::HasSubstr("//dcfs:backing_test lacks need held_budgets"),
           ::testing::HasSubstr(
               "//test/qemu:flight_probe_test lacks need kprobes"),
           ::testing::HasSubstr(
               "//test/qemu:cancel_test lacks need module_dm_delay"),
           ::testing::HasSubstr("//test/qemu:cpus_test has 2 CPUs")}));
}

}  // namespace
