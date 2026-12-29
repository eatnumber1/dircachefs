// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
#include "tools/guest_test_graph.h"

#include <cstddef>
#include <filesystem>
#include <fstream>
#include <iterator>
#include <memory>
#include <optional>
#include <regex>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

#include "absl/algorithm/container.h"
#include "absl/base/no_destructor.h"
#include "absl/container/btree_map.h"
#include "absl/container/btree_set.h"
#include "absl/strings/ascii.h"
#include "absl/strings/match.h"
#include "absl/strings/numbers.h"
#include "absl/strings/str_cat.h"
#include "absl/strings/str_replace.h"
#include "absl/strings/str_split.h"
#include "absl/strings/strip.h"
#include "bedrock/testonly/files.h"

namespace dcfs {

namespace fs = std::filesystem;

const std::vector<GuestSwitch> &GuestSwitches() {
  static const absl::NoDestructor<std::vector<GuestSwitch>> kSwitches(
      std::vector<GuestSwitch>{
          {.name = "DCFS_FORCE_TCG", .words = {"DCFS_FORCE_TCG"}},
          {.name = "DCFS_ACCEL", .words = {"DCFS_ACCEL"}},
          {.name = "dcfs_accel= on the kernel command line",
           .words = {"dcfs_accel"}},
          {.name = "/dev/kvm", .words = {"/dev/kvm"}},
          {.name = "run_qemu's \"using tcg\" line",
           .words = {"using tcg"},
           // It looks in the logs of CI's other tests, not in its own guest's.
           .except_in = "tools/ci_test_logs.cc"},
          {.name = "the CPUID hypervisor signature",
           .words = {"HypervisorSignature"}},
          {.name = "the CPUID hypervisor signature", .words = {"__cpuid"}},
          {.name = "the CPUID hypervisor signature", .words = {"<cpuid.h>"}},
          // An inline asm `cpuid` reads it as __cpuid does.
          {.name = "the CPUID hypervisor signature", .words = {"\"cpuid\""}},
          {.name = "the CPUID hypervisor signature", .words = {"KVMKVMKVM"}},
          {.name = "the CPUID hypervisor signature", .words = {"TCGTCG"}},
          {.name = "the hypervisor flag of /proc/cpuinfo",
           .words = {"cpuinfo", "hypervisor"}},
      });
  return *kSwitches;
}

namespace {

// The text of the first attribute `key="..."` of an XML line, unescaped.
std::string Attribute(std::string_view line, std::string_view key) {
  std::string open = absl::StrCat(key, "=\"");
  size_t start = line.find(open);
  if (start == std::string_view::npos) return "";
  size_t from = start + open.size();
  size_t end = line.find('"', from);
  return absl::StrReplaceAll(
      line.substr(from, end - from),
      {{"&quot;", "\""}, {"&lt;", "<"}, {"&gt;", ">"}, {"&amp;", "&"}});
}

}  // namespace

namespace {

// The list of a rule that the XML list `name` fills, or null for a list the
// graph does not keep.
std::vector<std::string> *ListNamed(GuestRule *rule, std::string_view name) {
  if (name == "srcs") return &rule->srcs;
  if (name == "hdrs") return &rule->hdrs;
  if (name == "deps") return &rule->deps;
  if (name == "implementation_deps") return &rule->implementation_deps;
  if (name == "data") return &rule->data;
  if (name == "args" || name == "arguments") return &rule->args;
  if (name == "tags") return &rule->tags;
  return nullptr;
}

// Reads the XML of `bazel query --output=xml` a line at a time.
class GraphReader {
 public:
  // One line, as it is stripped of its whitespace.
  void Read(std::string_view line) {
    if (absl::StartsWith(line, "<rule ")) {
      StartRule(line);
    } else if (rule_ != nullptr && absl::StartsWith(line, "<rule-input ")) {
      rule_->inputs.push_back(Attribute(line, " name"));
    } else if (line == "</rule>") {
      EndRule();
    } else if (rule_ != nullptr && !ReadScope(line)) {
      ReadAttribute(line);
    }
    if (rule_ != nullptr) absl::StrAppend(&rule_->xml, line, "\n");
  }

  absl::btree_map<std::string, GuestRule> Take() { return std::move(rules_); }

