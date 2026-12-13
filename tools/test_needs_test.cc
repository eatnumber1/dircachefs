// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
// test/qemu/test_needs.txt says what each guest test needs of the machine it
// runs on (the header of the file lists the needs). A need that the test's
// own sources, its arguments or the budget list show is derived here, so a
// guest test cannot read the accelerator, hold I/O budgets, use BPF kprobes
// or load a kernel module without declaring it; a need that only a reader can
// judge (smp, real_time) is listed by hand with its evidence, and every test
// with two or more CPUs is accounted for by `smp` or `cpus_faster`.
// Reads //tools:test_graph and test/qemu/guest/io_budgets.txt, and the
// tree's sources and BUILD files from the runfiles
// (//tools:guest_test_sources, //tools:all_build_files).
#include <algorithm>
#include <cstdlib>
#include <filesystem>
#include <fstream>
#include <iterator>
#include <map>
#include <optional>
#include <regex>
#include <set>
#include <sstream>
#include <string>
#include <string_view>
#include <vector>

#include "absl/algorithm/container.h"
#include "absl/strings/ascii.h"
#include "absl/strings/match.h"
#include "absl/strings/numbers.h"
#include "absl/strings/str_cat.h"
#include "absl/strings/str_join.h"
#include "absl/strings/str_split.h"
#include "absl/strings/strip.h"
#include "gmock/gmock.h"
#include "gtest/gtest.h"
#include "tools/guest_test_graph.h"
#include "tools/test_needs_rows.h"

namespace {

namespace fs = std::filesystem;
using guest_graph::Rule;
using test_needs::ParseRows;
using test_needs::Row;
using ::testing::ElementsAre;
using ::testing::IsEmpty;
using ::testing::Not;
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
    auto *needs = new std::set<std::string>{"aio",
                                            "cpus_faster",
                                            "fscrypt",
                                            "fuse_io_uring",
                                            "held_budgets",
                                            "io_counters",
                                            "kernel_min_6_18",
                                            "killable_machine",
                                            "kprobes",
                                            "kvm",
                                            "nfs_server",
                                            "quota",
                                            "real_time",
                                            "rseq",
                                            "scsi",
                                            "second_cpu",
                                            "smp",
                                            "stable_timing",
                                            "systemd_image",
                                            "unicode",
                                            "virtio_devices",
                                            "virtio_disk_names"};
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
      "held_budgets",     "io_counters",   "killable_machine",
      "kprobes",          "nfs_server",    "scsi",
      "second_cpu",       "systemd_image", "virtio_devices",
      "virtio_disk_names"};
  return kNeeds->contains(need) || absl::StartsWith(need, "module_");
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

// The test ids of a list file of the xfstests guest (guest/xfstests.sh): the
// first word of each line that is not a comment, in order. A list that cannot
// be read is a problem, not an empty list: a renamed list would drop its
// entries without a word.
std::vector<std::string> ListIds(const fs::path &path, const fs::path &root,
                                 const std::string &label,
                                 std::vector<std::string> *problems) {
  std::vector<std::string> ids;
  std::ifstream in(path);
  if (!in) {
    problems->push_back(absl::StrCat(label, ": cannot read the list ",
                                     path.lexically_relative(root).string()));
    return ids;
  }
  std::string line;
  while (std::getline(in, line)) {
    const std::string_view text = absl::StripAsciiWhitespace(line);
    if (text.empty() || text.front() == '#') continue;
    ids.emplace_back(text.substr(0, text.find_first_of(" \t")));
  }
  return ids;
}

// The test whose shard hot-plugs CPU 1 and is notrun on one vCPU.
constexpr std::string_view kHotPlug = "generic/650";

// The groups of generic/650 in the suite's own script: its _begin_fstest
// line, as mkxfstests_rootfs.py reads it to build the group list.
// `tests` is the suite's tests directory. Nothing if it has none.
std::optional<std::vector<std::string>> GroupsOf(const fs::path &tests) {
  std::ifstream in(tests / kHotPlug);
  std::string line;
  while (std::getline(in, line)) {
    std::string_view text = line;
    if (!absl::ConsumePrefix(&text, "_begin_fstest")) continue;
    if (!text.empty() && text.front() != ' ' && text.front() != '\t') continue;
    std::vector<std::string> groups;
    for (std::string_view group :
         absl::StrSplit(text, absl::ByAnyChar(" \t"), absl::SkipEmpty())) {
      groups.emplace_back(group);
    }
    return groups;
  }
  return std::nullopt;
}

// Why an xfstests guest runs generic/650, or "": the same selection as
// guest/xfstests.sh makes, from the command line, the lists, the groups the
// suite gives the test and the hash of the name (guest/xfstests.shard.awk).
std::string RunsHotPlug(const std::string &label, const Rule &rule,
                        const fs::path &root, const fs::path &xfstests_tests,
                        std::vector<std::string> *problems) {
  if (!absl::c_linear_search(rule.args, "xfstests.sh")) return "";
  std::map<std::string, std::string> words;
  std::string fstype;
  for (size_t i = 0; i < rule.args.size(); ++i) {
    std::string_view arg = rule.args[i];
    if (arg == "--cmdline" && i + 1 < rule.args.size()) {
      std::string_view value = rule.args[++i];
      absl::ConsumePrefix(&value, "'");
      absl::ConsumeSuffix(&value, "'");
      for (std::string_view word : absl::StrSplit(value, ' ')) {
        const size_t eq = word.find('=');
        if (eq != std::string_view::npos) {
          words[std::string(word.substr(0, eq))] =
              std::string(word.substr(eq + 1));
        }
      }
    } else if (absl::ConsumePrefix(&arg, "vdb:")) {
      // xfstests.bzl gives vda and vdb the same file system type.
      fstype = std::string(arg.substr(0, arg.find(':')));
    }
  }
  if (words.contains("xfstests_run")) {
    for (std::string_view id : absl::StrSplit(words["xfstests_run"], ',')) {
      if (id == kHotPlug) return "xfstests_run names generic/650";
    }
    return "";
  }
  int shard = 0;
  int shards = 0;
  if (!absl::SimpleAtoi(words["xfstests_shard"], &shard) ||
      !absl::SimpleAtoi(words["xfstests_shards"], &shards) || shards < 1) {
    return "";
  }
  const fs::path guest = root / "test/qemu/guest";
  std::vector<std::string> slow =
      ListIds(guest / "xfstests.slow", root, label, problems);
  const std::vector<std::string> own_slow =
      ListIds(guest / absl::StrCat("xfstests.", fstype, ".slow"), root, label,
              problems);
  slow.insert(slow.end(), own_slow.begin(), own_slow.end());
  if (words["xfstests_set"] == "slow") {
    const auto at = absl::c_find(slow, kHotPlug);
    if (at != slow.end() && (at - slow.begin()) % shards == shard - 1) {
      return absl::StrCat("generic/650 is in position ", at - slow.begin() + 1,
                          " of the slow list, shard ", shard, " of ", shards);
    }
    return "";
  }
  std::vector<std::string> out =
      ListIds(guest / "xfstests.excluded", root, label, problems);
  const std::vector<std::string> own_out =
      ListIds(guest / absl::StrCat("xfstests.", fstype, ".excluded"), root,
              label, problems);
  out.insert(out.end(), own_out.begin(), own_out.end());
  out.insert(out.end(), slow.begin(), slow.end());
  if (absl::c_linear_search(out, kHotPlug)) return "";
  const std::optional<std::vector<std::string>> groups =
      GroupsOf(xfstests_tests);
  if (!groups.has_value()) {
    problems->push_back(absl::StrCat(
        label,
        ": cannot read the groups of generic/650 (its _begin_fstest "
        "line) under the suite's tests"));
    return "";
  }
  if (!absl::c_linear_search(*groups, "auto")) return "";
  if (test_needs::ShardOf(kHotPlug, shards) != shard) return "";
  return absl::StrCat("generic/650 is in shard ", shard, " of ", shards);
}

