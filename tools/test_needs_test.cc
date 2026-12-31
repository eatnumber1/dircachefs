// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
// test/qemu/test_needs.txt says what each guest test needs of the machine it
// runs on (the header of the file lists the needs). A need that the test's
// own sources or its arguments show is derived here, so a guest test cannot
// read the accelerator, use BPF kprobes or load a kernel module without
// declaring it; a need that only a reader can
// judge (smp, real_time) is listed by hand with its evidence, and every test
// with two or more CPUs is accounted for by `smp` or `cpus_faster`.
// Reads //tools:test_graph and the tree's sources and BUILD files from the
// runfiles
// (//tools:guest_test_sources, //tools:all_build_files).
#include <sys/stat.h>
#include <sys/wait.h>

#include <algorithm>
#include <cstddef>
#include <filesystem>
#include <fstream>
#include <istream>
#include <optional>
#include <sstream>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

#include "absl/algorithm/container.h"
#include "absl/base/no_destructor.h"
#include "absl/container/btree_map.h"
#include "absl/container/btree_set.h"
#include "absl/status/status.h"
#include "absl/status/status_macros.h"
#include "absl/status/status_matchers.h"
#include "absl/status/statusor.h"
#include "absl/strings/ascii.h"
#include "absl/strings/match.h"
#include "absl/strings/numbers.h"
#include "absl/strings/str_cat.h"
#include "absl/strings/str_split.h"
#include "absl/strings/strip.h"
#include "bedrock/subprocess.h"
#include "bedrock/syscalls.h"
#include "bedrock/testonly/case_name.h"
#include "bedrock/testonly/files.h"
#include "gmock/gmock.h"
#include "groundrules/refusal.h"
#include "groundrules/refusal_testonly.h"
#include "gtest/gtest.h"
#include "test/qemu/guest/xfstests_lists.h"
#include "test/qemu/uml_verdict.h"
#include "third_party/linux/need_fragment.h"
#include "tools/ci_test_driver.h"
#include "tools/guest_test_graph.h"
#include "tools/test_environment.h"
#include "tools/test_needs_rows.h"
#include "tools/test_needs_vocabulary.h"

namespace {

namespace fs = std::filesystem;
using ::dcfs::GuestRule;
using ::dcfs::IsDerivedBothWays;
using ::dcfs::NeedBaseline;
using ::dcfs::NeedKnownModules;
using ::dcfs::NeedRow;
using ::dcfs::NeedVocabulary;
using ::testing::Contains;
using ::testing::ElementsAre;
using ::testing::IsEmpty;
using ::testing::Not;
using ::testing::SizeIs;

// What the refusals of tools/test_needs_rows.h say; each cites a file of the
// tree that is in this test's data (groundrules/refusal_testonly.h).
std::vector<std::string> Texts(const std::vector<dcfs::Refusal> &refusals) {
  return dcfs::TextsOfRealRules(refusals);
}

// The rows of `text`; the text of each refusal goes to `problems`.
std::vector<NeedRow> ParseNeedRows(const std::string &text,
                                   std::vector<std::string> *problems) {
  std::vector<dcfs::Refusal> refusals;
  std::vector<NeedRow> rows = dcfs::ParseNeedRows(text, &refusals);
  for (std::string &problem : Texts(refusals)) {
    problems->push_back(std::move(problem));
  }
  return rows;
}

// Whether a bundle name is made of known modules, and which.
bool BundleModules(const std::string &bundle,
                   absl::btree_set<std::string> *modules) {
  std::string_view rest = bundle;
  while (!rest.empty()) {
    auto module = absl::c_find_if(NeedKnownModules(), [&](const auto &m) {
      return absl::StartsWith(rest, m) &&
             (rest.size() == m.size() || rest[m.size()] == '_');
    });
    if (module == NeedKnownModules().end()) return false;
    modules->insert(*module);
    rest.remove_prefix(std::min(rest.size(), module->size() + 1));
  }
  return true;
}

// The test ids of a list file of the xfstests guest
// (guest/dcfs_xfstests_plan.h): the first word of each line that is not a
// comment, in order. A list that cannot be read is a problem, not an empty
// list: a renamed list would drop its entries without a word.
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
    std::string_view text = absl::StripAsciiWhitespace(line);
    if (text.empty() || text.front() == '#') continue;
    ids.emplace_back(text.substr(0, text.find_first_of(" \t")));
  }
  return ids;
}

// The test whose shard hot-plugs CPU 1 and is notrun on one vCPU.
// The fix clause of a needs row that a test lacks: the check's message and
// its tests share it.
std::string AddRowFix(const std::string &label, const std::string &need) {
  return absl::StrCat("; fix: add the row `", label, " | ", need,
                      " | evidence` to test/qemu/test_needs.txt; see "
                      "docs/rules/style/test-says-what-it-needs.md");
}

constexpr std::string_view kHotPlug = "generic/650";

// What an xfstests guest runs (test/qemu/xfstests.bzl).
constexpr std::string_view kXfstestsProgram = "/usr/local/bin/dcfs_xfstests";