 private:
  void StartRule(std::string_view line) {
    // The same rule in two graphs (their deps overlap) is read once: the
    // first is kept.
    std::string name = Attribute(line, " name");
    // The rule is read into current_ and moved into the table at its end:
    // an address of an element of a btree_map is not kept.
    current_ = GuestRule();
    rule_ = &current_;
    rule_->name = name;
    rule_->kind = Attribute(line, "class");
  }

  // A rule that is in the table already is dropped (rules_.emplace keeps the
  // first).
  void EndRule() {
    std::string name = current_.name;
    rules_.emplace(std::move(name), std::move(current_));
    rule_ = nullptr;
  }

  // The lines that open or close a list or the environment, and the pairs in
  // the environment; whether the line was one.
  bool ReadScope(std::string_view line) {
    if (absl::StartsWith(line, "<list ") && !absl::EndsWith(line, "/>")) {
      list_ = Attribute(line, "name");
    } else if (line == "</list>") {
      list_.clear();
    } else if (absl::StartsWith(line, "<dict name=\"env\"")) {
      in_env_ = !absl::EndsWith(line, "/>");
    } else if (line == "</dict>") {
      in_env_ = false;
    } else if (in_env_ && line == "<pair>") {
      key_next_ = true;
    } else if (in_env_ && absl::StartsWith(line, "<string ")) {
      if (key_next_) {
        rule_->env_names.insert(Attribute(line, "value"));
      } else {
        rule_->env_values.push_back(Attribute(line, "value"));
      }
      key_next_ = false;
    } else {
      return false;
    }
    return true;
  }

  void ReadAttribute(std::string_view line) {
    if (line == R"(<boolean name="local" value="true"/>)") {
      // `local = True` has the effect of the tag, and counts as it.
      if (!absl::c_linear_search(rule_->tags, "local")) {
        rule_->tags.emplace_back("local");
      }
    } else if (line == R"(<boolean name="unit" value="true"/>)") {
      rule_->unit = true;
    } else if (!ReadNamedAttribute(line)) {
      ReadListItem(line);
    }
  }

  // An attribute that has a name of its own; whether the line was one.
  bool ReadNamedAttribute(std::string_view line) {
    if (absl::StartsWith(line, "<label name=\"modules\"")) {
      rule_->modules = Attribute(line, "value");
    } else if (absl::StartsWith(line, "<label name=\"actual\"")) {
      rule_->actual = Attribute(line, "value");
    } else if (absl::StartsWith(line, "<label name=\"initramfs\"")) {
      rule_->initramfs = Attribute(line, "value");
    } else if (absl::StartsWith(line, "<string name=\"timeout\"")) {
      rule_->timeout = Attribute(line, "value");
    } else if (absl::StartsWith(line, "<string name=\"guest_script\"")) {
      rule_->guest_script = Attribute(line, "value");
    } else if (absl::StartsWith(line, "<string name=\"cmd\"")) {
      rule_->cmd = Attribute(line, "value");
    } else if (absl::StartsWith(line, "<string name=\"generator_name\"")) {
      rule_->generator = Attribute(line, "value");
    } else if (absl::StartsWith(line, "<string name=\"generator_location\"")) {
      rule_->location = Attribute(line, "value");
    } else {
      return false;
    }
    return true;
  }

  void ReadListItem(std::string_view line) {
    if (list_ == "outs" && absl::StartsWith(line, "<output ")) {
      rule_->outs.push_back(Attribute(line, "value"));
    } else if (absl::StartsWith(line, "<label ") ||
               absl::StartsWith(line, "<string value=")) {
      std::vector<std::string> *to = ListNamed(rule_, list_);
      if (to != nullptr) to->push_back(Attribute(line, "value"));
    }
  }