// What the sources of a test show it needs: need -> evidence.
std::map<std::string, std::string> Derived(
    const std::string &label, const std::map<std::string, Rule> &rules,
    const std::set<std::string> &budgeted, const fs::path &root,
    const fs::path &xfstests_tests, std::vector<std::string> *problems) {
  const Rule &rule = rules.at(label);
  std::map<std::string, std::string> needs;
  // Every own file is read, here and below; one that is missing is a
  // problem (once), also for a test that forces TCG.
  const std::vector<std::string> own =
      guest_graph::ExistingOwnFiles(label, rules, root, problems);
  if (!rule.env_names.contains(std::string(guest_graph::kForceTcg))) {
    for (const std::string &file : own) {
      const std::vector<std::string> reads = guest_graph::Reads(
          guest_graph::PathOf(file, root), root, guest_graph::Switches());
      if (!reads.empty() && !needs.contains("kvm"))
        needs["kvm"] = reads.front();
    }
  }
  if (budgeted.contains(label)) needs["held_budgets"] = "io_budgets.txt";
  static const auto *const kKprobes = new std::vector<guest_graph::Switch>{
      {"a kprobe", {"kprobe"}}, {"the BPF cost attribution", {"cost_bpf"}}};
  // A disk named by the kernel's name in sysfs (UML calls its disks ubdX, not
  // vdX), or a kernel name taken from a device path; naming /dev/vdb to mount
  // or format it is the runner's to solve and is not one. The counters read
  // for a verdict (a call, not the definition of the helper every script
  // sources): the disk's sectors read, the cost self-check, the cost cgroup's
  // io.stat.
  static const auto *const kDiskNames = new std::vector<guest_graph::Switch>{
      {"a disk's kernel name in sysfs", {"/sys/block/vd"}},
      {"a disk's kernel name in sysfs", {"/sys/class/block/vd"}},
      {"a disk's kernel name in sysfs", {"/sys/fs/", "/vd"}},
      {"a disk's kernel name from its path", {"DiskSectors(", "\"vd"}}};
  // A test that takes a CPU offline or online needs one to exist; it does
  // not need the parallelism.
  static const auto *const kCpuOnline = new std::vector<guest_graph::Switch>{
      // A redirect into the file or tee with it; a read of it is none.
      {"a CPU's online file",
       {"/online"},
       R"((>|tee)[^|;&]*/system/cpu/cpu[^/ ]*/online)"},
      {"a CPU's online file", {"/system/cpu/cpu", "/online", "Write"}},
      // A test that counts the online CPUs or pins a thread to one of them
      // needs the second to exist, not two running at once.
      {"the count of online CPUs", {"_SC_NPROCESSORS_ONLN"}},
      {"a thread pinned to a chosen CPU", {"CPU_SET(cpu,"}}};
  static const auto *const kCounters = new std::vector<guest_graph::Switch>{
      {"the disk's sectors read", {"$(sectors_read"}},
      {"the cost self-check", {"$(cost_selfcheck"}},
      {"the cost cgroup's io.stat", {"CostCgroupReadRequests(", "ASSIGN"}},
      {"the kernel's /proc/diskstats", {"/proc/diskstats"}},
      {"a block device's stat file", {"/sys/block/", "/stat"}}};
  // One pass over each file for all the switches; the name of the switch
  // that matched says which need it shows.
  static const auto *const kSwitches = [&] {
    auto *all = new std::vector<guest_graph::Switch>(*kKprobes);
    all->insert(all->end(), kDiskNames->begin(), kDiskNames->end());
    all->insert(all->end(), kCounters->begin(), kCounters->end());
    all->insert(all->end(), kCpuOnline->begin(), kCpuOnline->end());
    return all;
  }();
  auto need_of = [&](const std::string &read) -> std::string {
    for (const auto *group : {kKprobes, kDiskNames, kCounters, kCpuOnline}) {
      for (const guest_graph::Switch &s : *group) {
        if (absl::EndsWith(read, absl::StrCat(" reads ", s.name))) {
          return group == kKprobes     ? "kprobes"
                 : group == kDiskNames ? "virtio_disk_names"
                 : group == kCounters  ? "io_counters"
                                       : "second_cpu";
        }
      }
    }
    return "";
  };
  for (const std::string &file : own) {
    const fs::path path = guest_graph::PathOf(file, root);
    for (const std::string &read : guest_graph::Reads(path, root, *kSwitches)) {
      needs.emplace(need_of(read), read);
    }
  }
  if (const std::string hot_plug =
          RunsHotPlug(label, rule, root, xfstests_tests, problems);
      !hot_plug.empty()) {
    needs["second_cpu"] = absl::StrCat(hot_plug, ": it hot-plugs CPU 1");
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
                                  const fs::path &root,
                                  const fs::path &xfstests_tests) {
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
        Derived(label, rules, budgeted, root, xfstests_tests, &problems);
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
    // smp covers second_cpu: parallelism needs the CPU.
    const int accounts = (mine.contains("smp") || mine.contains("second_cpu")) +
                         mine.contains("cpus_faster");
    const int any = mine.contains("smp") + mine.contains("cpus_faster") +
                    mine.contains("second_cpu");
    if (guest_graph::Cpus(rule) >= 2 && accounts != 1) {
      problems.push_back(absl::StrCat(label, " has ", guest_graph::Cpus(rule),
                                      " CPUs: declare exactly one of smp, ",
                                      "cpus_faster and second_cpu"));
    }
    if (guest_graph::Cpus(rule) < 2 && any > 0) {
      problems.push_back(absl::StrCat(label, " has fewer than 2 CPUs: no smp, ",
                                      "cpus_faster or second_cpu row"));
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
    return Problems(guest_graph::ReadGraph(xml), text, budgeted, root_,
                    root_ / "xfstests/tests");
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

TEST_F(FixtureTest, AnOwnFileOfATestThatForcesTcgIsStillRequired) {
  Guest guest;
  guest.env = "DCFS_FORCE_TCG";
  EXPECT_THAT(Check({guest}, {}, ""),
              ElementsAre("//t:a_test: its own file //t:a.sh does not exist"));
}

TEST_F(FixtureTest, AnOwnFileThatDoesNotExistIsAProblem) {
  EXPECT_THAT(Check({Guest{}}, {}, ""),
              ElementsAre("//t:a_test: its own file //t:a.sh does not exist"));
}

TEST_F(FixtureTest, ASourcedFileThatDoesNotExistIsAProblem) {
  EXPECT_THAT(Check({Guest{}}, {{"a.sh", ". lib_gone.sh\n"}}, ""),
              ElementsAre("//t:a_test: //t:a.sh sources lib_gone.sh, which "
                          "is no file of the tree"));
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

// A test that names a disk by the kernel's name in sysfs, or takes the name
// from a device path, breaks where the kernel names disks otherwise (UML:
// ubdX). Naming /dev/vdb to mount or format it does not.
TEST_F(FixtureTest, ANameOfADiskInSysfsNeedsVirtioDiskNames) {
  for (const char *line : {"cat /sys/block/vdb/queue/write_cache",
                           "echo 1 > /sys/fs/ext4/vdc/trigger_fs_error",
                           "ls /sys/class/block/vdb"}) {
    SCOPED_TRACE(line);
    EXPECT_THAT(Check({Guest{}}, {{"a.sh", absl::StrCat(line, "\n")}}, ""),
                ElementsAre(::testing::HasSubstr(
                    "//t:a_test lacks need virtio_disk_names: t/a.sh:1")));
  }
}

// block_sysfs finds the device by the major and minor of its /dev node, so
// naming /dev/vdb to it is naming the node; and a name stripped from a
// variable (a loop device from losetup) is no kernel name of a disk by itself.
TEST_F(FixtureTest, NamingADiskToMountItOrInAComment) {
  for (const char *line :
       {"mount /dev/vdb /mnt", "mkfs.ext4 /dev/vdc",
        "# cat /sys/block/vdb/queue/write_cache", "block_sysfs \"$dev\"",
        "block_sysfs vdb", "n=${dev#/dev/}; cat /sys/block/$n/dev"}) {
    SCOPED_TRACE(line);
    EXPECT_THAT(Check({Guest{}}, {{"a.sh", absl::StrCat(line, "\n")}}, ""),
                IsEmpty());
  }
}

TEST_F(FixtureTest, ACxxTestNamingADiskInSysfsNeedsVirtioDiskNames) {
  Guest guest;
  guest.trace = true;
  guest.trace_source = "a.cc";
  EXPECT_THAT(
      Check({guest},
            {{"a.cc", "auto s = ReadFile(\"/sys/block/vdc/queue/x\");\n"}}, ""),
      ElementsAre(::testing::HasSubstr("lacks need virtio_disk_names")));
  EXPECT_THAT(Check({guest}, {{"a.cc", "// \"/sys/block/vdc/queue/x\"\n"}}, ""),
              IsEmpty());
}

TEST_F(FixtureTest, ReadingTheIoCountersForAVerdictNeedsIoCounters) {
  for (const char *line : {"before=$(sectors_read vdb)",
                           "if out=$(cost_selfcheck /src \"$dev\"); then"}) {
    SCOPED_TRACE(line);
    EXPECT_THAT(Check({Guest{}}, {{"a.sh", absl::StrCat(line, "\n")}}, ""),
                ElementsAre(::testing::HasSubstr(
                    "//t:a_test lacks need io_counters: t/a.sh:1")));
  }
  for (const char *line :
       {"sectors_read() {", "# before=$(sectors_read vdb)"}) {
    SCOPED_TRACE(line);
    EXPECT_THAT(Check({Guest{}}, {{"a.sh", absl::StrCat(line, "\n")}}, ""),
                IsEmpty());
  }
}

// The kernel's own table of device counters, read by the test's script.
TEST_F(FixtureTest, ReadingProcDiskstatsNeedsIoCounters) {
  EXPECT_THAT(
      Check({Guest{}},
            {{"a.sh", "while read -r a b; do :; done </proc/diskstats\n"}}, ""),
      ElementsAre(
          ::testing::HasSubstr("//t:a_test lacks need io_counters: t/a.sh:1")));
  EXPECT_THAT(Check({Guest{}}, {{"a.sh", "# reads /proc/diskstats\n"}}, ""),
              IsEmpty());
}

// A script that a test's script sources is the test's own.
TEST_F(FixtureTest, ASourcedScriptReadingProcDiskstatsNeedsIoCounters) {
  EXPECT_THAT(Check({Guest{}},
                    {{"a.sh", ". \"$(dirname \"$0\")/idle.sh\"\n"},
                     {"idle.sh", "cat /proc/diskstats\n"}},
                    ""),
              ElementsAre(::testing::HasSubstr(
                  "//t:a_test lacks need io_counters: t/idle.sh:1")));
}

TEST_F(FixtureTest, TheCgroupReadCounterInACxxTestNeedsIoCounters) {
  Guest guest;
  guest.trace = true;
  guest.trace_source = "a.cc";
  EXPECT_THAT(
      Check({guest},
            {{"a.cc",
              "ASSERT_OK_AND_ASSIGN(auto r, CostCgroupReadRequests(d));\n"}},
            ""),
      ElementsAre(::testing::HasSubstr("lacks need io_counters")));
  EXPECT_THAT(Check({guest},
                    {{"a.cc",
                      "absl::StatusOr<uint64_t> "
                      "CostCgroupReadRequests(std::string_view d);\n"}},
                    ""),
              IsEmpty());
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
        "systemd_image", "virtio_devices", "module_xfs", "virtio_disk_names",
        "io_counters", "second_cpu"}) {
    SCOPED_TRACE(need);
    Guest guest;
    if (need == "second_cpu") guest.cpus = 2;  // or the CPUs are the problem
    EXPECT_THAT(
        Check({guest}, kQuiet, absl::StrCat("//t:a_test | ", need, " | x\n")),
        ElementsAre(absl::StrCat("line 1: //t:a_test declares ", need,
                                 " that nothing in it shows")));
  }
}

// A test made in a list comprehension has a binary whose generator is named
// for the binary (rename_diff_test_bin), not for the test: it is still the
// test's own, by its name.
TEST_F(FixtureTest, ABinaryNamedForTheTestIsItsOwnWhateverItsGenerator) {
  const std::string binary =
      "<rule class=\"cc_binary\" location=\"t:1:1\" name=\"//t:a_test_bin\">\n"
      "<string name=\"generator_name\" value=\"a_test_bin\"/>\n"
      "<string name=\"generator_location\" value=\"t:1:1\"/>\n"
      "<list name=\"srcs\">\n<label value=\"//t:a.cc\"/>\n</list>\n</rule>\n";
  EXPECT_THAT(
      Check({Guest{}},
            {{"a.sh", "echo hi\n"},
             {"a.cc", "bool k = access(\"/dev/kvm\", 0);\n"}},
            "", {}, binary),
      ElementsAre("//t:a_test lacks need kvm: t/a.cc:1 reads /dev/kvm"));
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
              ElementsAre("//t:a_test has 2 CPUs: declare exactly one of smp, "
                          "cpus_faster and second_cpu"));
  EXPECT_THAT(Check({guest}, kQuiet, "//t:a_test | smp | two readers\n"),
              IsEmpty());
  EXPECT_THAT(
      Check({guest}, kQuiet, "//t:a_test | cpus_faster | one process\n"),
      IsEmpty());
  EXPECT_THAT(Check({guest}, kQuiet,
                    "//t:a_test | cpus_faster | x\n"
                    "//t:a_test | smp | y\n"),
              ElementsAre("//t:a_test has 2 CPUs: declare exactly one of smp, "
                          "cpus_faster and second_cpu"));
}

// A second CPU that must exist, with no parallelism wanted of it: a third
// way for a test to keep two CPUs.
TEST_F(FixtureTest, ASecondCpuAccountsForTwoCpus) {
  Guest guest;
  guest.cpus = 2;
  guest.flags = {"--cmdline", "'xfstests_shard=18 xfstests_shards=20'",
                 "vdb:ext4:1G"};
  guest.script = "xfstests.sh";
  const std::map<std::string, std::string> files = {
      {"xfstests.sh", "echo hi\n"},
      {"test/qemu/guest/xfstests.excluded", ""},
      {"test/qemu/guest/xfstests.ext4.excluded", ""},
      {"test/qemu/guest/xfstests.slow", ""},
      {"test/qemu/guest/xfstests.ext4.slow", ""},
      {"xfstests/tests/generic/650", "_begin_fstest auto rw\n"}};
  EXPECT_THAT(Check({guest}, files, "//t:a_test | second_cpu | x\n"),
              IsEmpty());
  // smp covers it: a test that needs the parallelism needs the CPU.
  EXPECT_THAT(Check({guest}, files,
                    "//t:a_test | second_cpu | x\n//t:a_test | smp | y\n"),
              IsEmpty());
  EXPECT_THAT(
      Check({guest}, files,
            "//t:a_test | cpus_faster | y\n//t:a_test | second_cpu | x\n"),
      ElementsAre("//t:a_test has 2 CPUs: declare exactly one of smp, "
                  "cpus_faster and second_cpu"));
  EXPECT_THAT(
      Check({guest}, files,
            "//t:a_test | cpus_faster | y\n//t:a_test | smp | x\n"),
      ::testing::Contains("//t:a_test has 2 CPUs: declare exactly one of smp, "
                          "cpus_faster and second_cpu"));
  Guest one;
  one.flags = guest.flags;
  one.script = "xfstests.sh";
  EXPECT_THAT(Check({one}, files, "//t:a_test | second_cpu | x\n"),
              ElementsAre(::testing::HasSubstr("fewer than 2 CPUs")));
}

// The xfstests shards that run generic/650, which hot-plugs CPU 1, derive
// second_cpu from the lists and the hash of the name, as the guest selects.
class SecondCpuTest : public FixtureTest {
 protected:
  // The problems of an xfstests guest with this command line and fs. The
  // lists the guest reads exist (empty) unless `lists` names them, and the
  // suite has generic/650 in "auto" unless `group` says otherwise ("" has no
  // such file).
  std::vector<std::string> Run(
      const std::string &cmdline, const std::string &fs = "ext4",
      const std::map<std::string, std::string> &lists = {},
      const std::string &rows = "//t:a_test | cpus_faster | x\n",
      bool default_lists = true,
      const std::string &group = "_begin_fstest auto rw stress soak\n") {
    Guest guest;
    guest.cpus = 2;
    guest.script = "xfstests.sh";
    guest.flags = {"--cmdline", absl::StrCat("'", cmdline, "'"),
                   absl::StrCat("vdb:", fs, ":1G")};
    std::map<std::string, std::string> files = {{"xfstests.sh", "echo hi\n"}};
    if (default_lists) {
      for (const char *name : {"xfstests.excluded", "xfstests.slow"}) {
        files[absl::StrCat("test/qemu/guest/", name)] = "";
      }
      for (const char *kind : {"excluded", "slow"}) {
        files[absl::StrCat("test/qemu/guest/xfstests.", fs, ".", kind)] = "";
      }
    }
    for (const auto &[name, text] : lists) {
      files[absl::StrCat("test/qemu/guest/", name)] = text;
    }
    if (!group.empty()) files["xfstests/tests/generic/650"] = group;
    return Check({guest}, files, rows);
  }

  // Whether the guest has the need: the row second_cpu is missing, or the
  // cpus_faster row stands for a second CPU the test needs.
  bool Needs(const std::vector<std::string> &problems) {
    return absl::c_any_of(problems, [](const std::string &p) {
      return absl::StrContains(p, "lacks need second_cpu");
    });
  }
};

TEST_F(SecondCpuTest, TheShardOfGeneric650NeedsASecondCpu) {
  EXPECT_TRUE(Needs(Run("xfstests_shard=18 xfstests_shards=20")));
  EXPECT_THAT(Run("xfstests_shard=18 xfstests_shards=20"),
              ::testing::Contains(
                  ::testing::HasSubstr("generic/650 is in shard 18 of 20")));
  for (int shard : {1, 17, 19, 20}) {
    EXPECT_FALSE(Needs(
        Run(absl::StrCat("xfstests_shard=", shard, " xfstests_shards=20"))))
        << shard;
  }
}

// Changing the shard count moves the shard of generic/650.
TEST_F(SecondCpuTest, AnotherShardCountMovesTheRow) {
  const int shard = test_needs::ShardOf("generic/650", 7);
  EXPECT_TRUE(
      Needs(Run(absl::StrCat("xfstests_shard=", shard, " xfstests_shards=7"))));
  EXPECT_FALSE(Needs(Run(
      absl::StrCat("xfstests_shard=", shard % 7 + 1, " xfstests_shards=7"))));
}

TEST_F(SecondCpuTest, TheNativeShardRunsTheSameTests) {
  EXPECT_TRUE(
      Needs(Run("xfstests_native=1 xfstests_shard=18 xfstests_shards=20")));
}

// A test the lists leave out of the normal set is not in a shard of it. (The
// lists are files of the fixture's tree, so each case is a test of its own.)
const char kShard18[] = "xfstests_shard=18 xfstests_shards=20";

TEST_F(SecondCpuTest, AnExcludedTestIsNotSelected) {
  EXPECT_FALSE(Needs(
      Run(kShard18, "ext4", {{"xfstests.excluded", "generic/650 no cpu\n"}})));
}

TEST_F(SecondCpuTest, AnExcludedTestOfThisFileSystemIsNotSelected) {
  EXPECT_FALSE(Needs(Run(
      kShard18, "ext4", {{"xfstests.ext4.excluded", "# c\ngeneric/650 x\n"}})));
}

TEST_F(SecondCpuTest, ASlowTestIsNotInTheNormalSet) {
  EXPECT_FALSE(Needs(
      Run(kShard18, "ext4", {{"xfstests.ext4.slow", "generic/650 slow\n"}})));
}

TEST_F(SecondCpuTest, AnotherFileSystemsListDoesNotApply) {
  EXPECT_TRUE(Needs(
      Run(kShard18, "xfs", {{"xfstests.ext4.excluded", "generic/650 x\n"}})));
}

// The slow set keeps the file order: the lines at n, n + k, n + 2k, ...
TEST_F(SecondCpuTest, TheSlowSetSelectsByPosition) {
  const std::map<std::string, std::string> lists = {
      {"xfstests.slow", "generic/001 a\ngeneric/650 b\ngeneric/003 c\n"},
      {"xfstests.ext4.slow", "generic/004 d\n"}};
  EXPECT_TRUE(Needs(Run("xfstests_set=slow xfstests_shard=2 xfstests_shards=2",
                        "ext4", lists)));
  EXPECT_FALSE(Needs(Run("xfstests_set=slow xfstests_shard=1 xfstests_shards=2",
                         "ext4", lists)));
  // Without it in the slow list, the slow set has no generic/650.
  EXPECT_FALSE(Needs(Run("xfstests_set=slow xfstests_shard=2 xfstests_shards=2",
                         "ext4", {{"xfstests.slow", "generic/001 a\n"}})));
}

// generic/650 is selected only while the suite puts it in "auto": a later
// xfstests that drops it makes the rows fail, not stay.
TEST_F(SecondCpuTest, ATestOutOfAutoIsNotSelected) {
  EXPECT_FALSE(Needs(Run(kShard18, "ext4", {}, "//t:a_test | cpus_faster | x\n",
                         true, "_begin_fstest rw stress soak\n")));
  EXPECT_TRUE(Needs(Run(kShard18, "ext4", {}, "//t:a_test | cpus_faster | x\n",
                        true, "# a comment\n_begin_fstest quick auto\n")));
}

TEST_F(SecondCpuTest, AMissingGroupLineOrFileIsAProblem) {
  EXPECT_THAT(
      Run(kShard18, "ext4", {}, "//t:a_test | cpus_faster | x\n", true, ""),
      ::testing::Contains(
          ::testing::HasSubstr("cannot read the groups of generic/650")));
  EXPECT_THAT(Run(kShard18, "ext4", {}, "//t:a_test | cpus_faster | x\n", true,
                  "echo no begin line\n"),
              ::testing::Contains(::testing::HasSubstr(
                  "cannot read the groups of generic/650")));
}

// A list the selection reads and the tree does not have is a renamed list
// whose entries were dropped without a word.
TEST_F(SecondCpuTest, AMissingListIsAProblem) {
  EXPECT_THAT(
      Run(kShard18, "ext4", {}, "//t:a_test | cpus_faster | x\n", false),
      ::testing::Contains(::testing::HasSubstr(
          "cannot read the list test/qemu/guest/xfstests.excluded")));
}

TEST_F(SecondCpuTest, ARunNamedOnTheCommandLine) {
  EXPECT_TRUE(Needs(Run("xfstests_run=generic/001,generic/650")));
  EXPECT_FALSE(Needs(Run("xfstests_run=generic/001,generic/002")));
}

TEST_F(SecondCpuTest, ADeclaredRowSatisfiesTheDerivation) {
  EXPECT_THAT(Run("xfstests_shard=18 xfstests_shards=20", "ext4", {},
                  "//t:a_test | second_cpu | generic/650 hot-plugs CPU 1\n"),
              IsEmpty());
}

TEST_F(FixtureTest, WritingACpusOnlineFileNeedsASecondCpu) {
  Guest guest;
  guest.cpus = 2;
  for (const char *line :
       {"echo 1 > /sys/devices/system/cpu/cpu1/online",
        "echo 0 >/sys/devices/system/cpu/cpu$n/online",
        "echo 1 | tee /sys/devices/system/cpu/cpu1/online",
        "echo 1 | tee -a /sys/devices/system/cpu/cpu1/online "
        ">/dev/null"}) {
    SCOPED_TRACE(line);
    EXPECT_THAT(Check({guest}, {{"a.sh", absl::StrCat(line, "\n")}},
                      "//t:a_test | cpus_faster | x\n"),
                ::testing::Contains(::testing::HasSubstr(
                    "//t:a_test lacks need second_cpu: t/a.sh:1")));
  }
  for (const char *line : {"cat /sys/devices/system/cpu/cpu1/online",
                           "# echo 1 > /sys/devices/system/cpu/cpu1/online"}) {
    SCOPED_TRACE(line);
    EXPECT_THAT(Check({guest}, {{"a.sh", absl::StrCat(line, "\n")}},
                      "//t:a_test | cpus_faster | x\n"),
                IsEmpty());
  }
}

TEST_F(FixtureTest, ATestWithOneCpuDoesNotDeclareSmp) {
  EXPECT_THAT(Check({Guest{}}, kQuiet, "//t:a_test | smp | x\n"),
              ElementsAre("//t:a_test has fewer than 2 CPUs: no smp, "
                          "cpus_faster or second_cpu row"));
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

// One line for each way the table of kernel options (need_kernel_config.txt)
// disagrees with the needs: `needs` is the vocabulary, and `baseline` has a
// row too.
std::vector<std::string> KernelConfigProblems(
    const std::string &table, const std::set<std::string> &needs) {
  std::vector<std::string> problems;
  std::set<std::string> known = needs;
  known.insert("baseline");
  std::set<std::string> seen;
  std::string previous;
  // The options of the baseline row, by name: every kernel has them, so no
  // other row lists one.
  std::set<std::string> baseline;
  for (std::string_view line : absl::StrSplit(table, '\n')) {
    if (!absl::ConsumePrefix(&line, "baseline | ")) continue;
    for (std::string_view option :
         absl::StrSplit(*absl::StrSplit(line, " | ").begin(), ' ')) {
      baseline.insert(std::string(option.substr(0, option.find('='))));
    }
  }
  int number = 0;
  for (std::string_view line : absl::StrSplit(table, '\n')) {
    ++number;
    if (line.empty() || line.front() == '#') continue;
    const std::vector<std::string> fields = absl::StrSplit(line, " | ");
    if (fields.size() != 3 || fields[0].empty() || fields[1].empty() ||
        fields[2].empty()) {
      problems.push_back(absl::StrCat(
          "line ", number, ": not `need | options | source`: ", line));
      continue;
    }
    const std::string &need = fields[0];
    if (!previous.empty() && line < previous) {
      problems.push_back(absl::StrCat("line ", number, ": ", need,
                                      " is out of order: sort the rows"));
    }
    previous = std::string(line);
    if (!known.contains(need)) {
      problems.push_back(
          absl::StrCat("line ", number, ": ", need, " is not a need"));
    }
    if (!seen.insert(need).second) {
      problems.push_back(
          absl::StrCat("line ", number, ": ", need, " has two rows"));
    }
    constexpr std::string_view kNone = "not a kernel option: ";
    std::string_view options = fields[1];
    if (absl::ConsumePrefix(&options, kNone)) {
      if (absl::StripAsciiWhitespace(options).empty()) {
        problems.push_back(absl::StrCat("line ", number, ": ", need,
                                        ": no reason after `not a kernel "
                                        "option:`"));
      }
      continue;
    }
    static const std::regex *const kOption =
        new std::regex("CONFIG_[A-Z0-9_]+=[ym]");
    bool ok = true;
    const std::vector<std::string> parts = absl::StrSplit(fields[1], ' ');
    for (const std::string &option : parts) {
      ok = ok && std::regex_match(option, *kOption);
    }
    std::set<std::string> names;
    std::string last;
    for (const std::string &option : parts) {
      if (!ok) break;
      const std::string name = option.substr(0, option.find('='));
      if (!last.empty() && option < last) {
        problems.push_back(absl::StrCat("line ", number, ": ", need, ": ",
                                        option,
                                        " is out of order: sort the "
                                        "options"));
      }
      last = option;
      if (!names.insert(name).second) {
        problems.push_back(absl::StrCat("line ", number, ": ", need, " lists ",
                                        name, " twice"));
      }
      if (need != "baseline" && baseline.contains(name)) {
        problems.push_back(absl::StrCat("line ", number, ": ", need, " lists ",
                                        name, ", which baseline has"));
      }
    }
    if (!ok) {
      problems.push_back(
          absl::StrCat("line ", number, ": ", need,
                       ": options are CONFIG_[A-Z0-9_]+=y or =m separated by "
                       "single spaces: ",
                       fields[1]));
    }
  }
  for (const std::string &need : known) {
    if (!seen.contains(need)) {
      problems.push_back(absl::StrCat(need, " has no row"));
    }
  }
  return problems;
}

std::string Guests(const std::vector<Guest> &guests) {
  std::string xml;
  for (const Guest &guest : guests) absl::StrAppend(&xml, Xml(guest));
  return xml;
}

// A guest with no row, one with only a cpus_faster row, one with a need and
// one with smp: the first two fit as they are.
TEST(FitTest, TestsWithNoRowOrOnlyCpusFasterFit) {
  const auto rules = guest_graph::ReadGraph(
      Guests({Guest{.name = "none"}, Guest{.name = "faster", .cpus = 2},
              Guest{.name = "xfs", .bundle = "ext4_fuse_virtio_blk_xfs"},
              Guest{.name = "parallel", .cpus = 2}}));
  std::vector<std::string> problems;
  const auto rows = ParseRows(
      "//t:faster | cpus_faster | measured\n"
      "//t:parallel | smp | races\n"
      "//t:xfs | module_xfs | the bundle has xfs\n",
      &problems);
  ASSERT_THAT(problems, IsEmpty());
  EXPECT_THAT(test_needs::FitsAsItIs(rules, rows),
              ::testing::ElementsAre("//t:faster", "//t:none"));
  EXPECT_THAT(test_needs::WithNeeds(rules, rows),
              ::testing::ElementsAre("//t:parallel", "//t:xfs"));
}

// A test with cpus_faster and a need has a need.
TEST(FitTest, ACpusFasterTestWithAnotherRowHasNeeds) {
  const auto rules =
      guest_graph::ReadGraph(Guests({Guest{.name = "both", .cpus = 2}}));
  std::vector<std::string> problems;
  const auto rows = ParseRows(
      "//t:both | cpus_faster | measured\n//t:both | kvm | reads /dev/kvm\n",
      &problems);
  EXPECT_THAT(test_needs::FitsAsItIs(rules, rows), IsEmpty());
  EXPECT_THAT(test_needs::WithNeeds(rules, rows),
              ::testing::ElementsAre("//t:both"));
}

// A rule that is not a guest test is in neither set.
TEST(FitTest, ARuleThatIsNotAGuestTestIsInNeitherSet) {
  const auto rules = guest_graph::ReadGraph(
      "<rule class=\"cc_test\" location=\"t:1:1\" name=\"//t:unit\">"
      "</rule>\n");
  EXPECT_THAT(test_needs::FitsAsItIs(rules, {}), IsEmpty());
  EXPECT_THAT(test_needs::WithNeeds(rules, {}), IsEmpty());
}

const std::set<std::string> kSmallNeeds = {"kvm", "module_xfs"};

const char kSmallTable[] =
    "baseline | CONFIG_EXT4_FS=y | fs/ext4/Kconfig:EXT4_FS\n"
    "kvm | not a kernel option: the host's accelerator | header\n"
    "module_xfs | CONFIG_BLOCK=y CONFIG_XFS_FS=m | fs/xfs/Kconfig:XFS_FS\n";

TEST(KernelConfigTest, ACompleteTablePasses) {
  EXPECT_THAT(KernelConfigProblems(kSmallTable, kSmallNeeds), IsEmpty());
}

TEST(KernelConfigTest, ANeedWithNoRowFails) {
  EXPECT_THAT(KernelConfigProblems(kSmallTable, {"kvm", "module_xfs", "smp"}),
              ElementsAre(::testing::HasSubstr("smp has no row")));
}

TEST(KernelConfigTest, TheBaselineNeedsARow) {
  EXPECT_THAT(KernelConfigProblems("kvm | not a kernel option: host | h\n"
                                   "module_xfs | CONFIG_XFS_FS=y | s\n",
                                   kSmallNeeds),
              ElementsAre(::testing::HasSubstr("baseline has no row")));
}

TEST(KernelConfigTest, ARowForAnUnknownNeedFails) {
  EXPECT_THAT(
      KernelConfigProblems(absl::StrCat(kSmallTable, "zzz | CONFIG_A=y | s\n"),
                           kSmallNeeds),
      ElementsAre(::testing::HasSubstr("zzz is not a need")));
}

TEST(KernelConfigTest, ADuplicateNeedFails) {
  EXPECT_THAT(
      KernelConfigProblems(
          absl::StrCat(kSmallTable, "module_xfs | CONFIG_XFS_FS=y | t\n"),
          kSmallNeeds),
      ::testing::Contains(::testing::HasSubstr("module_xfs has two rows")));
}

TEST(KernelConfigTest, RowsOutOfOrderFail) {
  EXPECT_THAT(KernelConfigProblems("baseline | CONFIG_EXT4_FS=y | s\n"
                                   "module_xfs | CONFIG_XFS_FS=y | s\n"
                                   "kvm | not a kernel option: host | h\n",
                                   kSmallNeeds),
              ElementsAre(::testing::HasSubstr("kvm is out of order")));
}

TEST(KernelConfigTest, AMalformedOptionFails) {
  for (const char *options :
       {"CONFIG_foo=y", "CONFIG_X=n", "CONFIG_X", "CONFIG_X=yes", "X=y",
        "CONFIG_X=y  CONFIG_Y=y", "CONFIG_X=y,CONFIG_Y=y", ""}) {
    EXPECT_THAT(KernelConfigProblems(
                    absl::StrCat(
                        "baseline | ", options, " | s\nkvm | not a kernel ",
                        "option: host | h\nmodule_xfs | CONFIG_XFS_FS=y | s\n"),
                    kSmallNeeds),
                ::testing::Contains(::testing::HasSubstr("line 1")))
        << options;
  }
}

TEST(KernelConfigTest, ANotAKernelOptionRowNeedsAReason) {
  for (const char *options : {"not a kernel option", "not a kernel option:",
                              "not a kernel option: "}) {
    EXPECT_THAT(
        KernelConfigProblems(
            absl::StrCat("baseline | CONFIG_EXT4_FS=y | s\nkvm | ", options,
                         " | h\nmodule_xfs | CONFIG_XFS_FS=y | s\n"),
            kSmallNeeds),
        ElementsAre(::testing::HasSubstr("kvm")))
        << options;
  }
}

TEST(KernelConfigTest, ARowWithoutASourceOrWithAnExtraFieldFails) {
  EXPECT_THAT(KernelConfigProblems(
                  absl::StrCat(kSmallTable, "x | CONFIG_A=y\n"), kSmallNeeds),
              Not(IsEmpty()));
  EXPECT_THAT(KernelConfigProblems("baseline | CONFIG_A=y | s | extra\n", {}),
              Not(IsEmpty()));
}

// The header promises options sorted, with none repeated, and a row that
// lists an option the baseline has.
TEST(KernelConfigTest, OptionsOutOfOrderOrRepeatedFail) {
  for (const char *options :
       {"CONFIG_XFS_FS=y CONFIG_BLOCK=y", "CONFIG_BLOCK=y CONFIG_BLOCK=y",
        "CONFIG_BLOCK=m CONFIG_BLOCK=y"}) {
    EXPECT_THAT(
        KernelConfigProblems(
            absl::StrCat("baseline | CONFIG_EXT4_FS=y | s\nkvm | not a ",
                         "kernel option: host | h\nmodule_xfs | ", options,
                         " | s\n"),
            kSmallNeeds),
        ElementsAre(::testing::HasSubstr("module_xfs")))
        << options;
  }
}

TEST(KernelConfigTest, ARowRepeatingABaselineOptionFails) {
  EXPECT_THAT(
      KernelConfigProblems(
          "baseline | CONFIG_BLOCK=y CONFIG_EXT4_FS=y | s\nkvm | not a kernel "
          "option: host | h\nmodule_xfs | CONFIG_BLOCK=y CONFIG_XFS_FS=y | "
          "s\n",
          kSmallNeeds),
      ElementsAre(::testing::HasSubstr("CONFIG_BLOCK")));
  // =m of an option the baseline has as =y is the same option.
  EXPECT_THAT(
      KernelConfigProblems(
          "baseline | CONFIG_BLOCK=y | s\nkvm | not a kernel option: host | "
          "h\nmodule_xfs | CONFIG_BLOCK=m CONFIG_XFS_FS=y | s\n",
          kSmallNeeds),
      ElementsAre(::testing::HasSubstr("CONFIG_BLOCK")));
}

// A test that needs a second CPU does not fit anywhere: unlike cpus_faster,
// which is no need, second_cpu is one.
TEST(FitTest, ATestThatNeedsASecondCpuDoesNotFit) {
  const auto rules =
      guest_graph::ReadGraph(Guests({Guest{.name = "second", .cpus = 2},
                                     Guest{.name = "faster", .cpus = 2}}));
  std::vector<std::string> problems;
  const auto rows = ParseRows(
      "//t:faster | cpus_faster | x\n"
      "//t:second | second_cpu | y\n",
      &problems);
  EXPECT_THAT(test_needs::FitsAsItIs(rules, rows),
              ::testing::ElementsAre("//t:faster"));
  EXPECT_THAT(test_needs::WithNeeds(rules, rows),
              ::testing::ElementsAre("//t:second"));
}

// The hash the derivation uses is the guest's: the awk that shards the lists
// puts each of these names in the shard the C++ says.
TEST(ShardTest, TheShardOfAnIdIsTheGuestsAwk) {
  const char *awk = std::getenv("XFSTESTS_SHARD_AWK");
  const char *gawk = std::getenv("XFSTESTS_GAWK");
  ASSERT_NE(awk, nullptr);
  ASSERT_NE(gawk, nullptr);
  const fs::path dir = fs::path(std::getenv("TEST_TMPDIR")) / "shard";
  fs::create_directories(dir);
  for (const std::string id :
       {"generic/650", "generic/001", "generic/476", "generic/999", "xfs/123",
        "btrfs/007", "generic/1"}) {
    for (int k : {1, 7, 20, 21}) {
      const int n = test_needs::ShardOf(id, k);
      ASSERT_GE(n, 1);
      ASSERT_LE(n, k);
      std::ofstream(dir / "ids") << id << "\n";
      const std::string command =
          absl::StrCat(gawk, " -v n=", n, " -v k=", k, " -v by= -f ", awk, " <",
                       (dir / "ids").string(), " >", (dir / "out").string());
      ASSERT_EQ(std::system(command.c_str()), 0) << command;
      std::ifstream in(dir / "out");
      std::string out((std::istreambuf_iterator<char>(in)),
                      std::istreambuf_iterator<char>());
      EXPECT_EQ(out, id + "\n") << id << " k=" << k;
    }
  }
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

// The suite's tests directory of the real tree: the one that holds
// generic/650, among the scripts the target gives the test.
fs::path XfstestsTests() {
  const char *scripts = std::getenv("XFSTESTS_SCRIPTS");
  if (scripts == nullptr) return {};
  for (std::string_view path : absl::StrSplit(scripts, ' ')) {
    if (absl::EndsWith(path, "/tests/generic/650")) {
      return fs::path(path).parent_path().parent_path();
    }
  }
  return {};
}

class RealTreeTest : public ::testing::Test {
 protected:
  void SetUp() override {
    // The root of the runfiles, where Bazel declared the tree's files; not
    // canonical, which would leave them for the real checkout.
    const char *anchor = std::getenv("TREE_ANCHOR");
    ASSERT_NE(anchor, nullptr);
    root_ = fs::absolute(anchor).parent_path();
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
  EXPECT_THAT(
      Problems(rules_, Slurp("TEST_NEEDS"), budgeted_, root_, XfstestsTests()),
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

// Every need of the file has a row of the table, which `baseline` joins.
TEST_F(RealTreeTest, TheKernelConfigTableCoversTheNeeds) {
  std::vector<std::string> problems;
  std::set<std::string> used;
  for (const Row &row : ParseRows(Slurp("TEST_NEEDS"), &problems)) {
    used.insert(row.need);
  }
  ASSERT_THAT(problems, IsEmpty());
  const std::string table = Slurp("NEED_KERNEL_CONFIG");
  EXPECT_THAT(KernelConfigProblems(table, Vocabulary()), IsEmpty());
  EXPECT_THAT(
      KernelConfigProblems(table, used),
      ::testing::Not(::testing::Contains(::testing::HasSubstr("has no row"))));
  EXPECT_THAT(Vocabulary(), ::testing::IsSupersetOf(used));
}

// //tools:guest_tests_without_needs.txt, as the genrule made it, against the
// graphs and the needs file read here by other means: a guest test is in it
// exactly when it has no row of a need.
TEST_F(RealTreeTest, TheGeneratedFitFileHoldsTheGuestTestsWithNoNeeds) {
  std::vector<std::string> problems;
  std::set<std::string> needy;
  for (const Row &row : ParseRows(Slurp("TEST_NEEDS"), &problems)) {
    if (row.need != "cpus_faster") needy.insert(row.label);
  }
  ASSERT_THAT(problems, IsEmpty());
  const std::vector<std::string> lines =
      absl::StrSplit(absl::StripSuffix(Slurp("FIT_FILE"), "\n"), '\n');
  ASSERT_THAT(lines, ::testing::Not(::testing::Contains("")));
  EXPECT_TRUE(absl::c_is_sorted(lines));
  EXPECT_TRUE(absl::c_adjacent_find(lines) == lines.end())
      << "a label is listed twice";
  const std::set<std::string> fit(lines.begin(), lines.end());
  for (const std::string &label : fit) {
    ASSERT_TRUE(rules_.contains(label)) << label << " is not in the graphs";
    EXPECT_TRUE(guest_graph::IsGuestTest(rules_.at(label))) << label;
    EXPECT_FALSE(needy.contains(label)) << label << " has a need";
  }
  for (const auto &[label, rule] : rules_) {
    if (guest_graph::IsGuestTest(rule) && !needy.contains(label)) {
      EXPECT_TRUE(fit.contains(label)) << label << " has no need: not listed";
    }
  }
  EXPECT_THAT(fit, ::testing::Contains("//dcfs:fd_test"));
  EXPECT_THAT(fit,
              ::testing::Not(::testing::Contains("//test/qemu:boot_test")));
}

// The tool that writes the file refuses an input that is missing or empty,
// instead of writing an empty list that looks like a result.
TEST_F(RealTreeTest, TheFitToolRefusesAMissingOrEmptyInput) {
  const char *tool = std::getenv("TEST_NEEDS_FIT");
  ASSERT_NE(tool, nullptr);
  const fs::path dir = fs::path(std::getenv("TEST_TMPDIR")) / "fit_tool";
  fs::create_directories(dir);
  // Small inputs: the tool reads and parses each one on every run.
  const std::vector<std::string> inputs = {Guests({Guest{.name = "a"}}),
                                           Guests({Guest{.name = "b"}}),
                                           "# no rows\n"};
  auto run = [&](const std::vector<std::string> &contents, int missing) -> int {
    std::string command = std::string(tool);
    for (int i = 0; i < 3; ++i) {
      const fs::path file = dir / absl::StrCat("in", i);
      fs::remove(file);
      if (i != missing) std::ofstream(file) << contents[i];
      absl::StrAppend(&command, " ", file.string());
    }
    absl::StrAppend(&command, " ", (dir / "out").string(), " 2>/dev/null");
    return std::system(command.c_str());
  };
  EXPECT_EQ(run(inputs, -1), 0);
  for (int i = 0; i < 3; ++i) {
    std::vector<std::string> empty = inputs;
    empty[i] = "";
    EXPECT_NE(run(empty, -1), 0) << "input " << i << " empty";
    EXPECT_NE(run(inputs, i), 0) << "input " << i << " missing";
  }
}

// The options of each row of the table: need -> options.
std::map<std::string, std::set<std::string>> OptionsOf(
    const std::string &table) {
  std::map<std::string, std::set<std::string>> options;
  for (std::string_view line : absl::StrSplit(table, '\n')) {
    if (line.empty() || line.front() == '#') continue;
    const std::vector<std::string> fields = absl::StrSplit(line, " | ");
    for (std::string_view option : absl::StrSplit(fields[1], ' ')) {
      options[fields[0]].insert(std::string(option));
    }
  }
  return options;
}

// The needs that a kernel option provides are in the vocabulary, with the
// options their tests rely on.
TEST_F(RealTreeTest, TheOptionNeedsAreInTheVocabularyAndTheTable) {
  EXPECT_THAT(Vocabulary(),
              ::testing::IsSupersetOf({"unicode", "fscrypt", "quota", "aio",
                                       "fuse_io_uring", "rseq"}));
  const auto options = OptionsOf(Slurp("NEED_KERNEL_CONFIG"));
  EXPECT_THAT(options.at("unicode"), ElementsAre("CONFIG_UNICODE=y"));
  EXPECT_THAT(options.at("fscrypt"), ElementsAre("CONFIG_FS_ENCRYPTION=y"));
  EXPECT_THAT(options.at("quota"),
              ::testing::IsSupersetOf({"CONFIG_QUOTA=y", "CONFIG_QFMT_V2=y",
                                       "CONFIG_XFS_QUOTA=y"}));
  EXPECT_THAT(options.at("aio"), ElementsAre("CONFIG_AIO=y"));
  EXPECT_THAT(options.at("fuse_io_uring"),
              ElementsAre("CONFIG_FUSE_IO_URING=y"));
  EXPECT_THAT(options.at("systemd_image"),
              ElementsAre("CONFIG_AUTOFS_FS=y", "CONFIG_KCMP=y",
                          "CONFIG_POSIX_MQUEUE=y", "CONFIG_SECCOMP=y",
                          "CONFIG_SECCOMP_FILTER=y"));
  EXPECT_THAT(options.at("rseq"), ElementsAre("CONFIG_RSEQ=y"));
  // arch/um does not select HAVE_RSEQ, so no UML kernel has RSEQ.
  EXPECT_THAT(options.at("baseline"),
              Not(::testing::Contains("CONFIG_RSEQ=y")));
  EXPECT_THAT(
      options.at("baseline"),
      ::testing::IsSupersetOf(
          {"CONFIG_IO_URING=y", "CONFIG_NAMESPACES=y", "CONFIG_USER_NS=y",
           "CONFIG_PID_NS=y", "CONFIG_UTS_NS=y", "CONFIG_IPC_NS=y",
           "CONFIG_NET_NS=y", "CONFIG_FUTEX=y", "CONFIG_MEMBARRIER=y",
           "CONFIG_ADVISE_SYSCALLS=y", "CONFIG_POSIX_TIMERS=y",
           "CONFIG_INOTIFY_USER=y", "CONFIG_SYSVIPC=y"}));
}

// The tests that rely on the casefold feature or on FUSE over io_uring
// declare it.
TEST_F(RealTreeTest, TheTestsOfTheOptionNeedsDeclareThem) {
  std::vector<std::string> problems;
  std::set<std::pair<std::string, std::string>> declared;
  for (const Row &row : ParseRows(Slurp("TEST_NEEDS"), &problems)) {
    declared.emplace(row.label, row.need);
  }
  for (const char *label :
       {"//test/qemu:copy_test_ext4", "//test/qemu:casefold_tune_oops_test",
        "//test/qemu:kernel_bug_ext4_casefold_tune_test"}) {
    EXPECT_TRUE(declared.contains({label, "unicode"})) << label;
  }
  EXPECT_TRUE(
      declared.contains({"//test/qemu:lifecycle_test", "fuse_io_uring"}));
}

// Positive control: the derivation finds what the file is for, so a clean
// run above is not a check that sees nothing.
TEST_F(RealTreeTest, WithNoRowsItFindsTheNeeds) {
  EXPECT_THAT(
      Problems(rules_, "", budgeted_, root_, XfstestsTests()),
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
