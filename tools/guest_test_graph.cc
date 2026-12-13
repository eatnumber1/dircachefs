// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
#include "tools/guest_test_graph.h"

#include <filesystem>
#include <fstream>
#include <map>
#include <optional>
#include <regex>
#include <set>
#include <string>
#include <string_view>
#include <vector>

#include "absl/algorithm/container.h"
#include "absl/strings/ascii.h"
#include "absl/strings/match.h"
#include "absl/strings/numbers.h"
#include "absl/strings/str_cat.h"
#include "absl/strings/str_replace.h"
#include "absl/strings/str_split.h"
#include "absl/strings/strip.h"

namespace guest_graph {

namespace fs = std::filesystem;

const std::vector<Switch> &Switches() {
  static const auto *const kSwitches = new std::vector<Switch>{
      {"DCFS_FORCE_TCG", {"DCFS_FORCE_TCG"}},
      {"DCFS_ACCEL", {"DCFS_ACCEL"}},
      {"dcfs_accel= on the kernel command line", {"dcfs_accel"}},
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

namespace {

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

}  // namespace

std::map<std::string, Rule> ReadGraph(const std::string &xml) {
  std::map<std::string, Rule> rules;
  Rule *rule = nullptr;
  Rule duplicate;
  std::string list;
  bool in_env = false;
  bool key_next = false;
  for (std::string_view raw : absl::StrSplit(xml, '\n')) {
    const std::string_view line = absl::StripAsciiWhitespace(raw);
    if (absl::StartsWith(line, "<rule ")) {
      // The same rule in two graphs (their deps overlap) is read once.
      const std::string name = Attribute(line, " name");
      if (rules.contains(name)) {
        duplicate = Rule();
        rule = &duplicate;
        continue;
      }
      rule = &rules[name];
      rule->kind = Attribute(line, "class");
    } else if (rule != nullptr && absl::StartsWith(line, "<rule-input ")) {
      rule->inputs.push_back(Attribute(line, " name"));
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
      if (key_next) {
        rule->env_names.insert(Attribute(line, "value"));
      } else {
        rule->env_values.push_back(Attribute(line, "value"));
      }
      key_next = false;
    } else if (line == "<boolean name=\"local\" value=\"true\"/>") {
      // `local = True` has the effect of the tag, and counts as it.
      if (!absl::c_linear_search(rule->tags, "local")) {
        rule->tags.push_back("local");
      }
    } else if (line == "<boolean name=\"unit\" value=\"true\"/>") {
      rule->unit = true;
    } else if (absl::StartsWith(line, "<label name=\"modules\"")) {
      rule->modules = Attribute(line, "value");
    } else if (absl::StartsWith(line, "<label name=\"initramfs\"")) {
      rule->initramfs = Attribute(line, "value");
    } else if (absl::StartsWith(line, "<string name=\"guest_script\"")) {
      rule->guest_script = Attribute(line, "value");
    } else if (list == "outs" && absl::StartsWith(line, "<output ")) {
      rule->outs.push_back(Attribute(line, "value"));
    } else if (absl::StartsWith(line, "<label ") ||
               absl::StartsWith(line, "<string value=")) {
      std::vector<std::string> *to = list == "srcs"   ? &rule->srcs
                                     : list == "hdrs" ? &rule->hdrs
                                     : list == "deps" ? &rule->deps
                                     : list == "data" ? &rule->data
                                     : list == "args" ? &rule->args
                                     : list == "tags" ? &rule->tags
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

namespace {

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

}  // namespace

fs::path PathOf(const std::string &label, const fs::path &root) {
  const size_t colon = label.find(':');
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

}  // namespace

// The labels of the sources of one guest test. A qemu_cc_test's: the srcs of
// the cc_binary its macro call defines beside it, and the srcs and hdrs of the
// libraries of the repository it links. A qemu_test's: its guest script and
// the files in its `data` that the script sources, as far as they go.
std::vector<std::string> OwnFiles(const std::string &label,
                                  const std::map<std::string, Rule> &rules,
                                  const fs::path &root,
                                  std::vector<std::string> *problems) {
  const Rule &test = rules.at(label);
  const std::string package = label.substr(0, label.find(':') + 1);
  std::vector<std::string> files;
  std::set<std::string> seen;
  std::vector<std::string> pending;
  for (const auto &[other, rule] : rules) {
    // A test made in a list comprehension has a binary whose generator is
    // named for the binary, so the binary named for the test counts too.
    if (rule.kind == "cc_binary" && absl::StartsWith(other, package) &&
        (rule.generator == test.generator ||
         other == absl::StrCat(label, "_bin")) &&
        rule.location == test.location) {
      pending.push_back(other);
    }
  }
  // A _tla_trace_test has no binary of its own generator: the binaries its
  // initramfs genrule packs are its own when the genrule is its alone (it
  // makes the initramfs file), not when it is the shared initramfs_traced.
  if (test.kind == "_tla_trace_test") {
    const Rule *initramfs = InitramfsOf(label, rules);
    if (initramfs != nullptr &&
        absl::c_linear_search(initramfs->outs, test.initramfs)) {
      // Not the binaries every traced guest carries (cost_report, ...).
      const auto base = rules.find(std::string(kTracedBaseInitramfs));
      for (const std::string &src : initramfs->srcs) {
        const auto binary = rules.find(src);
        if (binary != rules.end() && binary->second.kind == "cc_binary" &&
            (base == rules.end() ||
             !absl::c_linear_search(base->second.srcs, src))) {
          pending.push_back(src);
        }
      }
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
  if (!test.guest_script.empty()) {
    pending.push_back(absl::StrCat("//test/qemu:guest/", test.guest_script));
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
      bool found = false;
      for (const std::string &candidate :
           {absl::StrCat("//test/qemu:guest/", name), beside}) {
        if (DefinesSwitch(candidate)) {
          found = true;
        } else if (fs::exists(PathOf(candidate, root))) {
          found = true;
          pending.push_back(candidate);
        }
      }
      if (!found && problems != nullptr) {
        problems->push_back(absl::StrCat(label, ": ", file, " sources ", name,
                                         ", which is no file of the tree"));
      }
    }
  }
  return files;
}

namespace {

bool IsCxx(const fs::path &path) {
  const std::string ext = path.extension().string();
  return ext == ".cc" || ext == ".h" || ext == ".c";
}

}  // namespace

// "file:line: reads SWITCH" for each code line of the file that reads one; a
// comment is not a read. A shell comment starts with `#`; in C and C++ `#`
// starts a directive and a comment is `//` or a `/* */` block, so a line
// starting with `*` is code in shell (a case pattern) and in C++ (a
// dereference) alike.
std::vector<std::string> Reads(const fs::path &path, const fs::path &root,
                               const std::vector<Switch> &switches) {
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
    for (const Switch &s : switches) {
      if (absl::c_all_of(
              s.words,
              [&](std::string_view w) { return absl::StrContains(line, w); }) &&
          (s.regex.empty() ||
           std::regex_search(std::string(line),
                             std::regex(std::string(s.regex))))) {
        reads.push_back(absl::StrCat(path.lexically_relative(root).string(),
                                     ":", number, " reads ", s.name));
      }
    }
  }
  return reads;
}

const Rule *InitramfsOf(const std::string &label,
                        const std::map<std::string, Rule> &rules) {
  const Rule &test = rules.at(label);
  if (test.kind != "_tla_trace_test") {
    const auto beside = rules.find(absl::StrCat(label, "_initramfs"));
    return beside == rules.end() ? nullptr : &beside->second;
  }
  for (const auto &[name, rule] : rules) {
    if (rule.kind == "genrule" &&
        absl::c_linear_search(rule.outs, test.initramfs)) {
      return &rule;
    }
  }
  const auto named = rules.find(test.initramfs);
  return named == rules.end() ? nullptr : &named->second;
}

bool RunsQemu(const Rule &rule) {
  return rule.kind == "_tla_trace_test" ||
         (rule.kind == "sh_test" && absl::c_linear_search(rule.srcs, kRunner));
}

bool IsGuestTest(const Rule &rule) {
  return rule.kind == "_tla_trace_test" ||
         (RunsQemu(rule) && absl::c_linear_search(rule.args, "--modules"));
}

std::optional<std::string> ModulesBundle(const Rule &rule) {
  constexpr std::string_view kPrefix = "modules_";
  constexpr std::string_view kSuffix = ".cpio.gz";
  std::vector<std::string> candidates = rule.args;
  candidates.push_back(rule.modules);
  for (const std::string &candidate : candidates) {
    const size_t start = candidate.find(absl::StrCat(":", kPrefix));
    const size_t end = candidate.find(kSuffix);
    if (start != std::string::npos && end != std::string::npos &&
        end > start + 1 + kPrefix.size()) {
      const size_t from = start + 1 + kPrefix.size();
      return candidate.substr(from, end - from);
    }
  }
  return std::nullopt;
}

int Cpus(const Rule &rule) {
  for (const std::string &tag : rule.tags) {
    int cpus = 0;
    if (absl::StartsWith(tag, "cpu:") &&
        absl::SimpleAtoi(tag.substr(4), &cpus)) {
      return cpus;
    }
  }
  return 1;
}

std::vector<std::string> ExistingOwnFiles(
    const std::string &label, const std::map<std::string, Rule> &rules,
    const fs::path &root, std::vector<std::string> *problems) {
  std::vector<std::string> existing;
  for (const std::string &file : OwnFiles(label, rules, root, problems)) {
    // A label that is a rule is a generated file: not a source to read.
    if (!absl::StartsWith(file, "//") || rules.contains(file)) continue;
    if (fs::exists(PathOf(file, root))) {
      existing.push_back(file);
    } else {
      problems->push_back(
          absl::StrCat(label, ": its own file ", file, " does not exist"));
    }
  }
  return existing;
}

std::vector<std::string> AcceleratorReads(
    const std::string &label, const std::map<std::string, Rule> &rules,
    const fs::path &root, std::vector<std::string> *problems) {
  std::vector<std::string> reads;
  for (const std::string &file :
       ExistingOwnFiles(label, rules, root, problems)) {
    for (std::string &read : Reads(PathOf(file, root), root, Switches())) {
      reads.push_back(std::move(read));
    }
  }
  return reads;
}

}  // namespace guest_graph