  absl::btree_map<std::string, GuestRule> rules_;
  GuestRule *rule_ = nullptr;
  GuestRule current_;
  std::string list_;
  bool in_env_ = false;
  bool key_next_ = false;
};

// The package of a label, up to its colon.
std::string PackageOf(std::string_view label) {
  return std::string(label.substr(0, label.find(':') + 1));
}

// Gives each rule its `binaries_beside`. A package can have tens of thousands
// of rules and as many tests, so each looks at its package's binaries alone.
void FindBinariesBeside(absl::btree_map<std::string, GuestRule> &rules) {
  absl::btree_map<std::string, std::vector<const GuestRule *>> binaries;
  for (const auto &[label, rule] : rules) {
    if (rule.kind == "cc_binary") binaries[PackageOf(label)].push_back(&rule);
  }
  for (auto &[label, rule] : rules) {
    auto beside = binaries.find(PackageOf(label));
    if (beside == binaries.end()) continue;
    std::string_view stem = label;
    absl::ConsumeSuffix(&stem, "_uml");
    for (const GuestRule *binary : beside->second) {
      bool named = binary->name == absl::StrCat(label, "_bin") ||
                   binary->name == absl::StrCat(stem, "_bin");
      if (((!rule.generator.empty() && binary->generator == rule.generator) ||
           named) &&
          binary->location == rule.location) {
        rule.binaries_beside.push_back(binary->name);
      }
    }
  }
}

}  // namespace

absl::btree_map<std::string, GuestRule> ReadGuestGraph(const std::string &xml) {
  // How a query writes a label of bedrock, and how a BUILD file does.
  constexpr std::string_view kCanonical = "@@bedrock+//";
  constexpr std::string_view kWritten = "@bedrock//";
  GraphReader reader;
  for (std::string_view raw : absl::StrSplit(xml, '\n')) {
    std::string_view line = absl::StripAsciiWhitespace(raw);
    if (absl::StrContains(line, kCanonical)) {
      reader.Read(absl::StrReplaceAll(line, {{kCanonical, kWritten}}));
    } else {
      reader.Read(line);
    }
  }
  absl::btree_map<std::string, GuestRule> rules = reader.Take();
  FindBinariesBeside(rules);
  return rules;
}

namespace {

std::string Basename(const std::string &label) {
  return fs::path(label.substr(label.find(':') + 1)).filename().string();
}

// The files that define a switch, which a test only uses: every test links or
// sources them, so a read there is not a read by the test.
bool DefinesSwitch(const std::string &label) {
  static const absl::NoDestructor<absl::btree_set<std::string>> kDefiners(
      absl::btree_set<std::string>{
          "//dcfs/testonly:hypervisor.h",
          // Not a definer: it reads the brand and feature leaves valgrind
          // synthesizes (the instruction-counts test), never the hypervisor's
          // leaf 0x40000000. Only this file: the same code under another name
          // is a read.
          "//dcfs/testonly:synthetic_cpu.cc"});
  return kDefiners->contains(label);
}

}  // namespace

fs::path GuestPathOf(const std::string &label, const fs::path &root) {
  size_t colon = label.find(':');
  return root / label.substr(2, colon - 2) / label.substr(colon + 1);
}

namespace {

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

// A _tla_trace_test has no binary of its own generator: the binaries its
// initramfs packs are its own when the image is its alone (its rule makes
// the initramfs file), not when it is the shared one.
std::vector<std::string> TracedBinaries(
    const std::string &label, const GuestRule &test,
    const absl::btree_map<std::string, GuestRule> &rules) {
  std::vector<std::string> binaries;
  const GuestRule *initramfs = GuestInitramfsOf(label, rules);
  if (initramfs == nullptr ||
      !absl::c_linear_search(initramfs->outs, test.initramfs)) {
    return binaries;
  }
  // Not the binaries every guest carries (cost_report, ...), which are
  // bedrock's.
  for (const std::string &src : initramfs->srcs) {
    auto binary = rules.find(src);
    if (binary != rules.end() && binary->second.kind == "cc_binary" &&
        absl::StartsWith(src, "//")) {
      binaries.push_back(src);
    }
  }
  return binaries;
}

// The sources and headers of the rule that are files of the repository, and
// not the files that define a switch.
void AddOwnFiles(const GuestRule &rule, std::vector<std::string> *files) {
  for (const auto *list : {&rule.srcs, &rule.hdrs}) {
    for (const std::string &file : *list) {
      if (absl::StartsWith(file, "//") && !DefinesSwitch(file)) {
        files->push_back(file);
      }
    }
  }
}

// The sources and headers of the rules `pending` names and of the repository
// libraries they link, each rule once; `seen` holds the rules it reached.
std::vector<std::string> LinkedFiles(
    const absl::btree_map<std::string, GuestRule> &rules,
    std::vector<std::string> pending, absl::btree_set<std::string> *seen) {
  std::vector<std::string> files;
  while (!pending.empty()) {
    std::string rule_label = pending.back();
    pending.pop_back();
    if (!seen->insert(rule_label).second || !rules.contains(rule_label)) {
      continue;
    }
    const GuestRule &rule = rules.at(rule_label);
    AddOwnFiles(rule, &files);
    for (const std::string &dep : rule.deps) {
      if (absl::StartsWith(dep, "//")) pending.push_back(dep);
    }
  }
  return files;
}

// What a script `file` sources as `name`: the guest's copy of it
// (guest/*.sh is installed in the guest) or a file beside the script. The
// ones that exist go on `pending`; false if none does.
bool FollowSourced(const std::string &file, const std::string &name,
                   const fs::path &root, std::vector<std::string> *pending) {
  std::string colon_path = file.substr(file.find(':') + 1);
  size_t slash = colon_path.rfind('/');
  std::string beside = absl::StrCat(
      file.substr(0, file.find(':') + 1),
      slash == std::string::npos ? "" : colon_path.substr(0, slash + 1), name);
  bool found = false;
  for (const std::string &candidate :
       {absl::StrCat("//test/qemu:guest/", name), beside}) {
    if (fs::exists(GuestPathOf(candidate, root))) {
      found = true;
      pending->push_back(candidate);
    }
  }
  return found;
}

// The names of the files a shell script sources.
std::vector<std::string> SourcedNames(const fs::path &script) {
  std::vector<std::string> names;
  std::ifstream in(script);
  std::string line;
  while (std::getline(in, line)) {
    std::string name = Sourced(line);
    if (!name.empty()) names.push_back(std::move(name));
  }
  return names;
}

}  // namespace

namespace {

// qemu_test's guest_binary, a path in the image, and no script's name.
bool IsImageProgram(std::string_view e2e) {
  return absl::StartsWith(e2e, "/") && !absl::StartsWith(e2e, "//");
}

}  // namespace

std::string E2eScript(const GuestRule &test) {
  if (!IsUmlGuestTest(test)) return "";
  auto e2e = absl::c_find(test.args, "--e2e");
  if (e2e == test.args.end() || e2e + 1 == test.args.end()) return "";
  if (IsImageProgram(*(e2e + 1))) return *(e2e + 1);
  return absl::StrCat("//test/qemu:guest/", *(e2e + 1));
}

namespace {

// A qemu_test's: its guest script and the files in its `data` that the script
// sources, as far as they go.
std::vector<std::string> ScriptFiles(const std::string &label,
                                     const GuestRule &test,
                                     const fs::path &root,
                                     std::vector<std::string> *problems) {
  std::vector<std::string> files;
  absl::btree_set<std::string> seen;
  std::vector<std::string> pending;
  for (const std::string &data : test.data) {
    if (absl::c_linear_search(test.args, Basename(data))) {
      pending.push_back(data);
    }
  }
  if (!test.guest_script.empty()) {
    pending.push_back(absl::StrCat("//test/qemu:guest/", test.guest_script));
  }
  if (std::string e2e = E2eScript(test); !e2e.empty() && !IsImageProgram(e2e)) {
    pending.push_back(std::move(e2e));
  }
  while (!pending.empty()) {
    std::string file = pending.back();
    pending.pop_back();
    if (!seen.insert(file).second) continue;
    files.push_back(file);
    for (const std::string &name : SourcedNames(GuestPathOf(file, root))) {
      if (!FollowSourced(file, name, root, &pending) && problems != nullptr) {
        problems->push_back(absl::StrCat(label, ": ", file, " sources ", name,
                                         ", which is no file of the tree"));
      }
    }
  }
  return files;
}

}  // namespace

// The labels of the sources of one guest test. A qemu_cc_test's: the srcs of
// the cc_binary its macro call defines beside it, and the srcs and hdrs of the
// libraries of the repository it links. A qemu_test's: its guest script and
// the files in its `data` that the script sources, as far as they go.
std::vector<std::string> GuestBinaries(
    const std::string &label,
    const absl::btree_map<std::string, GuestRule> &rules) {
  const GuestRule &test = rules.at(label);
  std::vector<std::string> binaries = test.binaries_beside;
  if (test.kind == "_tla_trace_test") {
    for (std::string &binary : TracedBinaries(label, test, rules)) {
      binaries.push_back(std::move(binary));
    }
  }
  return binaries;
}

std::vector<std::string> GuestOwnFiles(
    const std::string &label,
    const absl::btree_map<std::string, GuestRule> &rules, const fs::path &root,
    std::vector<std::string> *problems) {
  const GuestRule &test = rules.at(label);
  std::vector<std::string> pending = GuestBinaries(label, rules);
  absl::btree_set<std::string> seen;
  std::vector<std::string> files =
      LinkedFiles(rules, std::move(pending), &seen);
  if (seen.empty()) files = ScriptFiles(label, test, root, problems);
  return files;
}

bool GuestLinks(const std::string &label,
                const absl::btree_map<std::string, GuestRule> &rules,
                std::string_view library) {
  std::vector<std::string> pending = GuestBinaries(label, rules);
  absl::btree_set<std::string> seen;
  while (!pending.empty()) {
    std::string linked = std::move(pending.back());
    pending.pop_back();
    if (linked == library) return true;
    auto rule = rules.find(linked);
    if (rule == rules.end() || !seen.insert(linked).second) continue;
    absl::c_copy(rule->second.deps, std::back_inserter(pending));
  }
  return false;
}

namespace {

bool IsCxx(const fs::path &path) {
  std::string ext = path.extension().string();
  return ext == ".cc" || ext == ".h" || ext == ".c";
}

}  // namespace

namespace {

// Whether the line is a comment, or inside a block comment (`in_block`). A
// shell comment starts with `#`; in C and C++ `#` starts a directive and a
// comment is `//` or a `/* */` block.
bool IsComment(std::string_view line, bool cxx, bool *in_block) {
  if (!cxx) return absl::StartsWith(line, "#");
  if (*in_block) {
    *in_block = !absl::StrContains(line, "*/");
    return true;
  }
  if (absl::StartsWith(line, "//")) return true;
  if (absl::StartsWith(line, "/*")) {
    *in_block = !absl::StrContains(line, "*/");
    return true;
  }
  return false;
}

bool ReadsSwitch(std::string_view line, const GuestSwitch &s) {
  return absl::c_all_of(
             s.words,
             [&](std::string_view w) { return absl::StrContains(line, w); }) &&
         (s.regex.empty() ||
          std::regex_search(std::string(line),
                            std::regex(std::string(s.regex))));
}

}  // namespace

namespace {

// The reads of the text, as GuestReader reports them.
std::vector<std::string> ReadsOfText(const std::string &text, bool cxx,
                                     const std::string &name,
                                     const std::vector<GuestSwitch> &switches) {
  std::vector<std::string> reads;
  bool in_block = false;
  int number = 0;
  for (std::string_view raw : absl::StrSplit(text, '\n')) {
    ++number;
    std::string_view line = absl::StripLeadingAsciiWhitespace(raw);
    if (IsComment(line, cxx, &in_block)) continue;
    for (const GuestSwitch &s : switches) {
      if (name != s.except_in && ReadsSwitch(line, s)) {
        reads.push_back(absl::StrCat(name, ":", number, " reads ", s.name));
      }
    }
  }
  return reads;
}

}  // namespace

GuestReader::GuestReader(fs::path root, std::vector<GuestSwitch> switches)
    : root_(std::move(root)), switches_(std::move(switches)) {}

bool GuestReader::Exists(const std::string &file) {
  auto [entry, added] = exists_.try_emplace(file, false);
  if (added) entry->second = fs::exists(GuestPathOf(file, root_));
  return entry->second;
}

const std::vector<std::string> &GuestReader::ReadsOf(const std::string &file) {
  auto [entry, added] = reads_.try_emplace(file);
  if (!added) return *entry->second;
  fs::path path = GuestPathOf(file, root_);
  // A file that can't be read reads no switch.
  entry->second = std::make_unique<std::vector<std::string>>(
      ReadsOfText(ReadFileToString(path.string()).value_or(""), IsCxx(path),
                  path.lexically_relative(root_).string(), switches_));
  return *entry->second;
}

const GuestRule *GuestInitramfsOf(
    const std::string &label,
    const absl::btree_map<std::string, GuestRule> &rules) {
  const GuestRule &test = rules.at(label);
  if (test.kind != "_tla_trace_test") {
    auto beside = rules.find(absl::StrCat(label, "_initramfs"));
    return beside == rules.end() ? nullptr : &beside->second;
  }
  for (const auto &[name, rule] : rules) {
    if (absl::c_linear_search(rule.outs, test.initramfs)) return &rule;
  }
  auto named = rules.find(test.initramfs);
  return named == rules.end() ? nullptr : &named->second;
}

bool RunsQemu(const GuestRule &rule) {
  return rule.kind == "_tla_trace_test" ||
         (rule.kind == "_host_sh_test" &&
          absl::c_linear_search(rule.srcs, kGuestRunner));
}

bool IsUmlGuestTest(const GuestRule &rule) {
  if (rule.kind != "cc_test") return false;
  auto label = absl::c_find(rule.args, "--label");
  return label != rule.args.end() && label + 1 != rule.args.end() &&
         *(label + 1) == rule.name &&
         absl::c_linear_search(rule.args, "--needs") &&
         absl::c_linear_search(rule.args, "--provides");
}

bool IsGuestTest(const GuestRule &rule) {
  return rule.kind == "_tla_trace_test" || IsUmlGuestTest(rule) ||
         (RunsQemu(rule) && absl::c_linear_search(rule.args, "--modules"));
}

std::optional<std::string> GuestModulesBundle(const GuestRule &rule) {
  constexpr std::string_view kPrefix = "modules_";
  constexpr std::string_view kSuffix = ".cpio.gz";
  std::vector<std::string> candidates = rule.args;
  candidates.push_back(rule.modules);
  if (IsUmlGuestTest(rule)) {
    candidates.insert(candidates.end(), rule.data.begin(), rule.data.end());
  }
  for (const std::string &candidate : candidates) {
    size_t start = candidate.find(absl::StrCat(":", kPrefix));
    size_t end = candidate.find(kSuffix);
    if (start != std::string::npos && end != std::string::npos &&
        end > start + 1 + kPrefix.size()) {
      size_t from = start + 1 + kPrefix.size();
      return candidate.substr(from, end - from);
    }
  }
  return std::nullopt;
}

int GuestCpus(const GuestRule &rule) {
  for (const std::string &tag : rule.tags) {
    int cpus = 0;
    std::string_view count = tag;
    if (absl::ConsumePrefix(&count, "cpu:") && absl::SimpleAtoi(count, &cpus)) {
      return cpus;
    }
  }
  return 1;
}

std::vector<std::string> ExistingGuestOwnFiles(
    const std::string &label,
    const absl::btree_map<std::string, GuestRule> &rules, GuestReader &reader,
    std::vector<std::string> *problems) {
  std::vector<std::string> existing;
  std::vector<std::string> own =
      GuestOwnFiles(label, rules, reader.root(), problems);
  for (const std::string &file : own) {
    // A label that is a rule is a generated file: not a source to read.
    if (!absl::StartsWith(file, "//") || rules.contains(file)) continue;
    if (reader.Exists(file)) {
      existing.push_back(file);
    } else {
      problems->push_back(
          absl::StrCat(label, ": its own file ", file, " does not exist"));
    }
  }
  // A guest whose source is not found would derive no need and pass: a
  // finding, not an empty list.
  // Nothing in the graph leads from a program of the image to its source: its
  // needs are the rows' alone, as a QEMU guest's are.
  if (own.empty() && IsUmlGuestTest(rules.at(label)) &&
      !IsImageProgram(E2eScript(rules.at(label)))) {
    problems->push_back(absl::StrCat(
        label,
        ": no own source file of its binary or its script was found, "
        "so no need can be derived from it; fix: name the test's "
        "binary `<name>_bin` beside it or give it an --e2e script"));
  }
  return existing;
}

std::vector<std::string> AcceleratorReads(
    const std::string &label,
    const absl::btree_map<std::string, GuestRule> &rules, GuestReader &reader,
    std::vector<std::string> *problems) {
  std::vector<std::string> reads;
  for (const std::string &file :
       ExistingGuestOwnFiles(label, rules, reader, problems)) {
    absl::c_copy(reader.ReadsOf(file), std::back_inserter(reads));
  }
  return reads;
}

}  // namespace dcfs