// The groups of a test in the suite's own script: its _begin_fstest line, as
// mkguest_rootfs reads it to build the group list. `tests` is the
// suite's tests directory. Nothing if it has none.
std::optional<std::vector<std::string>> GroupsOf(const fs::path &tests,
                                                 std::string_view id) {
  std::ifstream in(tests / id);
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

// The `name=value` words of a guest's --cmdline, and the file system type of
// its vdb disk.
struct XfstestsArgs {
  absl::btree_map<std::string, std::string> words;
  std::string fstype;
};

void AddWords(std::string_view value,
              absl::btree_map<std::string, std::string> *words) {
  absl::ConsumePrefix(&value, "'");
  absl::ConsumeSuffix(&value, "'");
  for (std::string_view word : absl::StrSplit(value, ' ')) {
    size_t eq = word.find('=');
    if (eq != std::string_view::npos) {
      (*words)[std::string(word.substr(0, eq))] =
          std::string(word.substr(eq + 1));
    }
  }
}

XfstestsArgs ParseXfstestsArgs(const std::vector<std::string> &args) {
  XfstestsArgs parsed;
  for (size_t i = 0; i < args.size(); ++i) {
    std::string_view arg = args[i];
    if (arg == "--cmdline" && i + 1 < args.size()) {
      AddWords(args[++i], &parsed.words);
    } else if (absl::ConsumePrefix(&arg, "'vdb:") ||
               absl::ConsumePrefix(&arg, "vdb:")) {
      // A disk with mkfs options (a landing's ext4 without a journal) is
      // quoted: 'vdb:ext4:1G:-O ^has_journal'.
      // xfstests.bzl gives vda and vdb the same file system type.
      parsed.fstype = std::string(arg.substr(0, arg.find(':')));
    }
  }
  return parsed;
}

// The ids of a kind of list of the xfstests guest: the common one and the
// file system's own.
std::vector<std::string> ListedIds(const fs::path &guest,
                                   const std::string &kind,
                                   const std::string &fstype,
                                   const fs::path &root,
                                   const std::string &label,
                                   std::vector<std::string> *problems) {
  std::vector<std::string> ids =
      ListIds(guest / absl::StrCat("xfstests.", kind), root, label, problems);
  std::vector<std::string> own =
      ListIds(guest / absl::StrCat("xfstests.", fstype, ".", kind), root, label,
              problems);
  ids.insert(ids.end(), own.begin(), own.end());
  return ids;
}

// The tests of the suite that need transparent huge pages: those whose script
// calls _require_thp (xfstests' common/rc: "not run" without
// /sys/kernel/mm/transparent_hugepage/enabled), as ids (generic/759).
absl::StatusOr<bool> RequiresThp(const fs::path &script) {
  ASSIGN_OR_RETURN(std::string text, dcfs::ReadFileToString(script.string()));
  return absl::c_any_of(absl::StrSplit(text, '\n'), [](std::string_view line) {
    return absl::StripAsciiWhitespace(line) == "_require_thp";
  });
}

absl::Status AddThpCasesOf(const fs::path &tests, const std::string &group,
                           std::vector<std::string> *ids) {
  ASSIGN_OR_RETURN(std::vector<std::string> names,
                   dcfs::ListDirectory((tests / group).string()));
  for (const std::string &name : names) {
    ASSIGN_OR_RETURN(bool thp, RequiresThp(tests / group / name));
    if (thp) ids->push_back(absl::StrCat(group, "/", name));
  }
  return absl::OkStatus();
}

absl::StatusOr<std::vector<std::string>> ThpCases(const fs::path &tests) {
  std::vector<std::string> ids;
  ASSIGN_OR_RETURN(std::vector<std::string> groups,
                   dcfs::ListDirectory(tests.string()));
  for (const std::string &group : groups) {
    ASSIGN_OR_RETURN(struct stat st,
                     dcfs::syscalls::stat((tests / group).string()));
    // The tests directory also holds plain files (its Makefile).
    if (!S_ISDIR(st.st_mode)) continue;
    RETURN_IF_ERROR(AddThpCasesOf(tests, group, &ids));
  }
  absl::c_sort(ids);
  return ids;
}

// Why the slow set of the shard runs the test, or "".
std::string SlowSetReason(const std::vector<std::string> &slow, int shard,
                          int shards, std::string_view id) {
  auto at = absl::c_find(slow, id);
  if (at != slow.end() && (at - slow.begin()) % shards == shard - 1) {
    return absl::StrCat(id, " is in position ", at - slow.begin() + 1,
                        " of the slow list, shard ", shard, " of ", shards);
  }
  return "";
}

// Why an xfstests guest runs the test `id`, or "": the same selection as
// guest/dcfs_xfstests_plan.h makes, from the command line, the lists, the
// groups the suite gives the test and its shard.
std::string RunsCase(const std::string &label, const GuestRule &rule,
                     const fs::path &root, const fs::path &xfstests_tests,
                     std::string_view id, std::vector<std::string> *problems) {
  if (!absl::c_linear_search(rule.args, kXfstestsProgram)) return "";
  XfstestsArgs parsed = ParseXfstestsArgs(rule.args);
  absl::btree_map<std::string, std::string> &words = parsed.words;
  if (words.contains("xfstests_run")) {
    for (std::string_view run : absl::StrSplit(words["xfstests_run"], ',')) {
      if (run == id) return absl::StrCat("xfstests_run names ", id);
    }
    return "";
  }
  int shard = 0;
  int shards = 0;
  if (!absl::SimpleAtoi(words["xfstests_shard"], &shard) ||
      !absl::SimpleAtoi(words["xfstests_shards"], &shards) || shards < 1) {
    return "";
  }
  fs::path guest = root / "test/qemu/guest";
  std::vector<std::string> slow =
      ListedIds(guest, "slow", parsed.fstype, root, label, problems);
  if (words["xfstests_set"] == "slow") {
    return SlowSetReason(slow, shard, shards, id);
  }
  std::vector<std::string> out =
      ListedIds(guest, "excluded", parsed.fstype, root, label, problems);
  out.insert(out.end(), slow.begin(), slow.end());
  if (absl::c_linear_search(out, id)) return "";
  std::optional<std::vector<std::string>> groups = GroupsOf(xfstests_tests, id);
  if (!groups.has_value()) {
    problems->push_back(
        absl::StrCat(label, ": cannot read the groups of ", id,
                     " (its _begin_fstest line) under the suite's tests"));
    return "";
  }
  if (!absl::c_linear_search(*groups, "auto")) return "";
  absl::StatusOr<std::vector<std::string>> in_shard =
      dcfs::XfstestsShard(std::vector{std::string(id)}, shard, shards);
  if (!in_shard.ok()) {
    problems->push_back(absl::StrCat(label, ": ", in_shard.status()));
    return "";
  }
  if (in_shard->empty()) return "";
  return absl::StrCat(id, " is in shard ", shard, " of ", shards);
}

// The switches whose read shows a need, by need.
struct SwitchGroup {
  std::string_view need;
  std::vector<dcfs::GuestSwitch> switches;
};

const std::vector<SwitchGroup> &SwitchGroups() {
  // A disk named by the kernel's name in sysfs (UML calls its disks ubdX, not
  // vdX), or a kernel name taken from a device path; naming /dev/vdb to mount
  // or format it is the runner's to solve and is not one. The counters read
  // for a verdict (a call, not the definition of the helper every script
  // sources): the disk's sectors read, the cost self-check, the cost cgroup's
  // io.stat. A test that takes a CPU offline or online needs one to exist; it
  // does not need the parallelism.
  static const absl::NoDestructor<std::vector<SwitchGroup>> kGroups(
      std::vector<SwitchGroup>{
          {.need = "kprobes",
           .switches = {{.name = "a kprobe", .words = {"kprobe"}},
                        {.name = "a bpf(2) call", .words = {"Bpf("}}}},
          {.need = "tracefs",
           .switches = {{.name = "tracefs", .words = {"/sys/kernel/tracing"}}}},
          {.need = "virtio_disk_names",
           .switches = {{.name = "a disk's kernel name in sysfs",
                         .words = {"/sys/block/vd"}},
                        {.name = "a disk's kernel name in sysfs",
                         .words = {"/sys/class/block/vd"}},
                        {.name = "a disk's kernel name in sysfs",
                         .words = {"/sys/fs/", "/vd"}},
                        {.name = "a disk's kernel name from its path",
                         .words = {"DiskSectors(", "\"vd"}}}},
          {.need = "io_counters",
           .switches = {{.name = "the disk's sectors read",
                         .words = {"$(sectors_read"}},
                        {.name = "the cost self-check",
                         .words = {"$(cost_selfcheck"}},
                        {.name = "the cost cgroup's io.stat",
                         .words = {"CostCgroupReadRequests(", "ASSIGN"}},
                        {.name = "the kernel's /proc/diskstats",
                         .words = {"/proc/diskstats"}},
                        {.name = "a block device's stat file",
                         .words = {"/sys/block/", "/stat"}}}},
          {.need = "second_cpu",
           .switches = {
               // A redirect into the file or tee with it; a read of it is none.
               {.name = "a CPU's online file",
                .words = {"/online"},
                .regex = R"((>|tee)[^|;&]*/system/cpu/cpu[^/ ]*/online)"},
               {.name = "a CPU's online file",
                .words = {"/system/cpu/cpu", "/online", "Write"}},
               // A test that counts the online CPUs or pins a thread to one of
               // them needs the second to exist, not two running at once.
               {.name = "the count of online CPUs",
                .words = {"_SC_NPROCESSORS_ONLN"}},
               {.name = "a thread pinned to a chosen CPU",
                .words = {"CPU_SET(cpu,"}},
               {.name = "a thread pinned to a chosen CPU",
                .words = {"PinToCpu("}}}}});
  return *kGroups;
}

// Every switch of every group, in the groups' order: one pass over a file
// reads them all.
const std::vector<dcfs::GuestSwitch> &AllSwitches() {
  static const auto *const kAll = [] {
    auto *all = new std::vector<dcfs::GuestSwitch>();
    for (const SwitchGroup &group : SwitchGroups()) {
      all->insert(all->end(), group.switches.begin(), group.switches.end());
    }
    return all;
  }();
  return *kAll;
}

// The need that the switch a read names shows, or "".
std::string NeedOfRead(const std::string &read) {
  for (const SwitchGroup &group : SwitchGroups()) {
    for (const dcfs::GuestSwitch &s : group.switches) {
      if (absl::EndsWith(read, absl::StrCat(" reads ", s.name))) {
        return std::string(group.need);
      }
    }
  }
  return "";
}

// The wrapper library of the calls only tests make: it defines Bpf, which
// shows no need in the library itself, so a test that links it does not read
// it (a call of Bpf in the test's own source is the evidence).
bool IsWrapperFile(const std::string &file) {
  return file == "//bedrock/testonly:syscalls_extra.cc" ||
         file == "//bedrock/testonly:syscalls_extra.h";
}

// What a check reads the tests' own files with, each file once.
struct SourceReaders {
  dcfs::GuestReader accelerator;  // of dcfs::GuestSwitches()
  dcfs::GuestReader all;          // of AllSwitches()
};

// The needs the reads of a test's own files show: kvm for any read of the
// accelerator, the others by the name of the switch that matched.
void SourceNeeds(const GuestRule &rule, const std::vector<std::string> &own,
                 SourceReaders &readers,
                 absl::btree_map<std::string, std::string> *needs) {
  if (!rule.env_names.contains(std::string(dcfs::kGuestForceTcg))) {
    for (const std::string &file : own) {
      const std::vector<std::string> &reads = readers.accelerator.ReadsOf(file);
      if (!reads.empty() && !needs->contains("kvm")) {
        (*needs)["kvm"] = reads.front();
      }
    }
  }
  for (const std::string &file : own) {
    if (IsWrapperFile(file)) continue;
    for (const std::string &read : readers.all.ReadsOf(file)) {
      needs->emplace(NeedOfRead(read), read);
    }
  }
}

// The needs of the kernel modules the test's bundle loads.
void ModuleNeeds(const std::string &label, const GuestRule &rule,
                 std::vector<std::string> *problems,
                 absl::btree_map<std::string, std::string> *needs) {
  absl::btree_set<std::string> modules;
  if (std::optional<std::string> bundle = dcfs::GuestModulesBundle(rule);
      !bundle.has_value()) {
    problems->push_back(absl::StrCat(
        label,
        " has no modules bundle; fix: give it one: a --modules "
        "argument naming modules_<bundle>.cpio.gz in its run_qemu call, "
        "or a modules attribute on a _tla_trace_test (the header of "
        "test/qemu/test_needs.txt)"));
  } else if (!BundleModules(*bundle, &modules)) {
    problems->push_back(
        absl::StrCat(label, ": the modules bundle ", *bundle,
                     " names a module this check does not know; fix: name "
                     "a known module, or add it to NeedKnownModules in "
                     "tools/test_needs_vocabulary.cc"));
    modules.clear();
  }
  for (const std::string &module : modules) {
    if (!NeedBaseline().contains(module)) {
      (*needs)["module_" + module] =
          absl::StrCat("the modules bundle has ", module);
    }
  }
  if (modules.contains("virtio_scsi")) (*needs)["scsi"] = "virtio_scsi";
  if (modules.contains("nfsd")) (*needs)["nfs_server"] = "nfsd";
}

// The library that mounts tracefs.
constexpr std::string_view kTracefsLibrary = "@bedrock//test/qemu:tracefs";

// What the sources of a test show it needs: need -> evidence.
absl::btree_map<std::string, std::string> Derived(
    const std::string &label,
    const absl::btree_map<std::string, GuestRule> &rules, const fs::path &root,
    SourceReaders &readers, const fs::path &xfstests_tests,
    const std::vector<std::string> &thp_cases,
    std::vector<std::string> *problems) {
  const GuestRule &rule = rules.at(label);
  absl::btree_map<std::string, std::string> needs;
  // Every own file is read, here and below; one that is missing is a
  // problem (once), also for a test that forces TCG.
  std::vector<std::string> own =
      dcfs::ExistingGuestOwnFiles(label, rules, readers.all, problems);
  SourceNeeds(rule, own, readers, &needs);
  if (dcfs::GuestLinks(label, rules, kTracefsLibrary)) {
    needs.emplace("tracefs", absl::StrCat("it links ", kTracefsLibrary));
  }
  if (std::string hot_plug =
          RunsCase(label, rule, root, xfstests_tests, kHotPlug, problems);
      !hot_plug.empty()) {
    needs["second_cpu"] = absl::StrCat(hot_plug, ": it hot-plugs CPU 1");
  }
  for (const std::string &id : thp_cases) {
    std::string runs =
        RunsCase(label, rule, root, xfstests_tests, id, problems);
    if (runs.empty()) continue;
    needs["thp"] = absl::StrCat(runs, ": it requires transparent huge pages");
    break;
  }
  ModuleNeeds(label, rule, problems, &needs);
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

// The rows of the file by test and need; a row that names no guest test, an
// unknown need, a row out of order or a repeated one is a problem.
absl::btree_map<std::string, absl::btree_map<std::string, const NeedRow *>>
DeclaredRows(const absl::btree_map<std::string, GuestRule> &rules,
             const std::vector<NeedRow> &rows,
             std::vector<std::string> *problems) {
  absl::btree_map<std::string, absl::btree_map<std::string, const NeedRow *>>
      declared;
  std::string previous;
  for (const NeedRow &row : rows) {
    std::string line =
        absl::StrCat(row.label, " | ", row.need, " | ", row.evidence);
    if (!previous.empty() && line < previous) {
      problems->push_back(absl::StrCat("line ", row.line, ": ", row.label,
                                       " is out of order: sort the rows"));
    }
    previous = line;
    auto rule = rules.find(row.label);
    if (rule == rules.end() || !dcfs::IsGuestTest(rule->second)) {
      problems->push_back(absl::StrCat(
          "line ", row.line, ": ", row.label,
          " is not a guest test (stale row); fix: delete the line from "
          "test/qemu/test_needs.txt, or correct its label to the guest "
          "test's, as //tools:test_graph spells it"));
      continue;
    }
    if (!NeedVocabulary().contains(row.need)) {
      problems->push_back(absl::StrCat(
          "line ", row.line, ": ", row.label, ": unknown need ", row.need,
          "; fix: use a need of NeedVocabulary in "
          "tools/test_needs_vocabulary.cc, or add it there and a row in "
          "@bedrock//test/qemu/need_kernel_config.txt"));
      continue;
    }
    if (!declared[row.label].emplace(row.need, &row).second) {
      problems->push_back(absl::StrCat(
          "line ", row.line, ": ", row.label, " declares ", row.need,
          " twice; fix: delete the repeated row from "
          "test/qemu/test_needs.txt: each label and need has one"));
    }
  }
  return declared;
}

// 1 if the test has a row of the need, else 0.
int HasRow(const absl::btree_map<std::string, const NeedRow *> &mine,
           const std::string &need) {
  return mine.contains(need) ? 1 : 0;
}

// The problems of the CPU rows of a test: smp covers second_cpu (parallelism
// needs the CPU), and a test of 2 or more CPUs declares exactly one of them.
void CpuRowProblems(const std::string &label, const GuestRule &rule,
                    const absl::btree_map<std::string, const NeedRow *> &mine,
                    std::vector<std::string> *problems) {
  int accounts = std::min(HasRow(mine, "smp") + HasRow(mine, "second_cpu"), 1) +
                 HasRow(mine, "cpus_faster");
  int any = HasRow(mine, "smp") + HasRow(mine, "cpus_faster") +
            HasRow(mine, "second_cpu");
  if (dcfs::GuestCpus(rule) >= 2 && accounts != 1) {
    problems->push_back(absl::StrCat(label, " has ", dcfs::GuestCpus(rule),
                                     " CPUs: declare exactly one of smp, ",
                                     "cpus_faster and second_cpu"));
  }
  if (dcfs::GuestCpus(rule) < 2 && any > 0) {
    problems->push_back(absl::StrCat(
        label, " has fewer than 2 CPUs: no smp, ",
        "cpus_faster or second_cpu row; fix: delete that row from "
        "test/qemu/test_needs.txt, or give the test cpus of 2 or more"));
  }
}

// The problems of a test's rows against what its sources show: a derived need
// without a row, and a row of a need derived both ways that nothing shows.
void DerivedProblems(const std::string &label,
                     const absl::btree_map<std::string, std::string> &derived,
                     const absl::btree_map<std::string, const NeedRow *> &mine,
                     std::vector<std::string> *problems) {
  for (const auto &[need, evidence] : derived) {
    if (!mine.contains(need)) {
      problems->push_back(absl::StrCat(label, " lacks need ", need, ": ",
                                       evidence, AddRowFix(label, need)));
    }
  }
  for (const auto &[need, row] : mine) {
    if (IsDerivedBothWays(need) && !derived.contains(need)) {
      problems->push_back(
          absl::StrCat("line ", row->line, ": ", label, " declares ", need,
                       " that nothing in it shows; fix: delete the line from "
                       "test/qemu/test_needs.txt"));
    }
  }
}

// One line for each way the file and the tree disagree.
std::vector<std::string> Problems(
    const absl::btree_map<std::string, GuestRule> &rules,
    const std::string &text, const fs::path &root,
    const fs::path &xfstests_tests) {
  std::vector<std::string> problems;
  std::vector<NeedRow> rows = ParseNeedRows(text, &problems);
  absl::btree_map<std::string, absl::btree_map<std::string, const NeedRow *>>
      declared = DeclaredRows(rules, rows, &problems);
  // A kernel variant has the rows of its base, which the file holds once.
  for (const auto &[label, rule] : rules) {
    std::string base = dcfs::VariantBaseLabel(label, rule);
    auto from = declared.find(base);
    if (base == label || from == declared.end()) continue;
    // A copy: an insert into a btree moves its elements, `from` with them.
    absl::btree_map<std::string, const NeedRow *> inherited = from->second;
    declared[label] = std::move(inherited);
  }
  absl::StatusOr<std::vector<std::string>> listed = ThpCases(xfstests_tests);
  if (!listed.ok()) {
    problems.push_back(absl::StrCat("the xfstests tests can't be read: ",
                                    listed.status().ToString()));
  }
  std::vector<std::string> thp_cases =
      listed.value_or(std::vector<std::string>());
  SourceReaders readers = {
      .accelerator = dcfs::GuestReader(root, dcfs::GuestSwitches()),
      .all = dcfs::GuestReader(root, AllSwitches())};
  for (const auto &[label, rule] : rules) {
    if (!dcfs::IsGuestTest(rule)) continue;
    absl::btree_map<std::string, const NeedRow *> none;
    auto found = declared.find(label);
    const auto &mine = found == declared.end() ? none : found->second;
    absl::btree_map<std::string, std::string> derived =
        Derived(dcfs::VariantBaseLabel(label, rule), rules, root, readers,
                xfstests_tests, thp_cases, &problems);
    DerivedProblems(label, derived, mine, &problems);
    CpuRowProblems(label, rule, mine, &problems);
  }
  return problems;
}

// The needs a provides file lists: the first word of each row.
absl::btree_set<std::string> ProvidedNeeds(const std::string &text) {
  absl::btree_set<std::string> provided;
  for (std::string_view line : absl::StrSplit(text, '\n')) {
    if (line.empty() || line.front() == '#') continue;
    provided.insert(std::string(line.substr(0, line.find(" | "))));
  }
  return provided;
}

// The problems of the rows of the UML guests (those with no QEMU target)
// against what UML provides (`provides_text`,
// @bedrock//test/qemu/uml_provides.txt; an ext guest, one booted with
// --time-travel=ext, also what `ext_provides_text`, uml_ext_provides.txt,
// lists): a need it lacks is one uml_runner refuses, and real_time one a
// time-travel guest lacks.
std::vector<std::string> UmlProblems(
    const absl::btree_map<std::string, GuestRule> &rules,
    const std::vector<NeedRow> &rows, const std::string &provides_text,
    const std::string &ext_provides_text) {
  absl::btree_set<std::string> ext_provided = ProvidedNeeds(ext_provides_text);
  std::vector<std::string> problems;
  for (const NeedRow &row : rows) {
    auto rule = rules.find(row.label);
    if (rule == rules.end() || !dcfs::IsUmlGuestTest(rule->second)) continue;
    bool time_travel = absl::c_any_of(rule->second.args, [](const auto &arg) {
      return absl::StartsWith(arg, "--time-travel");
    });
    bool ext = absl::c_linear_search(rule->second.args, "--time-travel=ext");
    // What the runner would hold the guest to, built as it builds it.
    absl::btree_set<std::string> provided = ProvidedNeeds(
        dcfs::UmlProvidesText(provides_text, ext_provides_text, ext));
    std::string why;
    std::string fix = "give the test a QEMU target (no time_travel)";
    if (!provided.contains(row.need)) {
      why = "which UML does not provide (@bedrock//test/qemu/uml_provides.txt)";
      if (ext_provided.contains(row.need)) {
        fix =
            "give the target time_travel = \"ext\", which provides it "
            "(test/qemu/uml_ext_provides.txt)";
      }
    } else if (time_travel && row.need == "real_time") {
      why = "which a guest booted with time-travel does not provide";
    }
    if (why.empty()) continue;
    problems.push_back(
        absl::StrCat("line ", row.line, ": ", row.label, " needs ", row.need,
                     ", ", why, ", so uml_runner refuses to run it; fix: ", fix,
                     ", or drop the row if the test does not need ", row.need));
  }
  return problems;
}

constexpr std::string_view kManualSuite = "manual_guest_tests_suite(";
// The call that ends a BUILD file after the suite (//tools/repo_shape,
// style_findings_last): it declares no test, so the suite misses nothing.
constexpr std::string_view kStyleCall = "style_findings_here()";

// The parentheses of one BUILD line, outside strings and comments, applied to
// `depth`. Sets `closed` when the depth returns to zero and `code_after` when
// code follows the closing parenthesis on the line.
struct LineScan {
  int depth = 0;
  bool closed = false;
  bool code_after = false;
};

LineScan Scan(std::string_view line, int depth) {
  LineScan scan{.depth = depth, .closed = false, .code_after = false};
  char quote = 0;
  for (size_t i = 0; i < line.size(); ++i) {
    char c = line[i];
    if (quote != 0) {
      if (c == '\\') {
        ++i;
      } else if (c == quote) {
        quote = 0;
      }
    } else if (c == '#') {
      break;
    } else if (scan.closed) {
      scan.code_after = scan.code_after ||
                        !absl::ascii_isspace(static_cast<unsigned char>(c));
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

// What a BUILD file shows of its calls of the macro: how many, and whether a
// target is declared after one.
struct ManualSuiteCalls {
  int calls = 0;
  bool after = false;
};

ManualSuiteCalls ScanManualSuite(std::istream &in) {
  ManualSuiteCalls found;
  bool in_call = false;
  int depth = 0;
  std::string line;
  while (std::getline(in, line)) {
    if (!in_call && absl::StartsWith(line, kManualSuite)) {
      ++found.calls;
      in_call = true;
      depth = 0;
    } else if (!in_call) {
      if (found.calls > 0 && !line.empty() && line.front() != '#' &&
          line != kStyleCall) {
        found.after = true;
      }
      continue;
    }
    LineScan scan = Scan(line, depth);
    depth = scan.depth;
    found.after = found.after || scan.code_after;
    if (scan.closed) in_call = false;
  }
  return found;
}

// One line for each package whose BUILD.bazel does not end with a call of the
// macro that lists its manual guest tests. native.existing_rules() sees only
// the targets declared above the call, so a target after it would be missed.
// The call ends where its parentheses close.
std::vector<std::string> ManualSuiteProblems(
    const fs::path &root, const std::vector<std::string> &packages) {
  std::vector<std::string> problems;
  for (const std::string &package : packages) {
    std::string build = absl::StrCat(package, "/BUILD.bazel");
    std::ifstream in(root / build);
    if (!in.is_open()) {
      problems.push_back(absl::StrCat(build, " does not exist"));
      continue;
    }
    ManualSuiteCalls found = ScanManualSuite(in);
    if (found.calls == 0) {
      problems.push_back(
          absl::StrCat(build,
                       " does not call manual_guest_tests_suite; fix: "
                       "add a call with name and visibility after every "
                       "target of the BUILD file; only style_findings_here() "
                       "may follow it (see test/qemu/manual_tests.bzl)"));
    } else if (found.calls > 1) {
      problems.push_back(absl::StrCat(
          build,
          " calls manual_guest_tests_suite more than once; fix: keep "
          "one call, after every target of the BUILD file; only "
          "style_findings_here() may follow it (see "
          "test/qemu/manual_tests.bzl)"));
    } else if (found.after) {
      problems.push_back(
          absl::StrCat(build,
                       ": a target is declared after "
                       "manual_guest_tests_suite, which would miss it; fix: "
                       "move the call after every target of the BUILD file; "
                       "only style_findings_here() may follow it"));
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
  // A tag of the rule: dcfs-kernel-6-12 marks the kernel variant of a test.
  std::string tag = {};
  std::vector<std::string> flags = {};
  std::vector<std::string> data = {};
  std::string env = {};
  bool trace = false;  // a _tla_trace_test, which has no sh_test script
  std::string trace_source = {};  // the unit binary in a trace test's initramfs
  std::string trace_dep = {};     // a library that the unit binary links
  std::string trace_script = {};  // its guest_script, with the shared initramfs
  bool no_bundle = false;         // no modules bundle
  // The UML guest of a test, as uml_test_target makes it: a cc_test of the
  // runner, with the modules archive in its data. `uml_label` is its --label
  // (its own label if empty): another's is a test with a QEMU target.
  bool uml = false;
  std::string uml_label = {};
  std::vector<std::string> uml_flags = {};  // more arguments of the runner
};

// The rule uml_test_target (test/qemu/qemu_test.bzl) makes: a cc_test of the
// UML runner; the script is named by --e2e, and the modules archive (which
// holds no file) is in the data.
std::string UmlXml(const Guest &guest) {
  std::string args;
  for (const std::string &arg :
       {std::string("--label"),
        guest.uml_label.empty() ? Label(guest.name) : guest.uml_label,
        std::string("--needs"), std::string("$(rootpath //t:needs)"),
        std::string("--provides"), std::string("$(rootpath //t:provides)")}) {
    absl::StrAppend(&args, "<string value=\"", arg, "\"/>\n");
  }
  for (const std::string &flag : guest.uml_flags) {
    absl::StrAppend(&args, "<string value=\"", flag, "\"/>\n");
  }
  absl::StrAppend(&args, "<string value=\"--e2e\"/>\n<string value=\"",
                  guest.script, "\"/>\n");
  std::string data = absl::StrCat("<label value=\"//t:modules_", guest.bundle,
                                  ".cpio.gz\"/>\n");
  std::string inputs;
  for (const std::string &file : guest.data) {
    absl::StrAppend(&data, "<label value=\"", file, "\"/>\n");
    absl::StrAppend(&inputs, "<rule-input name=\"", file, "\"/>\n");
  }
  return absl::StrCat(
      R"(<rule class="cc_test" location="t:1:1" name=")", Label(guest.name),
      "\">\n<list name=\"tags\">\n<string value=\"cpu:", guest.cpus,
      "\"/>\n</list>\n<string name=\"generator_name\" value=\"", guest.name,
      "\"/>\n<string name=\"generator_location\" value=\"t:1:1\"/>\n",
      "<list name=\"data\">\n", data, "</list>\n<list name=\"args\">\n", args,
      "</list>\n", inputs, "</rule>\n");
}

// The `deps` of a rule that links `library`, or nothing.
std::string DepsXml(std::string_view library) {
  if (library.empty()) return "";
  return absl::StrCat("<list name=\"deps\">\n<label value=\"", library,
                      "\"/>\n</list>\n");
}

// The rule formal/trace.bzl's _tla_trace_test makes: no srcs, no args, the
// modules bundle in an attribute.
std::string TraceXml(const Guest &guest) {
  std::string modules =
      guest.no_bundle
          ? ""
          : absl::StrCat(R"(<label name="modules" value="//t:modules_)",
                         guest.bundle, ".cpio.gz\"/>\n");
  // As the real rules do: a unit test's initramfs is built by a genrule from
  // a binary of its own; a script test's is a shared one,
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
        "\"/>\n</list>\n", DepsXml(guest.trace_dep), "</rule>\n");
  }
  std::string script;
  if (!guest.trace_script.empty()) {
    initramfs = "<label name=\"initramfs\" value=\"//t:initramfs_shared\"/>\n";
    script = absl::StrCat(R"(<string name="guest_script" value=")",
                          guest.trace_script, "\"/>\n");
    rules = absl::StrCat(
        "<rule class=\"genrule\" location=\"t:5:1\" "
        "name=\"//t:initramfs_shared\">\n<list name=\"srcs\">\n"
        "<label value=\"//t:shared_bin\"/>\n</list>\n</rule>\n"
        "<rule class=\"cc_binary\" location=\"t:6:1\" "
        "name=\"//t:shared_bin\">\n"
        "<string name=\"generator_name\" value=\"shared\"/>\n"
        "<string name=\"generator_location\" value=\"t:6:1\"/>\n"
        "<list name=\"srcs\">\n<label value=\"//t:shared.cc\"/>\n</list>\n"
        "</rule>\n");
  }
  return absl::StrCat(
      R"(<rule class="_tla_trace_test" location="t:1:1" name=")",
      Label(guest.name),
      "\">\n<list name=\"tags\">\n<string value=\"cpu:", guest.cpus,
      "\"/>\n</list>\n<string name=\"generator_name\" value=\"", guest.name,
      "\"/>\n<string name=\"generator_location\" ", "value=\"t:1:1\"/>\n",
      modules, initramfs, script, "</rule>\n", rules);
}

std::string Xml(const Guest &guest) {
  if (guest.trace) return TraceXml(guest);
  if (guest.uml) return UmlXml(guest);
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
      absl::StrCat("<label value=\"", dcfs::kGuestRunner, "\"/>\n");
  std::string files;
  std::string inputs;
  for (const std::string &file : guest.data) {
    absl::StrAppend(&files, "<label value=\"", file, "\"/>\n");
    absl::StrAppend(&inputs, "<rule-input name=\"", file, "\"/>\n");
  }
  std::string env =
      guest.env.empty()
          ? ""
          : absl::StrCat("<pair>\n<string value=\"", guest.env,
                         "\"/>\n<string value=\"1\"/>\n</pair>\n");
  return absl::StrCat(
      R"(<rule class="_host_sh_test" location="t:1:1" name=")",
      Label(guest.name),
      "\">\n<list name=\"tags\">\n<string value=\"cpu:", guest.cpus, "\"/>\n",
      guest.tag.empty() ? ""
                        : absl::StrCat("<string value=\"", guest.tag, "\"/>\n"),
      "</list>\n<string name=\"generator_name\" value=\"", guest.name,
      "\"/>\n<string name=\"generator_location\" value=\"t:1:1\"/>\n",
      "<list name=\"srcs\">\n", data, "</list>\n<list name=\"data\">\n",
      "<label value=\"//t:", guest.script, "\"/>\n", files,
      "</list>\n<list name=\"args\">\n", args, "</list>\n",
      "<dict name=\"env\">\n", env, "</dict>\n", inputs, "</rule>\n");
}

class FixtureTest : public ::testing::Test {
 protected:
  void SetUp() override {
    root_ = fs::path(dcfs::RequiredVariable("TEST_TMPDIR")) /
            ::testing::UnitTest::GetInstance()->current_test_info()->name();
    fs::create_directories(root_ / "t");
    // An xfstests tree with no tests: a tree that can't be read is a problem.
    fs::create_directories(root_ / "xfstests/tests");
  }

  // The problems of one tree: guests, files (a name without a directory is in
  // t/) and the text of the file.
  std::vector<std::string> Check(
      const std::vector<Guest> &guests,
      const absl::btree_map<std::string, std::string> &files,
      const std::string &text, const std::string &extra_xml = "") {
    for (const auto &[name, content] : files) {
      fs::path path =
          !absl::StrContains(name, '/') ? root_ / "t" / name : root_ / name;
      fs::create_directories(path.parent_path());
      std::ofstream(path) << content;
    }
    std::string xml = extra_xml;
    for (const Guest &guest : guests) absl::StrAppend(&xml, Xml(guest));
    return Problems(dcfs::ReadGuestGraph(xml), text, root_,
                    root_ / "xfstests/tests");
  }

  fs::path root_;
};

const absl::btree_map<std::string, std::string> &Quiet() {
  static const absl::NoDestructor<absl::btree_map<std::string, std::string>>
      kQuiet({{"a.sh", "echo hi\n"}});
  return *kQuiet;
}

class FixtureBaselineTest
    : public FixtureTest,
      public testing::WithParamInterface<bedrock::NamedInput<std::string>> {};

// NOLINTNEXTLINE(misc-override-with-different-visibility): gtest macro code
TEST_P(FixtureBaselineTest, Passes) {
  EXPECT_THAT(Check({Guest{}}, Quiet(), GetParam().input), IsEmpty());
}

// NOLINTNEXTLINE(modernize-type-traits): gtest macro expansion.
INSTANTIATE_TEST_SUITE_P(
    Cases, FixtureBaselineTest,
    testing::Values(
        bedrock::NamedInput<std::string>{"ACleanTreePasses", "# header\n"},
        bedrock::NamedInput<std::string>{"TheBaselineModulesNeedNoRow", ""}),
    bedrock::CaseName());

// A kernel variant of a test (test/qemu/kernel_variants.bzl) is the same test
// on another kernel: it has the rows of its base, written once.
TEST_F(FixtureTest, AKernelVariantHasTheRowsOfItsBase) {
  Guest base{.name = "a_test", .bundle = "ext4_fuse_virtio_blk_xfs"};
  Guest variant{.name = "a_test_6_12",
                .bundle = "ext4_fuse_virtio_blk_xfs",
                .tag = "dcfs-kernel-6-12"};
  EXPECT_THAT(Check({base, variant}, Quiet(), "//t:a_test | module_xfs | x\n"),
              IsEmpty());
}

// A test that is no variant has none of another's rows.
TEST_F(FixtureTest, ATestWithTheNameOfAVariantButNoTagHasNoInheritedRows) {
  Guest base{.name = "a_test", .bundle = "ext4_fuse_virtio_blk_xfs"};
  Guest other{.name = "a_test_6_12", .bundle = "ext4_fuse_virtio_blk_xfs"};
  EXPECT_THAT(Check({base, other}, Quiet(), "//t:a_test | module_xfs | x\n"),
              ElementsAre(absl::StrCat(
                  "//t:a_test_6_12 lacks need module_xfs: the modules bundle "
                  "has xfs",
                  AddRowFix("//t:a_test_6_12", "module_xfs"))));
}

TEST_F(FixtureTest, AStaleRowFails) {
  EXPECT_THAT(
      Check({Guest{}}, Quiet(), "//t:gone_test | kvm | read /dev/kvm\n"),
      ElementsAre(
          "line 1: //t:gone_test is not a guest test (stale row); fix: "
          "delete the line from test/qemu/test_needs.txt, or correct its "
          "label to the guest test's, as //tools:test_graph spells it"));
}

TEST_F(FixtureTest, AnAcceleratorReaderWithNoRowFails) {
  EXPECT_THAT(
      Check({Guest{}}, {{"a.sh", "[ -w /dev/kvm ] || exit 1\n"}}, ""),
      ElementsAre("//t:a_test lacks need kvm: t/a.sh:1 reads /dev/kvm; fix: "
                  "add the row `//t:a_test | kvm | evidence` to "
                  "test/qemu/test_needs.txt; see "
                  "docs/rules/style/test-says-what-it-needs.md"));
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

TEST_F(FixtureTest, ARowForNeedsNothingShowsFails) {
  EXPECT_THAT(
      Check({Guest{}}, Quiet(), "//t:a_test | kprobes | x\n"),
      ElementsAre(
          "line 1: //t:a_test declares kprobes that nothing in it shows; "
          "fix: delete the line from test/qemu/test_needs.txt"));
}

TEST_F(FixtureTest, KprobesInOwnSourcesNeedARow) {
  EXPECT_THAT(Check({Guest{}}, {{"a.sh", "echo p > $T/kprobe_events\n"}}, ""),
              ElementsAre(absl::StrCat(
                  "//t:a_test lacks need kprobes: t/a.sh:1 reads a kprobe",
                  AddRowFix("//t:a_test", "kprobes"))));
  EXPECT_THAT(Check({Guest{}}, {{"a.sh", "# a kprobe in a comment\n"}}, ""),
              IsEmpty());
}

// tracefs is a need of its own, which a kernel with no kprobes (UML's) can
// provide: a test that mounts it needs no kprobes.
// No proof, and none tried: the need is read out of sources by text.
TEST_F(FixtureTest, TracefsInOwnSourcesNeedsTracefs) {
  Guest guest;
  guest.trace = true;
  guest.trace_source = "a.cc";
  EXPECT_THAT(
      Check({guest}, {{"a.cc", "auto d = \"/sys/kernel/tracing/events\";\n"}},
            ""),
      ElementsAre(::testing::HasSubstr("lacks need tracefs")));
  EXPECT_THAT(Check({guest}, {{"a.cc", "// /sys/kernel/tracing\n"}}, ""),
              IsEmpty());
}

// The library that mounts it is bedrock's, whose files are not in the tree.
// No proof, and none tried: the need is read out of a planted build graph.
TEST_F(FixtureTest, TheLibraryOfTracefsNeedsTracefs) {
  Guest guest;
  guest.trace = true;
  guest.trace_source = "a.cc";
  guest.trace_dep = "@bedrock//test/qemu:tracefs";
  EXPECT_THAT(Check({guest}, {{"a.cc", "int a;\n"}}, ""),
              ElementsAre(::testing::HasSubstr(
                  "lacks need tracefs: it links @bedrock//test/qemu:tracefs")));
  guest.trace_dep = "@bedrock//test/qemu:guest";
  EXPECT_THAT(Check({guest}, {{"a.cc", "int a;\n"}}, ""), IsEmpty());
}

// bpf(2) is the BPF_SYSCALL of the options of kprobes: a call of the wrapper
// Bpf shows it however the call is qualified.
TEST_F(FixtureTest, ABpfCallInOwnSourcesNeedsKprobes) {
  Guest guest;
  guest.trace = true;
  guest.trace_source = "a.cc";
  for (std::string_view source :
       {"auto r = testonly::Bpf(0, attr, size);\n",
        "using dcfs::testonly::Bpf;\nauto r = Bpf(0, attr, size);\n",
        "namespace dcfs {\nauto r = Bpf(0, attr, size);\n}\n"}) {
    EXPECT_THAT(Check({guest}, {{"a.cc", std::string(source)}}, ""),
                ElementsAre(::testing::HasSubstr("lacks need kprobes")))
        << source;
  }
  EXPECT_THAT(Check({guest}, {{"a.cc", "// testonly::Bpf(0, a, n)\n"}}, ""),
              IsEmpty());
}

// A test that names a disk by the kernel's name in sysfs, or takes the name
// from a device path, breaks where the kernel names disks otherwise (UML:
// ubdX). Naming /dev/vdb to mount or format it does not.
TEST_F(FixtureTest, ANameOfADiskInSysfsNeedsVirtioDiskNames) {
  for (std::string_view line : {"cat /sys/block/vdb/queue/write_cache",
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
  for (std::string_view line :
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
  for (std::string_view line :
       {"before=$(sectors_read vdb)",
        "if out=$(cost_selfcheck /src \"$dev\"); then"}) {
    SCOPED_TRACE(line);
    EXPECT_THAT(Check({Guest{}}, {{"a.sh", absl::StrCat(line, "\n")}}, ""),
                ElementsAre(::testing::HasSubstr(
                    "//t:a_test lacks need io_counters: t/a.sh:1")));
  }
  for (std::string_view line :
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
  EXPECT_THAT(
      Check({guest}, Quiet(), ""),
      ElementsAre(
          absl::StrCat(
              "//t:a_test lacks need module_dm_flakey: the modules bundle has "
              "dm_flakey",
              AddRowFix("//t:a_test", "module_dm_flakey")),
          absl::StrCat(
              "//t:a_test lacks need module_loop: the modules bundle has loop",
              AddRowFix("//t:a_test", "module_loop")),
          absl::StrCat(
              "//t:a_test lacks need module_xfs: the modules bundle has xfs",
              AddRowFix("//t:a_test", "module_xfs"))));
  EXPECT_THAT(Check({guest}, Quiet(),
                    "//t:a_test | module_dm_flakey | x\n"
                    "//t:a_test | module_loop | x\n"
                    "//t:a_test | module_xfs | x\n"),
              IsEmpty());
  EXPECT_THAT(
      Check({guest}, Quiet(),
            "//t:a_test | module_btrfs | x\n"
            "//t:a_test | module_dm_flakey | x\n"
            "//t:a_test | module_loop | x\n"
            "//t:a_test | module_xfs | x\n"),
      ElementsAre("line 1: //t:a_test declares module_btrfs that nothing in it "
                  "shows; fix: delete the line from test/qemu/test_needs.txt"));
}

TEST_F(FixtureTest, AModuleTheCheckDoesNotKnowIsAProblem) {
  Guest guest;
  guest.bundle = "ext4_fuse_tcp_virtio_blk";
  EXPECT_THAT(
      Check({guest}, Quiet(), ""),
      ElementsAre(
          "//t:a_test: the modules bundle ext4_fuse_tcp_virtio_blk names a "
          "module this check does not know; fix: name a known module, or "
          "add it to NeedKnownModules in tools/test_needs_vocabulary.cc"));
}

TEST_F(FixtureTest, ScsiAndNfsServerComeFromTheBundle) {
  Guest guest;
  guest.bundle = "ext4_fuse_nfsd_virtio_blk_virtio_scsi";
  std::string modules =
      "//t:a_test | module_nfsd | x\n//t:a_test | module_virtio_scsi | x\n";
  EXPECT_THAT(Check({guest}, Quiet(),
                    absl::StrCat(modules, "//t:a_test | nfs_server | nfsd\n",
                                 "//t:a_test | scsi | virtio_scsi\n")),
              IsEmpty());
  EXPECT_THAT(
      Check({guest}, Quiet(), modules),
      ElementsAre(absl::StrCat("//t:a_test lacks need nfs_server: nfsd",
                               AddRowFix("//t:a_test", "nfs_server")),
                  absl::StrCat("//t:a_test lacks need scsi: virtio_scsi",
                               AddRowFix("//t:a_test", "scsi"))));
}

TEST_F(FixtureTest, RunnerFlagsGiveTheirNeeds) {
  Guest guest;
  guest.flags = {"--flight-check", "--power-cut", "--systemd-image"};
  EXPECT_THAT(
      Check({guest}, Quiet(), ""),
      ElementsAre(
          absl::StrCat("//t:a_test lacks need killable_machine: --power-cut",
                       AddRowFix("//t:a_test", "killable_machine")),
          absl::StrCat("//t:a_test lacks need systemd_image: --systemd-image",
                       AddRowFix("//t:a_test", "systemd_image")),
          absl::StrCat("//t:a_test lacks need virtio_devices: --flight-check",
                       AddRowFix("//t:a_test", "virtio_devices"))));
}

// The binary beside a rule, as qemu_cc_test makes it.
std::string BinaryXml(const std::string &name, const std::string &source) {
  return absl::StrCat(
      R"(<rule class="cc_binary" location="t:1:1" name=")", Label(name),
      "_bin\">\n<string name=\"generator_name\" value=\"", name,
      "\"/>\n<string name=\"generator_location\" value=\"t:1:1\"/>\n",
      "<list name=\"srcs\">\n<label value=\"//t:", source,
      "\"/>\n</list>\n</rule>\n");
}

TEST_F(FixtureTest, ATlaTraceTestIsAGuestTestWithItsModulesAttribute) {
  Guest guest;
  guest.trace = true;
  guest.bundle = "ext4_fuse_virtio_blk_xfs";
  EXPECT_THAT(
      Check({guest}, Quiet(), ""),
      ElementsAre(absl::StrCat(
          "//t:a_test lacks need module_xfs: the modules bundle has xfs",
          AddRowFix("//t:a_test", "module_xfs"))));
  EXPECT_THAT(Check({guest}, Quiet(), "//t:a_test | module_xfs | x\n"),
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
      ElementsAre(
          absl::StrCat("//t:a_test lacks need kvm: t/a.cc:1 reads /dev/kvm",
                       AddRowFix("//t:a_test", "kvm"))));
}

TEST_F(FixtureTest, ATlaTraceTestReadsTheAcceleratorThroughItsGuestScript) {
  Guest guest;
  guest.trace = true;
  guest.trace_script = "a.sh";
  EXPECT_THAT(
      Check({guest},
            {{"test/qemu/guest/a.sh", "[ -w /dev/kvm ]\n"},
             {"shared.cc", "bool k = access(\"/dev/kvm\", 0);\n"}},
            ""),
      ElementsAre(absl::StrCat(
          "//t:a_test lacks need kvm: test/qemu/guest/a.sh:1 reads /dev/kvm",
          AddRowFix("//t:a_test", "kvm"))));
}

TEST_F(FixtureTest, AGuestTestWithoutAModulesBundleIsAProblem) {
  Guest guest;
  guest.no_bundle = true;
  EXPECT_THAT(
      Check({guest}, Quiet(), ""),
      ElementsAre(
          "//t:a_test has no modules bundle; fix: give it one: a --modules "
          "argument naming modules_<bundle>.cpio.gz in its run_qemu "
          "call, or a modules attribute on a _tla_trace_test (the header "
          "of test/qemu/test_needs.txt)"));
  guest.trace = true;
  EXPECT_THAT(
      Check({guest}, Quiet(), ""),
      ElementsAre(
          "//t:a_test has no modules bundle; fix: give it one: a --modules "
          "argument naming modules_<bundle>.cpio.gz in its run_qemu "
          "call, or a modules attribute on a _tla_trace_test (the header "
          "of test/qemu/test_needs.txt)"));
}

// Removing a need from IsDerivedBothWays must fail one of these.
TEST_F(FixtureTest, ADerivedNeedWithNothingBehindItFails) {
  for (std::string need :
       {"killable_machine", "kprobes", "nfs_server", "scsi", "systemd_image",
        "virtio_devices", "module_xfs", "virtio_disk_names", "io_counters",
        "second_cpu", "thp", "tracefs"}) {
    SCOPED_TRACE(need);
    Guest guest;
    if (need == "second_cpu") guest.cpus = 2;  // or the CPUs are the problem
    EXPECT_THAT(
        Check({guest}, Quiet(), absl::StrCat("//t:a_test | ", need, " | x\n")),
        ElementsAre(
            absl::StrCat("line 1: //t:a_test declares ", need,
                         " that nothing in it shows; fix: delete the line from "
                         "test/qemu/test_needs.txt")));
  }
}

// A test made in a list comprehension has a binary whose generator is named
// for the binary (rename_diff_test_bin), not for the test: it is still the
// test's own, by its name.
TEST_F(FixtureTest, ABinaryNamedForTheTestIsItsOwnWhateverItsGenerator) {
  std::string binary =
      "<rule class=\"cc_binary\" location=\"t:1:1\" name=\"//t:a_test_bin\">\n"
      "<string name=\"generator_name\" value=\"a_test_bin\"/>\n"
      "<string name=\"generator_location\" value=\"t:1:1\"/>\n"
      "<list name=\"srcs\">\n<label value=\"//t:a.cc\"/>\n</list>\n</rule>\n";
  EXPECT_THAT(Check({Guest{}},
                    {{"a.sh", "echo hi\n"},
                     {"a.cc", "bool k = access(\"/dev/kvm\", 0);\n"}},
                    "", binary),
              ElementsAre(absl::StrCat(
                  "//t:a_test lacks need kvm: t/a.cc:1 reads /dev/kvm",
                  AddRowFix("//t:a_test", "kvm"))));
}

TEST_F(FixtureTest, ARowForARuleThatIsNotAGuestTestIsStale) {
  EXPECT_THAT(
      Check({Guest{}}, {{"a.sh", "echo hi\n"}, {"a.cc", "int x;\n"}},
            "//t:a_test_bin | kvm | x\n", BinaryXml("a_test", "a.cc")),
      ElementsAre(
          "line 1: //t:a_test_bin is not a guest test (stale row); fix: "
          "delete the line from test/qemu/test_needs.txt, or correct its "
          "label to the guest test's, as //tools:test_graph spells it"));
}

TEST_F(FixtureTest, ATestWithTwoCpusIsAccountedFor) {
  Guest guest;
  guest.cpus = 2;
  EXPECT_THAT(Check({guest}, Quiet(), ""),
              ElementsAre("//t:a_test has 2 CPUs: declare exactly one of smp, "
                          "cpus_faster and second_cpu"));
  EXPECT_THAT(Check({guest}, Quiet(), "//t:a_test | smp | two readers\n"),
              IsEmpty());
  EXPECT_THAT(
      Check({guest}, Quiet(), "//t:a_test | cpus_faster | one process\n"),
      IsEmpty());
  EXPECT_THAT(Check({guest}, Quiet(),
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
  guest.script = std::string(kXfstestsProgram);
  absl::btree_map<std::string, std::string> files = {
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
  one.script = std::string(kXfstestsProgram);
  EXPECT_THAT(Check({one}, files, "//t:a_test | second_cpu | x\n"),
              ElementsAre(::testing::HasSubstr("fewer than 2 CPUs")));
}

// The xfstests shards that run generic/650, which hot-plugs CPU 1, derive
// second_cpu from the lists and the hash of the name, as the guest selects.
// Shard 18 of 20 is the one that holds generic/650 (the hash of its name, see
// @fsgauntlet//test/qemu:guest/xfstests_lists.h); with 7 shards it is another.
constexpr int kHotPlugShard = 18;
constexpr int kHotPlugShards = 20;
// Fewer guest tests than this in the graph means it was not read.
constexpr int kFewGuests = 100;
// The three input files of test_needs_fit.
constexpr int kFitInputs = 2;

// The UML guest of a test that has no QEMU target is a guest test under its
// own label (`<name>_uml`): its modules, its script and what the script reads
// need rows as a QEMU guest's do.
Guest UmlGuest() {
  return Guest{.name = "a_test_uml",
               .bundle = "ext4_fuse_virtio_blk_dm_delay",
               .uml = true};
}

TEST_F(FixtureTest, ATimeTravelGuestDeclaresTheModulesOfItsArchive) {
  EXPECT_THAT(Check({UmlGuest()}, {{"test/qemu/guest/a.sh", "echo hi\n"}}, ""),
              ElementsAre(absl::StrCat(
                  "//t:a_test_uml lacks need module_dm_delay: "
                  "the modules bundle has dm_delay",
                  AddRowFix("//t:a_test_uml", "module_dm_delay"))));
  EXPECT_THAT(Check({UmlGuest()}, {{"test/qemu/guest/a.sh", "echo hi\n"}},
                    "//t:a_test_uml | module_dm_delay | the bundle has it\n"),
              IsEmpty());
}

TEST_F(FixtureTest, ATimeTravelGuestsScriptShowsItsNeeds) {
  Guest guest = UmlGuest();
  guest.bundle = "ext4_fuse_virtio_blk";
  EXPECT_THAT(
      Check({guest}, {{"test/qemu/guest/a.sh", "cat /sys/block/ubdb/stat\n"}},
            ""),
      ElementsAre(absl::StrCat(
          "//t:a_test_uml lacks need io_counters: test/qemu/guest/a.sh:1 "
          "reads a block device's stat file",
          AddRowFix("//t:a_test_uml", "io_counters"))));
}

TEST_F(FixtureTest, ATimeTravelGuestsScriptAndWhatItSourcesMustExist) {
  Guest guest = UmlGuest();
  guest.bundle = "ext4_fuse_virtio_blk";
  EXPECT_THAT(Check({guest}, {}, ""),
              ElementsAre("//t:a_test_uml: its own file "
                          "//test/qemu:guest/a.sh does not exist"));
  EXPECT_THAT(Check({guest}, {{"test/qemu/guest/a.sh", ". lib_gone.sh\n"}}, ""),
              ElementsAre("//t:a_test_uml: //test/qemu:guest/a.sh sources "
                          "lib_gone.sh, which is no file of the tree"));
}

// The rows of a time-travel test are under its own label: the label of the
// test without `_uml` is no test.
TEST_F(FixtureTest, TheRowsOfATimeTravelGuestAreUnderItsOwnLabel) {
  Guest guest = UmlGuest();
  guest.bundle = "ext4_fuse_virtio_blk";
  EXPECT_THAT(
      Check({guest}, {{"test/qemu/guest/a.sh", "echo hi\n"}},
            "//t:a_test | io_counters | x\n"),
      ElementsAre(
          "line 1: //t:a_test is not a guest test (stale row); fix: delete "
          "the line from test/qemu/test_needs.txt, or correct its label to "
          "the guest test's, as //tools:test_graph spells it"));
}

// A UML guest whose --label is another test's is that test's second way of
// running: the QEMU target bears the rows, and the guest has none of its own.
TEST_F(FixtureTest, ASecondWayOfRunningAQemuTestHasNoRowsOfItsOwn) {
  Guest guest = UmlGuest();
  guest.uml_label = "//t:a_test";
  EXPECT_THAT(Check({guest}, {{"test/qemu/guest/a.sh", "echo hi\n"}}, ""),
              IsEmpty());
  EXPECT_THAT(
      Check({guest}, {{"test/qemu/guest/a.sh", "echo hi\n"}},
            "//t:a_test_uml | module_dm_delay | x\n"),
      ElementsAre(
          "line 1: //t:a_test_uml is not a guest test (stale row); fix: "
          "delete the line from test/qemu/test_needs.txt, or correct its "
          "label to the guest test's, as //tools:test_graph spells it"));
}

class SecondCpuTest : public FixtureTest {
 protected:
  // The problems of an xfstests guest with this command line and fs. The
  // lists the guest reads exist (empty) unless `lists` names them, and the
  // suite has generic/650 in "auto" unless `group` says otherwise ("" has no
  // such file).
  std::vector<std::string> Run(
      const std::string &cmdline, const std::string &fs = "ext4",
      const absl::btree_map<std::string, std::string> &lists = {},
      const std::string &rows = "//t:a_test | cpus_faster | x\n",
      bool default_lists = true,
      const std::string &group = "_begin_fstest auto rw stress soak\n") {
    Guest guest;
    guest.cpus = 2;
    guest.script = std::string(kXfstestsProgram);
    guest.flags = {"--cmdline", absl::StrCat("'", cmdline, "'"),
                   absl::StrCat("vdb:", fs, ":1G")};
    absl::btree_map<std::string, std::string> files;
    if (default_lists) {
      for (std::string_view name : {"xfstests.excluded", "xfstests.slow"}) {
        files[absl::StrCat("test/qemu/guest/", name)] = "";
      }
      for (std::string_view kind : {"excluded", "slow"}) {
        files[absl::StrCat("test/qemu/guest/xfstests.", fs, ".", kind)] = "";
      }
    }
    for (const auto &[name, text] : lists) {
      files[absl::StrCat("test/qemu/guest/", name)] = text;
    }
    if (!group.empty()) files["xfstests/tests/generic/650"] = group;
    for (const auto &[name, text] : suite_tests_) {
      files[absl::StrCat("xfstests/tests/", name)] = text;
    }
    return Check({guest}, files, rows);
  }

  // Other tests of the suite (name under tests/, text), for Run.
  absl::btree_map<std::string, std::string> suite_tests_;

  // Whether the guest has the need thp.
  static bool NeedsThp(const std::vector<std::string> &problems) {
    return absl::c_any_of(problems, [](const std::string &p) {
      return absl::StrContains(p, "lacks need thp");
    });
  }

  // Whether the guest has the need: the row second_cpu is missing, or the
  // cpus_faster row stands for a second CPU the test needs.
  static bool Needs(const std::vector<std::string> &problems) {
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
  for (int shard : {1, kHotPlugShard - 1, kHotPlugShard + 1, kHotPlugShards}) {
    EXPECT_FALSE(Needs(
        Run(absl::StrCat("xfstests_shard=", shard, " xfstests_shards=20"))))
        << shard;
  }
}

// Changing the shard count moves the shard of generic/650.
TEST_F(SecondCpuTest, AnotherShardCountMovesTheRow) {
  constexpr int kShard = 1;
  EXPECT_TRUE(Needs(
      Run(absl::StrCat("xfstests_shard=", kShard, " xfstests_shards=7"))));
  EXPECT_FALSE(Needs(
      Run(absl::StrCat("xfstests_shard=", kShard + 1, " xfstests_shards=7"))));
}

TEST_F(SecondCpuTest, TheNativeShardRunsTheSameTests) {
  EXPECT_TRUE(
      Needs(Run("xfstests_native=1 xfstests_shard=18 xfstests_shards=20")));
}

// A test the lists leave out of the normal set is not in a shard of it. (The
// lists are files of the fixture's tree, so each case is a test of its own.)
const char kShard18[] = "xfstests_shard=18 xfstests_shards=20";

struct UnselectedTest {
  std::string_view name;
  std::string file;
  std::string lines;
};

class SecondCpuUnselectedTest
    : public SecondCpuTest,
      public testing::WithParamInterface<UnselectedTest> {};

// NOLINTNEXTLINE(misc-override-with-different-visibility): gtest macro code
TEST_P(SecondCpuUnselectedTest, NeedsNone) {
  EXPECT_FALSE(
      Needs(Run(kShard18, "ext4", {{GetParam().file, GetParam().lines}})));
}

// NOLINTNEXTLINE(modernize-type-traits): gtest macro expansion.
INSTANTIATE_TEST_SUITE_P(
    Cases, SecondCpuUnselectedTest,
    testing::Values(UnselectedTest{"AnExcludedTestIsNotSelected",
                                   "xfstests.excluded", "generic/650 no cpu\n"},
                    UnselectedTest{
                        "AnExcludedTestOfThisFileSystemIsNotSelected",
                        "xfstests.ext4.excluded", "# c\ngeneric/650 x\n"},
                    UnselectedTest{"ASlowTestIsNotInTheNormalSet",
                                   "xfstests.ext4.slow", "generic/650 slow\n"}),
    bedrock::CaseName());

TEST_F(SecondCpuTest, AnotherFileSystemsListDoesNotApply) {
  EXPECT_TRUE(Needs(
      Run(kShard18, "xfs", {{"xfstests.ext4.excluded", "generic/650 x\n"}})));
}

// The slow set keeps the file order: the lines at n, n + k, n + 2k, ...
TEST_F(SecondCpuTest, TheSlowSetSelectsByPosition) {
  absl::btree_map<std::string, std::string> lists = {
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

// thp from the same selection: a guest that runs a test the suite gives
// _require_thp needs transparent huge pages. Position 1 of 2 in the slow list
// is shard 1 of the slow set.
TEST_F(SecondCpuTest, AGuestThatRunsATestRequiringThpNeedsThp) {
  suite_tests_ = {{"generic/759", "_begin_fstest auto\n_require_thp\n"},
                  {"generic/760", "_begin_fstest auto\n_require_scratch\n"}};
  absl::btree_map<std::string, std::string> lists = {
      {"xfstests.slow", "generic/759 a\ngeneric/760 b\n"}};
  constexpr char kSlow[] =
      "xfstests_set=slow xfstests_shards=2 xfstests_shard=";
  std::vector<std::string> first = Run(absl::StrCat(kSlow, 1), "ext4", lists);
  EXPECT_TRUE(NeedsThp(first)) << ::testing::PrintToString(first);
  EXPECT_THAT(first, ::testing::Contains(::testing::HasSubstr(
                         "generic/759 is in position 1 of the slow list")));
  // generic/760 does not require it: its shard needs nothing.
  EXPECT_FALSE(NeedsThp(Run(absl::StrCat(kSlow, 2), "ext4", lists)));
}

TEST_F(SecondCpuTest, ARunNamedOnTheCommandLineNeedsThpToo) {
  suite_tests_ = {{"generic/759", "_begin_fstest auto\n_require_thp\n"}};
  EXPECT_TRUE(NeedsThp(Run("xfstests_run=generic/001,generic/759")));
  EXPECT_FALSE(NeedsThp(Run("xfstests_run=generic/001,generic/002")));
}

TEST_F(SecondCpuTest, ADeclaredThpRowSatisfiesTheDerivation) {
  suite_tests_ = {{"generic/759", "_begin_fstest auto\n_require_thp\n"}};
  EXPECT_THAT(Run("xfstests_run=generic/759", "ext4", {},
                  "//t:a_test | cpus_faster | x\n//t:a_test | thp | y\n"),
              IsEmpty());
}

TEST_F(SecondCpuTest, ADeclaredRowSatisfiesTheDerivation) {
  EXPECT_THAT(Run("xfstests_shard=18 xfstests_shards=20", "ext4", {},
                  "//t:a_test | second_cpu | generic/650 hot-plugs CPU 1\n"),
              IsEmpty());
}

TEST_F(FixtureTest, WritingACpusOnlineFileNeedsASecondCpu) {
  Guest guest;
  guest.cpus = 2;
  for (std::string_view line :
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
  for (std::string_view line :
       {"cat /sys/devices/system/cpu/cpu1/online",
        "# echo 1 > /sys/devices/system/cpu/cpu1/online"}) {
    SCOPED_TRACE(line);
    EXPECT_THAT(Check({guest}, {{"a.sh", absl::StrCat(line, "\n")}},
                      "//t:a_test | cpus_faster | x\n"),
                IsEmpty());
  }
}

TEST_F(FixtureTest, PinningAThreadToAChosenCpuNeedsASecondCpu) {
  Guest guest;
  guest.cpus = 2;
  guest.trace = true;
  guest.trace_source = "a.cc";
  for (std::string_view line :
       {"CPU_SET(cpu, &mask);", "RETURN_IF_ERROR(PinToCpu(cpu));"}) {
    SCOPED_TRACE(line);
    EXPECT_THAT(Check({guest}, {{"a.cc", absl::StrCat(line, "\n")}},
                      "//t:a_test | cpus_faster | x\n"),
                ::testing::Contains(::testing::HasSubstr(
                    "//t:a_test lacks need second_cpu: t/a.cc:1")));
  }
}

TEST_F(FixtureTest, ATestWithOneCpuDoesNotDeclareSmp) {
  EXPECT_THAT(
      Check({Guest{}}, Quiet(), "//t:a_test | smp | x\n"),
      ElementsAre(
          "//t:a_test has fewer than 2 CPUs: no smp, cpus_faster or "
          "second_cpu row; fix: delete that row from "
          "test/qemu/test_needs.txt, or give the test cpus of 2 or more"));
}

TEST_F(FixtureTest, AnUnknownNeedFails) {
  EXPECT_THAT(
      Check({Guest{}}, Quiet(), "//t:a_test | fast | x\n"),
      ElementsAre(
          "line 1: //t:a_test: unknown need fast; fix: use a need of "
          "NeedVocabulary in tools/test_needs_vocabulary.cc, or add it "
          "there and a row in @bedrock//test/qemu/need_kernel_config.txt"));
}

TEST_F(FixtureTest, RowsOutOfOrderFail) {
  EXPECT_THAT(Check({Guest{}}, Quiet(),
                    "//t:a_test | stable_timing | b\n"
                    "//t:a_test | real_time | a\n"),
              ElementsAre("line 2: //t:a_test is out of order: sort the "
                          "rows"));
}

TEST_F(FixtureTest, ADuplicateFails) {
  EXPECT_THAT(
      Check({Guest{}}, Quiet(),
            "//t:a_test | real_time | a\n"
            "//t:a_test | real_time | b\n"),
      ElementsAre(
          "line 2: //t:a_test declares real_time twice; fix: delete the "
          "repeated row from test/qemu/test_needs.txt: each label and need "
          "has one"));
}

TEST_F(FixtureTest, AMalformedRowFails) {
  EXPECT_THAT(Check({Guest{}}, Quiet(), "//t:a_test | real_time\n"),
              ElementsAre("line 1: not `//label | need | evidence`: "
                          "//t:a_test | real_time; fix: write the row as "
                          "`//label | need | evidence` with all three "
                          "fields, or delete the line; see "
                          "test/qemu/test_needs.txt"));
}

// Three fields are not enough: the label has to be one, and the need and the
// evidence have to be said.
TEST(ParseRowsTest, ARowOfThreeFieldsStillNeedsALabelANeedAndEvidence) {
  std::vector<std::string> problems;
  EXPECT_THAT(
      ParseNeedRows("a_test | real_time | e\n//t:a |  | e\n//t:a | r | \n",
                    &problems),
      IsEmpty());
  EXPECT_THAT(problems, SizeIs(3));
  problems.clear();
  EXPECT_THAT(ParseNeedRows("//t:a | real_time | e\n", &problems), SizeIs(1));
  EXPECT_THAT(problems, IsEmpty());
}

// One line for each way the table of kernel options (need_kernel_config.txt)
// disagrees with the needs: `needs` is the vocabulary, and `baseline` has a
// row too. The rules that are the file's alone are those of
// ParseNeedFragmentTable.
std::vector<std::string> KernelConfigProblems(
    const std::string &table, const absl::btree_set<std::string> &needs) {
  absl::StatusOr<dcfs::NeedFragmentTable> parsed =
      dcfs::ParseNeedFragmentTable(table);
  if (!parsed.ok()) return {absl::StrCat(parsed.status())};
  absl::btree_set<std::string> known = needs;
  known.insert("baseline");
  std::vector<std::string> problems;
  for (const auto &[need, settings] : *parsed) {
    if (!known.contains(need)) {
      problems.push_back(absl::StrCat(
          need,
          " is not a need; fix: delete its row from "
          "@bedrock//test/qemu/need_kernel_config.txt, or add it to "
          "NeedVocabulary in tools/test_needs_vocabulary.cc"));
    }
  }
  for (const std::string &need : known) {
    if (!parsed->contains(need)) {
      problems.push_back(
          absl::StrCat(need, " has no row; fix: add `", need,
                       " | options | source` to "
                       "@bedrock//test/qemu/need_kernel_config.txt (its "
                       "header gives the form)"));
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
  auto rules = dcfs::ReadGuestGraph(
      Guests({Guest{.name = "none"}, Guest{.name = "faster", .cpus = 2},
              Guest{.name = "xfs", .bundle = "ext4_fuse_virtio_blk_xfs"},
              Guest{.name = "parallel", .cpus = 2}}));
  std::vector<std::string> problems;
  auto rows = ParseNeedRows(
      "//t:faster | cpus_faster | measured\n"
      "//t:parallel | smp | races\n"
      "//t:xfs | module_xfs | the bundle has xfs\n",
      &problems);
  ASSERT_THAT(problems, IsEmpty());
  EXPECT_THAT(dcfs::FitsAsItIs(rules, rows),
              ::testing::ElementsAre("//t:faster", "//t:none"));
  EXPECT_THAT(dcfs::WithNeeds(rules, rows),
              ::testing::ElementsAre("//t:parallel", "//t:xfs"));
}

// A test with cpus_faster and a need has a need.
TEST(FitTest, ACpusFasterTestWithAnotherRowHasNeeds) {
  auto rules = dcfs::ReadGuestGraph(Guests({Guest{.name = "both", .cpus = 2}}));
  std::vector<std::string> problems;
  auto rows = ParseNeedRows(
      "//t:both | cpus_faster | measured\n//t:both | kvm | reads /dev/kvm\n",
      &problems);
  EXPECT_THAT(dcfs::FitsAsItIs(rules, rows), IsEmpty());
  EXPECT_THAT(dcfs::WithNeeds(rules, rows), ::testing::ElementsAre("//t:both"));
}

// The kernels of the real tree, by the names the tests below use: the default
// one provides NFS, the other does not and provides no_nfs_client.
std::vector<dcfs::NeedKernel> TwoKernels() {
  return {{.label = "@bedrock//test/env:kernel",
           .provides = {"aio", "module_nfsv4", "nfs_server"}},
          {.label = "@bedrock//test/env:kernel_no_nfs",
           .provides = {"aio", "no_nfs_client"}}};
}

std::vector<std::string> KernelProblemsOf(const std::vector<Guest> &guests,
                                          const std::string &rows_text) {
  auto rules = dcfs::ReadGuestGraph(Guests(guests));
  std::vector<std::string> problems;
  auto rows = ParseNeedRows(rows_text, &problems);
  EXPECT_THAT(problems, IsEmpty());
  return Texts(dcfs::NeedKernelProblems(rules, rows, TwoKernels()));
}

// A test that names the kernel with no NFS and declares the need that kernel
// alone provides has nothing to say; a test that names none is on the first.
TEST(KernelTest, ATestOnAKernelThatProvidesItsNeedsIsFine) {
  EXPECT_THAT(
      KernelProblemsOf({Guest{.name = "plain"},
                        Guest{.name = "no_nfs",
                              .data = {"@bedrock//test/env:kernel_no_nfs"}}},
                       "//t:plain | module_nfsv4 | the bundle has nfsv4\n"
                       "//t:no_nfs | no_nfs_client | the events are missing\n"),
      IsEmpty());
}

// The kernel with no NFS client does not have NFS: a test with a row that
// needs it would fail only when it runs.
TEST(KernelTest, ANeedTheKernelDoesNotProvideIsAProblem) {
  EXPECT_THAT(
      KernelProblemsOf(
          {Guest{.name = "no_nfs",
                 .data = {"@bedrock//test/env:kernel_no_nfs"}}},
          "//t:no_nfs | no_nfs_client | e\n//t:no_nfs | module_nfsv4 | e\n"),
      ElementsAre(
          "row //t:no_nfs | module_nfsv4: @bedrock//test/env:kernel_no_nfs "
          "does not "
          "provide it; fix: drop the row if the test does not need "
          "module_nfsv4, or name in its inputs a kernel that provides it; "
          "see test/qemu/test_needs.txt"));
}

// The default kernel has the NFS client: a test that needs it absent is not
// on it.
TEST(KernelTest, ATestOnTheDefaultKernelCannotNeedWhatOnlyAnotherProvides) {
  EXPECT_THAT(
      KernelProblemsOf({Guest{.name = "plain"}},
                       "//t:plain | no_nfs_client | e\n"),
      ElementsAre(
          "row //t:plain | no_nfs_client: @bedrock//test/env:kernel does not "
          "provide it; fix: drop the row if the test does not need "
          "no_nfs_client, or name in its inputs a kernel that provides it; "
          "see test/qemu/test_needs.txt"));
}

// A test on that kernel with no row for what the kernel is for would be listed
// as fitting any environment.
TEST(KernelTest, ATestOnTheOtherKernelNeedsTheRowOfWhatItAloneProvides) {
  EXPECT_THAT(
      KernelProblemsOf({Guest{.name = "no_nfs",
                              .data = {"@bedrock//test/env:kernel_no_nfs"}}},
                       ""),
      ElementsAre(
          "test //t:no_nfs runs on @bedrock//test/env:kernel_no_nfs, which "
          "provides no_nfs_client that the default kernel does not; "
          "fix: add the row `//t:no_nfs | no_nfs_client | evidence` "
          "to test/qemu/test_needs.txt; see "
          "test/qemu/test_needs.txt"));
}

TEST(KernelTest, ATestThatNamesTwoKernelsIsAProblem) {
  EXPECT_THAT(
      KernelProblemsOf({Guest{.name = "both",
                              .data = {"@bedrock//test/env:kernel",
                                       "@bedrock//test/env:kernel_no_nfs"}}},
                       "//t:both | no_nfs_client | e\n"),
      Contains("test //t:both names two kernels: @bedrock//test/env:kernel and "
               "@bedrock//test/env:kernel_no_nfs; fix: name one kernel in the "
               "test's "
               "inputs, the one it runs on; see test/qemu/test_needs.txt"));
}

// The needs uml_provides.txt lacks: the runner refuses the test, and so does
// this check, before the test runs.
std::vector<std::string> UmlProvidesOf(const std::vector<Guest> &guests,
                                       const std::string &rows_text,
                                       const std::string &provides_text,
                                       const std::string &ext_text = "") {
  std::vector<std::string> problems;
  std::vector<NeedRow> rows = ParseNeedRows(rows_text, &problems);
  EXPECT_THAT(problems, IsEmpty());
  return UmlProblems(dcfs::ReadGuestGraph(Guests(guests)), rows, provides_text,
                     ext_text);
}

TEST(UmlProvidesTest, ARowOfANeedUmlLacksIsAProblem) {
  EXPECT_THAT(
      UmlProvidesOf({UmlGuest()},
                    "//t:a_test_uml | module_dm_delay | e\n"
                    "//t:a_test_uml | scsi | e\n",
                    "# comment\nmodule_dm_delay | CONFIG_DM_DELAY=y\n"),
      ElementsAre(
          "line 2: //t:a_test_uml needs scsi, which UML does not provide "
          "(@bedrock//test/qemu/uml_provides.txt), so uml_runner refuses to "
          "run it; "
          "fix: give the test a QEMU target (no time_travel), or drop the "
          "row if the test does not need scsi"));
}

// virtio_disk_names is a fact of an ext guest alone (uml_ext_provides.txt): a
// plain or a time-travel guest names its disks ubdX, so the runner refuses it.
TEST(UmlProvidesTest, AnExtOnlyNeedIsAProblemOffExtAndNoneOnExt) {
  std::string rows = "//t:a_test_uml | virtio_disk_names | e\n";
  std::string general = "module_dm_delay | CONFIG_DM_DELAY=y\n";
  std::string ext = "virtio_disk_names | vdX\n";
  std::string problem =
      "line 1: //t:a_test_uml needs virtio_disk_names, which UML does not "
      "provide (@bedrock//test/qemu/uml_provides.txt), so uml_runner refuses "
      "to run "
      "it; fix: give the target time_travel = \"ext\", which provides it "
      "(test/qemu/uml_ext_provides.txt), or drop the row if the test does "
      "not need virtio_disk_names";
  EXPECT_THAT(UmlProvidesOf({UmlGuest()}, rows, general, ext),
              ElementsAre(problem));
  Guest plain_time_travel = UmlGuest();
  plain_time_travel.uml_flags = {"--time-travel"};
  EXPECT_THAT(UmlProvidesOf({plain_time_travel}, rows, general, ext),
              ElementsAre(problem));
  Guest ext_guest = UmlGuest();
  ext_guest.uml_flags = {"--time-travel=ext"};
  EXPECT_THAT(UmlProvidesOf({ext_guest}, rows, general, ext), IsEmpty());
}

TEST(UmlProvidesTest, ARealTimeRowOfATimeTravelGuestIsAProblem) {
  Guest guest = UmlGuest();
  guest.uml_flags = {"--time-travel=ext"};
  EXPECT_THAT(
      UmlProvidesOf({guest}, "//t:a_test_uml | real_time | e\n",
                    "real_time | no time travel\n"),
      ElementsAre(
          "line 1: //t:a_test_uml needs real_time, which a guest booted "
          "with time-travel does not provide, so uml_runner refuses to run "
          "it; fix: give the test a QEMU target (no time_travel), or drop "
          "the row if the test does not need real_time"));
}

TEST(UmlProvidesTest, TheRowsOfOtherGuestsAreNotJudgedByUml) {
  Guest qemu = UmlGuest();
  qemu.uml = false;
  qemu.name = "q_test";
  EXPECT_THAT(UmlProvidesOf({UmlGuest(), qemu},
                            "//t:q_test | scsi | e\n"
                            "//t:a_test_uml | module_dm_delay | e\n",
                            "module_dm_delay | CONFIG_DM_DELAY=y\n"),
              IsEmpty());
}

// A UML guest runs on the UML kernel, not on one of
// @bedrock//test/env:kernel's: the needs of the QEMU kernels are not its to
// provide.
TEST(KernelTest, AUmlGuestIsNotOnAQemuKernel) {
  Guest guest = UmlGuest();
  guest.bundle = "ext4_fuse_virtio_blk";
  EXPECT_THAT(KernelProblemsOf({guest}, "//t:a_test_uml | no_nfs_client | e\n"),
              IsEmpty());
}

// With no kernel, nothing is checked: that is a problem, not a pass.
TEST(KernelTest, NoKernelIsAProblem) {
  auto rules = dcfs::ReadGuestGraph(Guests({Guest{.name = "plain"}}));
  EXPECT_THAT(
      Texts(dcfs::NeedKernelProblems(rules, {}, {})),
      ElementsAre("no kernel to check the guest tests against; fix: "
                  "give //tools:test_needs_test the kernels of "
                  "@bedrock//test/env:kernel.bzl in the KERNELS of its env "
                  "(tools/BUILD.bazel); see tools/BUILD.bazel"));
}

// The kernels as the variants' tests see them: the default, an older series
// that lacks one need of it, and the one with no NFS client.
std::vector<dcfs::NeedKernel> ThreeKernels() {
  return {
      {.label = "@bedrock//test/env:kernel",
       .provides = {"aio", "newer", "nfs"}},
      {.label = "@bedrock//test/env:kernel_older", .provides = {"aio", "nfs"}},
      {.label = "@bedrock//test/env:kernel_no_nfs",
       .provides = {"aio", "no_nfs_client"}}};
}

std::vector<std::string> VariantProblemsOf(const std::vector<Guest> &guests,
                                           const std::string &rows_text) {
  auto rules = dcfs::ReadGuestGraph(Guests(guests));
  std::vector<std::string> problems;
  auto rows = ParseNeedRows(rows_text, &problems);
  EXPECT_THAT(problems, IsEmpty());
  return Texts(
      dcfs::NeedVariantProblems(rules, rows, ThreeKernels(), "facts_"));
}

const char kOlder[] = "@bedrock//test/env:kernel_older";

// With no kernel, no variant is checked: that is a problem, not a pass.
TEST(VariantTest, NoKernelIsAProblem) {
  auto rules = dcfs::ReadGuestGraph(Guests({Guest{.name = "facts_a"}}));
  EXPECT_THAT(
      Texts(dcfs::NeedVariantProblems(rules, {}, {}, "facts_")),
      ElementsAre("no kernel to check the variants against; fix: "
                  "give //tools:test_needs_test the kernels of "
                  "@bedrock//test/env:kernel.bzl in the KERNELS of its env "
                  "(tools/BUILD.bazel); see tools/BUILD.bazel"));
}

// A kernel facts test whose needs an older series provides has a variant on
// it, and one that needs more than it provides has none.
TEST(VariantTest, ATestWhoseNeedsAnOlderKernelProvidesHasAVariantOnIt) {
  EXPECT_THAT(
      VariantProblemsOf({Guest{.name = "facts_a"}}, "//t:facts_a | aio | e\n"),
      ElementsAre(
          "test //t:facts_a has no variant //t:facts_a_older on "
          "@bedrock//test/env:kernel_older, which provides its needs; fix: add "
          "the "
          "target //t:facts_a_older: the test itself, with "
          "@bedrock//test/env:kernel_older among its inputs (the suffix is "
          "what "
          "follows @bedrock//test/env:kernel in the kernel's label); see "
          "test/qemu/test_needs.txt"));
}

TEST(VariantTest, ATestIsFineWithItsVariant) {
  EXPECT_THAT(
      VariantProblemsOf({Guest{.name = "facts_a"},
                         Guest{.name = "facts_a_older", .data = {kOlder}}},
                        "//t:facts_a | aio | e\n"
                        "//t:facts_a_older | aio | e\n"),
      IsEmpty());
}

// A need that no kernel provides (kvm: the machine's) is not the kernel's to
// lack, so the older kernel still runs the test and needs a variant of it.
TEST(VariantTest, ANeedNoKernelProvidesDoesNotKeepTheTestOffAKernel) {
  EXPECT_THAT(
      VariantProblemsOf({Guest{.name = "facts_a"}}, "//t:facts_a | kvm | e\n"),
      ElementsAre(
          "test //t:facts_a has no variant //t:facts_a_older on "
          "@bedrock//test/env:kernel_older, which provides its needs; fix: add "
          "the "
          "target //t:facts_a_older: the test itself, with "
          "@bedrock//test/env:kernel_older among its inputs (the suffix is "
          "what "
          "follows @bedrock//test/env:kernel in the kernel's label); see "
          "test/qemu/test_needs.txt"));
  EXPECT_THAT(
      VariantProblemsOf({Guest{.name = "facts_a"},
                         Guest{.name = "facts_a_older", .data = {kOlder}}},
                        "//t:facts_a | kvm | e\n"
                        "//t:facts_a_older | kvm | e\n"),
      IsEmpty());
}

// A rule of the variant's name that is on the default kernel is no variant.
TEST(VariantTest, AVariantOnTheDefaultKernelIsNotOne) {
  EXPECT_THAT(
      VariantProblemsOf(
          {Guest{.name = "facts_a"}, Guest{.name = "facts_a_older"}},
          "//t:facts_a | aio | e\n//t:facts_a_older | aio | e\n"),
      Contains("test //t:facts_a_older is the variant of //t:facts_a on "
               "@bedrock//test/env:kernel_older but runs on another kernel; "
               "fix: make "
               "it name @bedrock//test/env:kernel_older among its inputs and "
               "no other "
               "kernel; see test/qemu/test_needs.txt"));
}

// A variant is the same test: its rows are the test's.
TEST(VariantTest, AVariantWithOtherRowsIsNotTheSameTest) {
  EXPECT_THAT(
      VariantProblemsOf({Guest{.name = "facts_a"},
                         Guest{.name = "facts_a_older", .data = {kOlder}}},
                        "//t:facts_a | aio | e\n"),
      ElementsAre(
          "test //t:facts_a_older has other rows than //t:facts_a: the "
          "variant is the same test; fix: give it the rows of //t:facts_a in "
          "test/qemu/test_needs.txt; see test/qemu/test_needs.txt"));
  EXPECT_THAT(
      VariantProblemsOf({Guest{.name = "facts_a"},
                         Guest{.name = "facts_a_older", .data = {kOlder}}},
                        "//t:facts_a | aio | e\n//t:facts_a_older | aio | e\n"
                        "//t:facts_a_older | kvm | e\n"),
      ElementsAre(
          "test //t:facts_a_older has other rows than //t:facts_a: the "
          "variant is the same test; fix: give it the rows of //t:facts_a in "
          "test/qemu/test_needs.txt; see test/qemu/test_needs.txt"));
}

TEST(VariantTest, ATestThatNeedsWhatTheOlderKernelLacksHasNoVariant) {
  EXPECT_THAT(VariantProblemsOf({Guest{.name = "facts_a"}},
                                "//t:facts_a | newer | e\n"),
              IsEmpty());
}

// The kernel with no NFS client provides what the default does not, so it is
// not a series: no variant on it, and a test that is not of the family has
// none on any.
TEST(VariantTest, OnlyTheFamilyAndOnlySeriesKernelsHaveVariants) {
  EXPECT_THAT(VariantProblemsOf({Guest{.name = "other"}}, ""), IsEmpty());
  EXPECT_THAT(
      VariantProblemsOf({Guest{.name = "facts_a"},
                         Guest{.name = "facts_a_older", .data = {kOlder}}},
                        ""),
      IsEmpty());
}

// The kernels as the series tags see them: the default and the two series
// kernels, named as test/env/kernel.bzl labels them.
std::vector<dcfs::NeedKernel> SeriesKernels() {
  return {{.label = "@bedrock//test/env:kernel", .provides = {}},
          {.label = "@bedrock//test/env:kernel_6_12", .provides = {}},
          {.label = "@bedrock//test/env:kernel_6_12_shrinker", .provides = {}},
          {.label = "@bedrock//test/env:kernel_latest", .provides = {}}};
}

std::vector<std::string> TagProblemsOf(const std::vector<Guest> &guests) {
  return Texts(dcfs::KernelTagProblems(dcfs::ReadGuestGraph(Guests(guests)),
                                       SeriesKernels()));
}

// A rule tagged for a series runs on that series' kernel and no other, whatever
// its name is.
TEST(KernelTagTest, ARuleTaggedForASeriesHasThatKernelAlone) {
  EXPECT_THAT(
      TagProblemsOf({Guest{.name = "a_6_12",
                           .tag = "dcfs-kernel-6-12",
                           .data = {"@bedrock//test/env:kernel_6_12"}},
                     Guest{.name = "b_latest",
                           .tag = "dcfs-kernel-7-3",
                           .data = {"@bedrock//test/env:kernel_latest"}},
                     Guest{.name = "plain"}}),
      IsEmpty());
  // The variant of a test on a flavour of the default kernel is on that
  // flavour of the series' kernel.
  EXPECT_THAT(TagProblemsOf(
                  {Guest{.name = "f_6_12",
                         .tag = "dcfs-kernel-6-12",
                         .data = {"@bedrock//test/env:kernel_6_12_shrinker"}}}),
              IsEmpty());
  EXPECT_THAT(
      TagProblemsOf({Guest{.name = "a_6_12", .tag = "dcfs-kernel-6-12"}}),
      ElementsAre(
          "test //t:a_6_12 is tagged dcfs-kernel-6-12 but names the "
          "kernels [], not @bedrock//test/env:kernel_6_12 alone; fix: give it "
          "@bedrock//test/env:kernel_6_12 as its kernel and no other, or drop "
          "the tag; see test/qemu/kernel_variants.bzl"));
  EXPECT_THAT(
      TagProblemsOf({Guest{.name = "x_one",
                           .tag = "dcfs-kernel-7-3",
                           .data = {"@bedrock//test/env:kernel_6_12"}}}),
      ElementsAre(
          "test //t:x_one is tagged dcfs-kernel-7-3 but names the "
          "kernels [@bedrock//test/env:kernel_6_12], not "
          "@bedrock//test/env:kernel_latest alone; fix: give it "
          "@bedrock//test/env:kernel_latest as its kernel and no other, or "
          "drop the tag; see test/qemu/kernel_variants.bzl"));
  EXPECT_THAT(
      TagProblemsOf({Guest{.name = "y_6_12",
                           .tag = "dcfs-kernel-6-12",
                           .data = {"@bedrock//test/env:kernel_6_12",
                                    "@bedrock//test/env:kernel_latest"}}}),
      ElementsAre(
          "test //t:y_6_12 is tagged dcfs-kernel-6-12 but names the "
          "kernels [@bedrock//test/env:kernel_6_12, "
          "@bedrock//test/env:kernel_latest], not "
          "@bedrock//test/env:kernel_6_12 "
          "alone; fix: give it @bedrock//test/env:kernel_6_12 as its kernel "
          "and no other, or drop the tag; see "
          "test/qemu/kernel_variants.bzl"));
}

// A rule tagged for a series whose name does not end as its variants' do is no
// variant: it is its own base.
TEST(KernelTagTest, ARuleTaggedForASeriesWithAnotherNameIsItsOwnBase) {
  auto rules = dcfs::ReadGuestGraph(
      Guests({Guest{.name = "odd", .tag = "dcfs-kernel-6-12"}}));
  EXPECT_EQ(dcfs::VariantBaseLabel("//t:odd", rules.at("//t:odd")), "//t:odd");
}

std::vector<std::string> SeriesOffProblemsOf(const std::vector<Guest> &guests,
                                             const std::string &list) {
  return Texts(dcfs::KernelSeriesOffProblems(
      dcfs::ReadGuestGraph(Guests(guests)), list));
}

Guest OptedOut(std::string name) {
  return Guest{.name = std::move(name), .tag = "dcfs-kernel-series-off"};
}

// A test that opts out of its variants is a row of the list that only shrinks,
// by its label or by its family, and every row names such a test.
TEST(KernelSeriesOffTest, AnOptOutIsARowAndARowIsAnOptOut) {
  EXPECT_THAT(SeriesOffProblemsOf({OptedOut("a_one"), OptedOut("fam_1"),
                                   OptedOut("fam_2"), Guest{.name = "plain"}},
                                  "# header\n\n//t:a_one\n//t:fam_*\n"),
              IsEmpty());
  EXPECT_THAT(
      SeriesOffProblemsOf({OptedOut("a_one")}, "# none\n"),
      ElementsAre("test //t:a_one opts out of its variants on the series "
                  "kernels (kernel_series) and is no row of "
                  "test/qemu/kernel_series_off.txt; fix: give the test its "
                  "variants, or add the row to the file with a `Grows:` "
                  "trailer that says why it has none; see "
                  "test/qemu/kernel_series_off.txt"));
  EXPECT_THAT(
      SeriesOffProblemsOf({Guest{.name = "plain"}}, "//t:gone_*\n//t:plain\n"),
      ElementsAre("test/qemu/kernel_series_off.txt has the row //t:gone_*, "
                  "which matches no test that opts out of its variants; fix: "
                  "delete the row; see test/qemu/kernel_series_off.txt",
                  "test/qemu/kernel_series_off.txt has the row //t:plain, "
                  "which matches no test that opts out of its variants; fix: "
                  "delete the row; see test/qemu/kernel_series_off.txt"));
}

// A rule that is not a guest test is in neither set.
TEST(FitTest, ARuleThatIsNotAGuestTestIsInNeitherSet) {
  auto rules = dcfs::ReadGuestGraph(
      "<rule class=\"cc_test\" location=\"t:1:1\" name=\"//t:unit\">"
      "</rule>\n");
  EXPECT_THAT(dcfs::FitsAsItIs(rules, {}), IsEmpty());
  EXPECT_THAT(dcfs::WithNeeds(rules, {}), IsEmpty());
}

const absl::btree_set<std::string> &SmallNeeds() {
  static const absl::NoDestructor<absl::btree_set<std::string>> kSmallNeeds(
      {"kvm", "module_xfs"});
  return *kSmallNeeds;
}

const char kSmallTable[] =
    "baseline | CONFIG_EXT4_FS=y | fs/ext4/Kconfig:EXT4_FS\n"
    "kvm | not a kernel option: the host's accelerator | header\n"
    "module_xfs | CONFIG_BLOCK=y CONFIG_XFS_FS=m | fs/xfs/Kconfig:XFS_FS\n";

TEST(KernelConfigTest, ACompleteTablePasses) {
  EXPECT_THAT(KernelConfigProblems(kSmallTable, SmallNeeds()), IsEmpty());
}

TEST(KernelConfigTest, ANeedWithNoRowFails) {
  EXPECT_THAT(
      KernelConfigProblems(kSmallTable, {"kvm", "module_xfs", "smp"}),
      ElementsAre("smp has no row; fix: add `smp | options | source` "
                  "to @bedrock//test/qemu/need_kernel_config.txt (its header "
                  "gives the form)"));
}

TEST(KernelConfigTest, ARowForAnUnknownNeedFails) {
  EXPECT_THAT(
      KernelConfigProblems(absl::StrCat(kSmallTable, "zzz | CONFIG_A=y | s\n"),
                           SmallNeeds()),
      ElementsAre("zzz is not a need; fix: delete its row from "
                  "@bedrock//test/qemu/need_kernel_config.txt, or add it to "
                  "NeedVocabulary in tools/test_needs_vocabulary.cc"));
}

// A table the parser rejects is a problem here, whatever the vocabulary.
TEST(KernelConfigTest, ATableThatDoesNotParseIsAProblem) {
  EXPECT_THAT(KernelConfigProblems("kvm | not a kernel option: host | h\n",
                                   SmallNeeds()),
              ElementsAre(::testing::HasSubstr("baseline")));
}

// A test that needs a second CPU does not fit anywhere: unlike cpus_faster,
// which is no need, second_cpu is one.
TEST(FitTest, ATestThatNeedsASecondCpuDoesNotFit) {
  auto rules =
      dcfs::ReadGuestGraph(Guests({Guest{.name = "second", .cpus = 2},
                                   Guest{.name = "faster", .cpus = 2}}));
  std::vector<std::string> problems;
  auto rows = ParseNeedRows(
      "//t:faster | cpus_faster | x\n"
      "//t:second | second_cpu | y\n",
      &problems);
  EXPECT_THAT(dcfs::FitsAsItIs(rules, rows),
              ::testing::ElementsAre("//t:faster"));
  EXPECT_THAT(dcfs::WithNeeds(rules, rows),
              ::testing::ElementsAre("//t:second"));
}

class ManualSuiteTest : public ::testing::Test {
 protected:
  void SetUp() override {
    root_ = fs::path(dcfs::RequiredVariable("TEST_TMPDIR")) /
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

TEST_F(ManualSuiteTest, TheStyleCallMayFollowTheSuite) {
  EXPECT_THAT(Check(absl::StrCat(kCall, "\nstyle_findings_here()\n")),
              IsEmpty());
  EXPECT_THAT(Check(absl::StrCat(kCall, "\nstyle_findings_here()\n",
                                 "qemu_test(name = \"late\")\n")),
              SizeIs(1));
}

TEST_F(ManualSuiteTest, ATargetAfterTheCallFails) {
  EXPECT_THAT(
      Check(absl::StrCat(kCall, "\nqemu_cc_test(name = \"late\")\n")),
      ElementsAre(
          "p/BUILD.bazel: a target is declared after "
          "manual_guest_tests_suite, which would miss it; fix: move the "
          "call after every target of the BUILD file; only "
          "style_findings_here() may follow it"));
  EXPECT_THAT(Check(absl::StrCat(kCall,
                                 "\n[\n    qemu_test(name = x)\n"
                                 "    for x in []\n]\n")),
              SizeIs(1));
}

TEST_F(ManualSuiteTest, ACallEndsWhereItsParenthesesCloseNotAtALineOfItsOwn) {
  EXPECT_THAT(
      Check("manual_guest_tests_suite(name = \"every_manual_test\")\n"
            "qemu_test(name = \"late\")\n"),
      ElementsAre(
          "p/BUILD.bazel: a target is declared after "
          "manual_guest_tests_suite, which would miss it; fix: move the "
          "call after every target of the BUILD file; only "
          "style_findings_here() may follow it"));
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
  EXPECT_THAT(
      Check("qemu_test(name = \"a\")\n"),
      ElementsAre(
          "p/BUILD.bazel does not call manual_guest_tests_suite; fix: add "
          "a call with name and visibility after every target of the BUILD "
          "file; only style_findings_here() may follow it (see "
          "test/qemu/manual_tests.bzl)"));
}

TEST_F(ManualSuiteTest, ATwoCallsFail) {
  EXPECT_THAT(
      Check(absl::StrCat(kCall, kCall)),
      ElementsAre(
          "p/BUILD.bazel calls manual_guest_tests_suite more than once; "
          "fix: keep one call, after every target of the BUILD file; only "
          "style_findings_here() may follow it (see "
          "test/qemu/manual_tests.bzl)"));
}

TEST_F(ManualSuiteTest, AMissingBuildFileIsAProblem) {
  EXPECT_THAT(ManualSuiteProblems(root_, {"gone"}),
              ElementsAre("gone/BUILD.bazel does not exist"));
}

std::string Slurp(std::string_view variable) {
  std::ifstream in(dcfs::RequiredVariable(variable));
  EXPECT_TRUE(in.is_open()) << variable;
  std::stringstream text;
  text << in.rdbuf();
  return text.str();
}

// The suite's tests directory of the real tree: the one that holds
// generic/650, among the scripts the target gives the test.
fs::path XfstestsTests() {
  std::optional<std::string> scripts = dcfs::TestVariable("XFSTESTS_SCRIPTS");
  if (!scripts.has_value()) return {};
  for (std::string_view path : absl::StrSplit(*scripts, ' ')) {
    if (absl::EndsWith(path, "/tests/generic/650")) {
      return fs::path(path).parent_path().parent_path();
    }
  }
  return {};
}

// The graphs name no checkout (row F1580): a query's XML holds each rule's
// location and, as generator_location, the absolute path of the BUILD file
// of the macro call, so a test that read it would have its lane in its cache
// key. The build cuts the first out and the second down to the file's name
// and line, which is what ReadGuestGraph's readers compare.
// The file is bazel-bin/tools/test_graph, so it keeps the name of the query.
TEST(GraphFilesTest, TheTestGraphKeepsItsPath) {
  EXPECT_THAT(dcfs::RequiredVariable("TEST_GRAPH"),
              testing::EndsWith("tools/test_graph"));
}

TEST(GraphFilesTest, NameNoCheckout) {
  std::string xml = Slurp("TEST_GRAPH");
  // By position: a failed matcher would print the whole file.
  EXPECT_EQ(xml.find(" location=\""), std::string::npos)
      << "a rule's location names the checkout; fix: GRAPH_WITHOUT_CHECKOUT "
         "in tools/BUILD.bazel must drop it";
  EXPECT_EQ(xml.find("name=\"generator_location\" value=\"/"),
            std::string::npos)
      << "a generator_location is absolute; fix: GRAPH_WITHOUT_CHECKOUT in "
         "tools/BUILD.bazel must cut it to the BUILD file's name and line";
  EXPECT_NE(xml.find("name=\"generator_location\" value=\"BUILD"),
            std::string::npos)
      << "no generator_location names a BUILD file; fix: "
         "GRAPH_WITHOUT_CHECKOUT in tools/BUILD.bazel must keep the name and "
         "line";
}

// The graph holds the manual tests: its query names each package's
// every_manual_test beside every_test (row F1585: for a while they were in it
// only because a test of //tools read a second graph of them).
TEST(GraphFilesTest, HoldsTheManualTests) {
  std::string xml = Slurp("TEST_GRAPH");
  for (std::string_view label :
       {"//test/qemu:every_manual_test", "//test/qemu:bench_full_test"}) {
    EXPECT_NE(xml.find(absl::StrCat(" name=\"", label, "\"")),
              std::string::npos)
        << label
        << " is not in the test graph; fix: its package must be in "
           "tools/test_roots.bzl and the test_graph query must reach "
           "it";
  }
}

// The rules of the real tree. The graph is 22 MB: reading it for each case
// was 14 s of this test's 27 (2026-12-23), and no case changes it.
const absl::btree_map<std::string, GuestRule> &RealRules() {
  static const absl::NoDestructor<absl::btree_map<std::string, GuestRule>>
      kRules(dcfs::ReadGuestGraph(Slurp("TEST_GRAPH")));
  return *kRules;
}

class RealTreeTest : public ::testing::Test {
 protected:
  void SetUp() override {
    // The root of the runfiles, where Bazel declared the tree's files; not
    // canonical, which would leave them for the real checkout.
    std::optional<std::string> anchor = dcfs::TestVariable("TREE_ANCHOR");
    if (!anchor.has_value()) FAIL() << "TREE_ANCHOR is not set";
    root_ = fs::absolute(*anchor).parent_path();
  }

  fs::path root_;
  const absl::btree_map<std::string, GuestRule> &rules_ = RealRules();
};

TEST_F(RealTreeTest, TheNeedsFileMatchesTheTree) {
  EXPECT_THAT(Problems(rules_, Slurp("TEST_NEEDS"), root_, XfstestsTests()),
              IsEmpty());
}

// The needs a kernel provides: those of the file of `need | why` rows that
// qemu_kernel (@bedrock//third_party/linux/qemu_kernel.bzl) builds its
// configuration from, which @bedrock//test/env:kernel_provides and the
// :kernel_NAME_provides of the other kernels name next to them, so that a
// kernel and its needs change together.
absl::btree_set<std::string> ProvidedBy(std::string_view file) {
  absl::btree_set<std::string> provided;
  absl::StatusOr<std::string> text = dcfs::ReadFileToString(file);
  EXPECT_THAT(text, absl_testing::IsOk()) << file;
  for (std::string_view line : absl::StrSplit(text.value_or(""), '\n')) {
    if (line.empty() || line.front() == '#') continue;
    provided.insert(std::string(line.substr(0, line.find(" | "))));
  }
  return provided;
}

// The kernels of the real tree, the default first: //test/env/kernel.bzl's
// list, which tools/BUILD.bazel passes as `label=file` words, so that every
// kernel is paired with its file of needs by the one list.
std::vector<dcfs::NeedKernel> RealKernels() {
  std::vector<dcfs::NeedKernel> kernels;
  std::string list = dcfs::RequiredVariable("KERNELS");
  for (std::string_view word : absl::StrSplit(list, ' ')) {
    std::pair<std::string, std::string> pair =
        absl::StrSplit(word, absl::MaxSplits('=', 1));
    kernels.push_back(
        {.label = pair.first, .provides = ProvidedBy(pair.second)});
  }
  return kernels;
}

// Every kernel has its needs file, and the default is the first.
TEST_F(RealTreeTest, EveryKernelOfTheListHasItsNeeds) {
  std::vector<dcfs::NeedKernel> kernels = RealKernels();
  ASSERT_GE(kernels.size(), 3u);
  EXPECT_EQ(kernels.front().label, "@bedrock//test/env:kernel");
  std::vector<std::string> labels;
  for (const dcfs::NeedKernel &kernel : kernels) {
    EXPECT_FALSE(kernel.provides.empty()) << kernel.label;
    labels.push_back(kernel.label);
  }
  EXPECT_THAT(labels,
              ::testing::IsSupersetOf({"@bedrock//test/env:kernel_6_12",
                                       "@bedrock//test/env:kernel_latest",
                                       "@bedrock//test/env:kernel_no_nfs"}));
}

// The kernel facts are what differs between kernels: each has a variant on
// every series kernel that provides its needs (kernel_facts_test.bzl).
TEST_F(RealTreeTest, EveryKernelFactsTestHasAVariantOnEverySeriesItCanRunOn) {
  std::vector<std::string> problems;
  std::vector<dcfs::NeedRow> rows =
      ParseNeedRows(Slurp("TEST_NEEDS"), &problems);
  ASSERT_THAT(problems, IsEmpty());
  std::vector<dcfs::NeedKernel> kernels = RealKernels();
  std::erase_if(kernels, [](const dcfs::NeedKernel &kernel) {
    return kernel.label == "@bedrock//test/env:kernel_6_12";
  });
  EXPECT_THAT(dcfs::NeedVariantProblems(rules_, rows, kernels, "kernel_facts_"),
              IsEmpty());
  EXPECT_TRUE(rules_.contains("//test/qemu:kernel_facts_test_ext4_latest"));
  std::vector<std::string> labels;
  for (const auto &[label, rule] : rules_) {
    if (absl::EndsWith(label, "_6_12") && dcfs::IsGuestTest(rule)) {
      labels.push_back(label);
    }
  }
  EXPECT_THAT(labels, ElementsAre("//test/qemu:fault_shutdown_test_ext4_6_12",
                                  "//test/qemu:source_id_map_test_6_12"));
}

// A rule of the real tree that is tagged for a series kernel has that series'
// kernel image among its inputs and no other: the tag is what CI selects it
// by, so one on the wrong image would pin the wrong kernel.
TEST_F(RealTreeTest, EveryRuleTaggedForASeriesRunsOnThatKernel) {
  EXPECT_THAT(Texts(dcfs::KernelTagProblems(rules_, RealKernels())), IsEmpty());
}

// A test that opts out of its kernel variants (`kernel_series = "reason"`) is
// in test/qemu/kernel_series_off.txt, which only shrinks, so that the opt-out
// is no free way around NOT_ON and its list.
TEST_F(RealTreeTest, EveryKernelSeriesOptOutIsInTheListThatOnlyShrinks) {
  EXPECT_THAT(
      Texts(dcfs::KernelSeriesOffProblems(rules_, Slurp("KERNEL_SERIES_OFF"))),
      IsEmpty());
}

// Every guest test runs on a kernel that provides the needs of its rows: a
// test whose kernel (qemu_cc_test's `kernel`) lacks one would fail only when
// it runs, and a test on the kernel with no NFS has the row that says so.
TEST_F(RealTreeTest, EveryGuestTestRunsOnAKernelThatProvidesItsNeeds) {
  std::vector<std::string> problems;
  std::vector<dcfs::NeedRow> rows = dcfs::WithVariantRows(
      rules_, ParseNeedRows(Slurp("TEST_NEEDS"), &problems));
  ASSERT_THAT(problems, IsEmpty());
  EXPECT_THAT(Texts(dcfs::NeedKernelProblems(rules_, rows, RealKernels())),
              IsEmpty());
  // The test the kernel with no NFS is for is on it, and declares why.
  EXPECT_THAT(rules_.at("//tools/base:nfs_stock_trace_no_client_test").inputs,
              Contains("@bedrock//test/env:kernel_no_nfs"));
}

// A guest with no QEMU target is a guest test under the label of its UML
// target; one with a QEMU target is the QEMU target's, not a second test.
TEST_F(RealTreeTest, TheTimeTravelGuestsAreGuestTestsUnderTheirOwnLabel) {
  for (std::string label :
       {"//test/qemu:cancel_test_uml", "//test/qemu:idle_long_test_uml",
        "//test/qemu:pjdfstest_chown_test_ext4_uml"}) {
    ASSERT_TRUE(rules_.contains(label)) << label;
    EXPECT_TRUE(dcfs::IsGuestTest(rules_.at(label))) << label;
  }
  for (std::string label :
       {"//test/qemu:xfstests_slow_generic_089_test_ext4_uml"}) {
    ASSERT_TRUE(rules_.contains(label)) << label;
    EXPECT_FALSE(dcfs::IsGuestTest(rules_.at(label))) << label;
  }
}

// What uml_runner would refuse at run time, found by the check: every row of
// a guest that has only a UML target is of a need UML provides.
TEST_F(RealTreeTest, EveryTimeTravelGuestNeedsOnlyWhatUmlProvides) {
  std::vector<std::string> problems;
  std::vector<NeedRow> rows = ParseNeedRows(Slurp("TEST_NEEDS"), &problems);
  ASSERT_THAT(problems, IsEmpty());
  EXPECT_THAT(UmlProblems(rules_, rows, Slurp("UML_PROVIDES"),
                          Slurp("UML_EXT_PROVIDES")),
              IsEmpty());
}

// CI's test driver tells by the tags which tests to keep off BuildBuddy's
// executors: a guest without one would run there, many times slower.
TEST_F(RealTreeTest, EveryGuestHasATagOfTheTestDriver) {
  int guests = 0;
  for (const auto &[label, rule] : rules_) {
    if (!dcfs::IsGuestTest(rule)) continue;
    ++guests;
    EXPECT_TRUE(absl::c_any_of(dcfs::kCiGuestTags, [&rule](auto tag) {
      return absl::c_linear_search(rule.tags, tag);
    })) << label;
  }
  EXPECT_GT(guests, kFewGuests);
}

TEST_F(RealTreeTest, TheTlaTraceTestsAreGuestTests) {
  for (std::string label :
       {"//dcfs:dir_cache_fs_trace_a_test", "//test/qemu:trace_create_test"}) {
    ASSERT_TRUE(rules_.contains(label)) << label;
    EXPECT_TRUE(dcfs::IsGuestTest(rules_.at(label))) << label;
  }
}

// Every package that defines tests (tools/test_scope_test makes that the list
// TEST_ROOT_PACKAGES) ends its BUILD.bazel with the manual suite, so a manual
// guest test in any of them is in //tools:test_graph. A genquery cannot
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

// guest_margin_test reads the guests declared above its call
// (test/qemu/guest_margin.bzl): one declared after it would go unchecked, so
// every e2e guest of the package must be a row of its table. A trace test has
// an image of its own, which the table leaves out, as the macro does.
TEST_F(RealTreeTest, EveryE2eGuestOfTestQemuIsInTheGuestMarginTable) {
  absl::btree_set<std::string> table;
  for (std::string_view line :
       absl::StrSplit(Slurp("GUEST_MARGIN_TABLE"), '\n', absl::SkipEmpty())) {
    table.insert(std::string(*absl::StrSplit(line, '\t').begin()));
  }
  ASSERT_GT(table.size(), 100u);
  int guests = 0;
  for (const auto &[label, rule] : rules_) {
    if (!absl::StartsWith(label, "//test/qemu:") || !dcfs::IsGuestTest(rule) ||
        !absl::c_linear_search(rule.tags, "e2e")) {
      continue;
    }
    if (rule.kind == "_tla_trace_test") continue;
    // A kernel variant boots its base's image and archives: no row of its own.
    if (absl::c_linear_search(rule.tags, "dcfs-kernel-6-12") ||
        absl::c_linear_search(rule.tags, "dcfs-kernel-7-3")) {
      continue;
    }
    ++guests;
    EXPECT_TRUE(table.contains(label))
        << label << " is not in guest_margin_test's table: declare it above "
        << "the guest_margin_test call in test/qemu/BUILD.bazel";
  }
  EXPECT_GT(guests, kFewGuests);
}

// A test tagged manual is in no test_suite a wildcard expands, so the graph of
// every_test leaves it out: it has a graph of its own.
TEST_F(RealTreeTest, TheManualGuestTestsAreInTheGraph) {
  for (std::string label :
       {"//test/qemu:bench_write_test", "//test/qemu:stress_random_test_ext4",
        "//test/qemu:xfstests_slow_1_test_ext4"}) {
    ASSERT_TRUE(rules_.contains(label)) << label;
    EXPECT_TRUE(dcfs::IsGuestTest(rules_.at(label))) << label;
  }
}

// A trace test has no binary of its own generator, so its own files come from
// its initramfs: the source of the test it packs.
TEST_F(RealTreeTest, TheOwnFilesOfTheTlaTraceTestsAreRead) {
  EXPECT_THAT(
      dcfs::GuestOwnFiles("//dcfs:dir_cache_fs_trace_a_test", rules_, root_),
      ::testing::Contains("//dcfs:dir_cache_fs_test.cc"));
  EXPECT_THAT(
      dcfs::GuestOwnFiles("//test/qemu:trace_create_test", rules_, root_),
      ::testing::Contains("//test/qemu:guest/create_test.cc"));
}

// The UML targets of a list comprehension (`..._test_bin` is the binary of
// `..._test_uml`) own the source of that binary, so the rows are derived from
// it.
TEST_F(RealTreeTest, TheOwnFilesOfAComprehensionUmlTargetAreRead) {
  EXPECT_THAT(
      dcfs::GuestOwnFiles("//test/qemu:nfs_test_btrfs_uml", rules_, root_),
      ::testing::Contains("//test/qemu:guest/nfs_test.cc"));
}

// Every need of the file has a row of the table, which `baseline` joins.
TEST_F(RealTreeTest, TheKernelConfigTableCoversTheNeeds) {
  std::vector<std::string> problems;
  absl::btree_set<std::string> used;
  for (const NeedRow &row : ParseNeedRows(Slurp("TEST_NEEDS"), &problems)) {
    used.insert(row.need);
  }
  ASSERT_THAT(problems, IsEmpty());
  std::string table = Slurp("NEED_KERNEL_CONFIG");
  EXPECT_THAT(KernelConfigProblems(table, NeedVocabulary()), IsEmpty());
  EXPECT_THAT(
      KernelConfigProblems(table, used),
      ::testing::Not(::testing::Contains(::testing::HasSubstr("has no row"))));
  EXPECT_THAT(NeedVocabulary(), ::testing::IsSupersetOf(used));
}

// //tools:guest_tests_without_needs.txt, as the genrule made it, against the
// graphs and the needs file read here by other means: a guest test is in it
// exactly when it has no row of a need.
TEST_F(RealTreeTest, TheGeneratedFitFileHoldsTheGuestTestsWithNoNeeds) {
  std::vector<std::string> problems;
  absl::btree_set<std::string> needy;
  for (const NeedRow &row : dcfs::WithVariantRows(
           rules_, ParseNeedRows(Slurp("TEST_NEEDS"), &problems))) {
    if (row.need != "cpus_faster") needy.insert(row.label);
  }
  ASSERT_THAT(problems, IsEmpty());
  std::vector<std::string> lines =
      absl::StrSplit(absl::StripSuffix(Slurp("FIT_FILE"), "\n"), '\n');
  ASSERT_THAT(lines, ::testing::Not(::testing::Contains("")));
  EXPECT_TRUE(absl::c_is_sorted(lines));
  EXPECT_TRUE(absl::c_adjacent_find(lines) == lines.end())
      << "a label is listed twice";
  absl::btree_set<std::string> fit(lines.begin(), lines.end());
  for (const std::string &label : fit) {
    ASSERT_TRUE(rules_.contains(label)) << label << " is not in the graphs";
    EXPECT_TRUE(dcfs::IsGuestTest(rules_.at(label))) << label;
    EXPECT_FALSE(needy.contains(label)) << label << " has a need";
  }
  for (const auto &[label, rule] : rules_) {
    if (dcfs::IsGuestTest(rule) && !needy.contains(label)) {
      EXPECT_TRUE(fit.contains(label)) << label << " has no need: not listed";
    }
  }
  EXPECT_THAT(fit, ::testing::Contains("//dcfs:syscalls_test"));
  EXPECT_THAT(fit,
              ::testing::Not(::testing::Contains("//test/qemu:boot_test")));
}

// The tool that writes the file refuses an input that is missing or empty,
// instead of writing an empty list that looks like a result.
TEST_F(RealTreeTest, TheFitToolRefusesAMissingOrEmptyInput) {
  std::optional<std::string> tool = dcfs::TestVariable("TEST_NEEDS_FIT");
  if (!tool.has_value()) FAIL() << "TEST_NEEDS_FIT is not set";
  fs::path dir = fs::path(dcfs::RequiredVariable("TEST_TMPDIR")) / "fit_tool";
  fs::create_directories(dir);
  // Small inputs: the tool reads and parses each one on every run.
  std::vector<std::string> inputs = {Guests({Guest{.name = "a"}}),
                                     "# no rows\n"};
  // The tool's wait status; the tool is given no more than the two inputs
  // (one removed if `missing` names it) and the output.
  auto run = [&](const std::vector<std::string> &contents, int missing) -> int {
    std::vector<std::string> argv = {*tool};
    for (int i = 0; i < kFitInputs; ++i) {
      fs::path file = dir / absl::StrCat("in", i);
      fs::remove(file);
      if (i != missing) std::ofstream(file) << contents[static_cast<size_t>(i)];
      argv.push_back(file.string());
    }
    argv.push_back((dir / "out").string());
    absl::StatusOr<dcfs::ProgramRun> result =
        dcfs::RunProgram(*tool, argv, dcfs::Capture::kOutput);
    if (!result.ok()) {
      ADD_FAILURE() << result.status();
      return -1;
    }
    return result->wait_status;
  };
  EXPECT_EQ(run(inputs, -1), 0);
  // Too few arguments: the usage line and exit status 2.
  absl::StatusOr<dcfs::ProgramRun> usage = dcfs::RunProgram(
      *tool, std::vector<std::string>{*tool}, dcfs::Capture::kOutput);
  ASSERT_THAT(usage, absl_testing::IsOk());
  EXPECT_TRUE(WIFEXITED(usage->wait_status));
  EXPECT_EQ(WEXITSTATUS(usage->wait_status), 2);
  EXPECT_THAT(usage->output, ::testing::HasSubstr("usage: test_needs_fit"));
  for (int i = 0; i < kFitInputs; ++i) {
    std::vector<std::string> empty = inputs;
    empty[static_cast<size_t>(i)] = "";
    EXPECT_NE(run(empty, -1), 0) << "input " << i << " empty";
    EXPECT_NE(run(inputs, i), 0) << "input " << i << " missing";
  }
}

// The options of each row of the table: need -> options.
absl::btree_map<std::string, absl::btree_set<std::string>> OptionsOf(
    const std::string &table) {
  absl::btree_map<std::string, absl::btree_set<std::string>> options;
  absl::StatusOr<dcfs::NeedFragmentTable> parsed =
      dcfs::ParseNeedFragmentTable(table);
  if (!parsed.ok()) {
    ADD_FAILURE() << parsed.status();
    return options;
  }
  for (const auto &[need, settings] : *parsed) {
    options[need];
    for (const dcfs::NeedFragmentSetting &setting : settings) {
      options[need].insert(
          absl::StrCat(setting.name, "=", std::string(1, setting.value)));
    }
  }
  return options;
}

// The needs that a kernel option provides are in the vocabulary, with the
// options their tests rely on.
TEST_F(RealTreeTest, TheOptionNeedsAreInTheVocabularyAndTheTable) {
  EXPECT_THAT(NeedVocabulary(),
              ::testing::IsSupersetOf({"unicode", "fscrypt", "quota", "aio",
                                       "fuse_io_uring", "rseq", "compaction"}));
  auto options = OptionsOf(Slurp("NEED_KERNEL_CONFIG"));
  EXPECT_THAT(options.at("unicode"), ElementsAre("CONFIG_UNICODE=y"));
  EXPECT_THAT(options.at("fscrypt"), ElementsAre("CONFIG_FS_ENCRYPTION=y"));
  EXPECT_THAT(options.at("quota"),
              ::testing::IsSupersetOf({"CONFIG_QUOTA=y", "CONFIG_QFMT_V2=y",
                                       "CONFIG_XFS_QUOTA=y"}));
  EXPECT_THAT(options.at("aio"), ElementsAre("CONFIG_AIO=y"));
  EXPECT_THAT(options.at("compaction"), ElementsAre("CONFIG_COMPACTION=y"));
  EXPECT_THAT(NeedVocabulary(), ::testing::Contains("thp"));
  EXPECT_THAT(options.at("thp"),
              ElementsAre("CONFIG_HUGETLBFS=y", "CONFIG_TRANSPARENT_HUGEPAGE=y",
                          "CONFIG_TRANSPARENT_HUGEPAGE_MADVISE=y"));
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
  absl::btree_set<std::pair<std::string, std::string>> declared;
  for (const NeedRow &row : ParseNeedRows(Slurp("TEST_NEEDS"), &problems)) {
    declared.emplace(row.label, row.need);
  }
  for (std::string label :
       {"//test/qemu:copy_test_ext4", "//test/qemu:casefold_tune_oops_test"}) {
    EXPECT_TRUE(declared.contains({label, "unicode"}))
        << label << " lacks its option need unicode; fix: add the row `"
        << label << " | unicode | evidence` to test/qemu/test_needs.txt";
  }
  EXPECT_TRUE(
      declared.contains({"//test/qemu:lifecycle_test", "fuse_io_uring"}))
      << "lifecycle_test lacks its option need fuse_io_uring; fix: add the "
         "row `//test/qemu:lifecycle_test | fuse_io_uring | evidence` to "
         "test/qemu/test_needs.txt";
}

// Positive control: the derivation finds what the file is for, so a clean
// run above is not a check that sees nothing.
//
// tcg_boot_test reads the accelerator switches and sets
// DCFS_FORCE_TCG, which shows no kvm need, so its rule is judged here as
// if its target did not set it.
TEST_F(RealTreeTest, WithNoRowsItFindsTheNeeds) {
  absl::btree_map<std::string, GuestRule> without_env = rules_;
  without_env.at("//test/qemu:tcg_boot_test")
      .env_names.erase(std::string(dcfs::kGuestForceTcg));
  EXPECT_THAT(
      Problems(without_env, "", root_, XfstestsTests()),
      ::testing::IsSupersetOf(
          {::testing::HasSubstr("//test/qemu:tcg_boot_test lacks need kvm"),
           ::testing::HasSubstr("//test/qemu:nfs_acl_test lacks need tracefs"),
           ::testing::HasSubstr(
               "//test/qemu:cancel_test_uml lacks need module_dm_delay"),
           ::testing::HasSubstr("//test/qemu:bench_full_test has 2 CPUs"),
           // A helper that is handed the disk's name apart from the sysfs
           // path hides that the test names a disk by its kernel name: the
           // path literal says it.
           ::testing::HasSubstr(
               "//dcfs:backing_test lacks need virtio_disk_names")}));
}

}  // namespace
