// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
#include "formal/spec_check/spec_check.h"

#include <algorithm>
#include <atomic>
#include <cstddef>
#include <iterator>
#include <optional>
#include <span>
#include <string>
#include <string_view>
#include <thread>
#include <tuple>
#include <utility>
#include <vector>

#include "absl/base/no_destructor.h"
#include "absl/container/btree_map.h"
#include "absl/container/btree_set.h"
#include "absl/container/flat_hash_map.h"
#include "absl/status/status.h"
#include "absl/status/status_macros.h"
#include "absl/status/statusor.h"
#include "absl/strings/match.h"
#include "absl/strings/str_cat.h"
#include "absl/strings/str_join.h"
#include "absl/strings/str_split.h"
#include "absl/strings/strip.h"
#include "bedrock/subprocess.h"
#include "bedrock/testonly/files.h"
#include "formal/spec_check/frame.h"
#include "formal/spec_check/model.h"
#include "formal/spec_check/subsumed_runs.h"
#include "formal/spec_check/tlc_runs.h"
#include "pugixml.hpp"
#include "re2/re2.h"

namespace dcfs {
namespace {

constexpr std::string_view kSeeConventions =
    "; see docs/rules/style/tla-conventions.md";

constexpr std::string_view kUndefined = "no module defines";

// The module and the name of a definition.
using Definition = std::pair<std::string, std::string>;

// What the checks make of one run.
struct RunResult {
  std::vector<SpecFinding> findings;
  // The definitions that the configuration names, and those that they reach.
  absl::btree_set<Definition> used;
  // Those that something has to use, and where they are.
  absl::btree_map<Definition, Place> properties;
  // Nothing if the files could not be read.
  std::optional<ConfiguredRun> run;
};

std::string_view LastComponent(std::string_view path) {
  return path.substr(path.rfind('/') + 1);
}

// Whether an entry of the kind names a definition.
bool NamesDefinition(std::string_view kind) {
  static const absl::NoDestructor<absl::btree_set<std::string_view>> kKinds(
      {"invariant", "property", "constraint", "action_constraint", "init",
       "next", "specification", "view", "symmetry", "type", "type_constraint"});
  return kKinds->contains(kind);
}

ConfiguredRun Configured(const TlcRun &run,
                         const std::vector<ConfigEntry> &entries) {
  ConfiguredRun configured = {
      .run = run, .invariants = {}, .properties = {}, .view = "", .others = {}};
  for (const ConfigEntry &entry : entries) {
    if (entry.kind == "invariant") {
      configured.invariants.emplace(entry.name);
    } else if (entry.kind == "property") {
      configured.properties.emplace(entry.name);
    } else if (entry.kind == "view") {
      configured.view = entry.name;
    } else {
      configured.others.insert(
          absl::StrCat(entry.kind, " ", entry.name, " ", entry.value));
    }
  }
  return configured;
}

// The checks of a run whose document has been read.
class RunCheck {
 public:
  RunCheck(const Model &model, const TlcRun &run)
      : model_(model),
        run_(run),
        config_(LastComponent(run.config)),
        entries_(model.ConfigEntries(config_)) {
    for (const ConfigEntry &entry : entries_) {
      if (entry.kind == "override" && !model.Definition(entry.name).empty() &&
          !model.Definition(entry.value).empty()) {
        replaced_[model.scope().at(entry.name)] = model.scope().at(entry.value);
      }
    }
  }

  RunResult Run() && {
    CheckConstants();
    CheckNames();
    CheckFrame();
    AddUsed();
    AddProperties();
    result_.run = Configured(run_, entries_);
    return std::move(result_);
  }

 private:
  void Add(std::string_view check, const Place &place, std::string_view name,
           std::string message) {
    result_.findings.push_back({.check = std::string(check),
                                .file = place.file,
                                .line = place.line,
                                .name = std::string(name),
                                .message = std::move(message)});
  }

  // Where the configuration names `name`.
  Place InConfig(std::string_view name) const {
    return {.file = run_.config, .line = model_.ConfigLine(config_, name)};
  }

  void CheckConstants();
  void CheckNames();
  void CheckNamed(const ConfigEntry &entry);
  void AddMissing(std::string_view name, std::string_view what);
  void CheckFrame();
  void AddUsed();
  void AddReached(std::vector<std::string_view> todo);
  void Use(std::string_view uid);
  void AddProperties();

  const Model &model_;
  const TlcRun &run_;
  std::string_view config_;
  std::vector<ConfigEntry> entries_;
  absl::flat_hash_map<std::string_view, std::string_view> replaced_;
  RunResult result_;
};

void RunCheck::CheckConstants() {
  absl::btree_set<std::string_view> given;
  for (const ConfigEntry &entry : entries_) {
    if (entry.kind == "constant" || entry.kind == "override") {
      given.insert(entry.name);
    }
  }
  for (const auto &[name, node] : model_.Declarations(kConstantKind)) {
    if (given.contains(name)) continue;
    Add("constants", model_.PlaceOf(node).value_or(Place{}), name,
        absl::StrCat("constant ", name,
                     " is assigned by neither `=` nor `<-` in ", run_.config,
                     "; fix: assign it a value in that configuration, or "
                     "remove the constant from the spec",
                     kSeeConventions));
  }
}

void RunCheck::AddMissing(std::string_view name, std::string_view what) {
  Add("properties", InConfig(name), name,
      absl::StrCat(run_.config, " names ", name, ", which ", what,
                   "; fix: declare or define it in the spec's modules, or "
                   "remove the name from the configuration",
                   kSeeConventions));
}

void RunCheck::CheckNames() {
  absl::btree_set<std::string_view> constants;
  for (const auto &[name, node] : model_.Declarations(kConstantKind)) {
    constants.insert(name);
  }
  for (const ConfigEntry &entry : entries_) {
    if (entry.kind == "constant") {
      if (!constants.contains(entry.name)) {
        AddMissing(entry.name, "no module declares as a constant");
      }
    } else if (entry.kind == "override") {
      if (!model_.scope().contains(entry.name)) {
        AddMissing(entry.name, kUndefined);
      }
      if (!model_.Definition(entry.value)) AddMissing(entry.value, kUndefined);
    } else {
      CheckNamed(entry);
    }
  }
}

// Checks an entry that is no constant.
void RunCheck::CheckNamed(const ConfigEntry &entry) {
  const auto &[kind, name, value] = entry;
  // It names nothing.
  if (kind == "check_deadlock") return;
  if (!NamesDefinition(kind)) {
    Add("read", InConfig(name), name,
        absl::StrCat(run_.config, " uses ", name, " (", kind,
                     "), which the checks do not read; fix: remove that "
                     "entry from the configuration",
                     kSeeConventions));
    return;
  }
  pugi::xml_node definition = model_.Definition(name);
  if (!definition) {
    AddMissing(name, kUndefined);
  } else if (definition.child("arity").text().as_int() != 0) {
    AddMissing(name, absl::StrCat("takes arguments, so cannot be ", kind));
  }
}

void RunCheck::CheckFrame() {
  // TLC refuses a configuration that has both.
  auto next = std::ranges::find_if(entries_, [](const ConfigEntry &entry) {
    return entry.kind == "next" || entry.kind == "specification";
  });
  // CheckNames has said what is not defined.
  if (next == entries_.end() || !model_.Definition(next->name)) return;
  FrameResult frame = FindFrameGaps(model_, replaced_, next->name,
                                    next->kind == "specification");
  for (const FrameGap &gap : frame.gaps) {
    Add("frame", gap.place, gap.variable,
        absl::StrCat("action ", gap.action, " does not prime ", gap.variable,
                     " or list it in UNCHANGED",
                     gap.on_branch ? " on this branch" : "",
                     "; fix: prime it in that action, or list it in its "
                     "UNCHANGED"));
  }
  if (frame.refusal) {
    Add("frame",
        frame.refusal->place.value_or(Place{.file = run_.spec, .line = 0}),
        frame.refusal->name,
        absl::StrCat("the frame analysis cannot read ", frame.refusal->name,
                     ": ", frame.refusal->why));
  }
}

void RunCheck::Use(std::string_view uid) {
  result_.used.emplace(model_.Module(uid), model_.Name(uid));
}

void RunCheck::AddUsed() {
  // Both sides of a replacement are named; what is reached is through it.
  std::vector<std::string_view> named;
  for (const ConfigEntry &entry : entries_) {
    bool replaces = entry.kind == "override";
    if (!replaces && !NamesDefinition(entry.kind)) continue;
    for (std::string_view name : {entry.name, entry.value}) {
      auto uid = model_.scope().find(name);
      if (uid == model_.scope().end()) continue;
      Use(uid->second);
      if (!replaces) named.push_back(uid->second);
    }
  }
  AddReached(std::move(named));
}

// Adds the definitions that those in `todo` use, and what these use.
void RunCheck::AddReached(std::vector<std::string_view> todo) {
  absl::btree_set<std::string_view> seen;
  while (!todo.empty()) {
    std::string_view uid = todo.back();
    todo.pop_back();
    auto by = replaced_.find(uid);
    if (by != replaced_.end()) uid = by->second;
    pugi::xml_node node = model_.Entry(uid);
    if (std::string_view(node.name()) != "UserDefinedOpKind" ||
        !seen.insert(uid).second) {
      continue;
    }
    Use(uid);
    for (pugi::xml_node reference :
         Descendants(node.child("body"), "UserDefinedOpKindRef")) {
      todo.emplace_back(reference.child_value("UID"));
    }
  }
}

// Whether the value of an expression is never TRUE or FALSE, as that of a tuple
// of variables.
bool IsNoBoolean(const Model &model, pugi::xml_node expression) {
  std::string_view kind = expression.name();
  if (kind != "OpApplNode") {
    return kind == "NumeralNode" || kind == "DecimalNode" ||
           kind == "StringNode" || kind == "AtNode" || kind == "OpArgNode";
  }
  Applied applied = OperatorOf(expression);
  if (applied.tag != "BuiltInKindRef") return false;
  std::string_view name = model.Name(applied.uid);
  return name == "$Tuple" || name == "$SetEnumerate" ||
         name == "$RcdConstructor" || name == "$FcnConstructor";
}

void RunCheck::AddProperties() {
  for (const auto &[uid, node] : model_.entries()) {
    if (std::string_view(node.name()) != "UserDefinedOpKind") continue;
    std::string_view name = model_.Name(uid);
    int level = LevelOf(node);
    // A name with a ! is that of an instance; its module has the definition.
    if (absl::StrContains(name, '!') ||
        node.child("arity").text().as_int() != 0 ||
        (level != kStateLevel && level != kTemporalLevel) ||
        IsNoBoolean(model_, BodyOf(node)) ||
        !model_.files().contains(model_.Module(uid))) {
      continue;
    }
    result_.properties.emplace(Definition(model_.Module(uid), name),
                               model_.PlaceOf(node).value_or(Place{}));
  }
}

// The finding for a run that sany_dump refuses. SANY has its errors only as
// text, so the file and the line are what that says.
SpecFinding ReadFinding(const TlcRun &run, std::string_view output) {
  static const absl::NoDestructor<RE2> kModule(R"(of module (\w+))");
  static const absl::NoDestructor<RE2> kLine(R"(\bline (\d+))");
  // chosen: enough lines for the reason, and not the whole of a long output.
  constexpr size_t kLines = 6;
  SpecFinding finding = {
      .check = "read", .file = run.spec, .line = 0, .name = "", .message = ""};
  std::string module;
  if (absl::StrContains(output, "configuration reader rejected")) {
    finding.file = run.config;
  } else if (RE2::PartialMatch(output, *kModule, &module)) {
    absl::StrAppend(&module, ".tla");
    auto source = std::ranges::find(run.sources, module, LastComponent);
    if (source != run.sources.end()) finding.file = *source;
  }
  // Without a number the line stays 0.
  static_cast<void>(RE2::PartialMatch(output, *kLine, &finding.line));
  finding.name = LastComponent(finding.file);
  std::vector<std::string_view> lines =
      absl::StrSplit(output, '\n', [](std::string_view line) {
        return !line.empty() && !line.starts_with("Parsing") &&
               !line.starts_with("Semantic proc");
      });
  lines.resize(std::min(lines.size(), kLines));
  finding.message =
      absl::StrCat("cannot be read: ", absl::StrJoin(lines, " | "));
  return finding;
}

// Checks a run, with its files in the new directory `work`: the modules find
// each other in one.
absl::StatusOr<RunResult> CheckRun(const std::string &sany_dump,
                                   const std::string &work, const TlcRun &run) {
  RETURN_IF_ERROR(MakeDirectory(work));
  std::vector<std::string> modules = run.sources;
  modules.push_back(run.spec);
  std::vector<std::string> paths = modules;
  paths.push_back(run.config);
  for (const std::string &path : paths) {
    ASSIGN_OR_RETURN(std::string text, ReadFileToString(path));
    RETURN_IF_ERROR(
        WriteStringToFile(absl::StrCat(work, "/", LastComponent(path)), text));
  }
  std::string command[] = {sany_dump, std::string(LastComponent(run.spec)),
                           std::string(LastComponent(run.config))};
  std::pair<std::string, std::string> environment[] = {{"TMPDIR", work}};
  ProgramSetting setting = {.directory = work, .environment = environment};
  ASSIGN_OR_RETURN(ProgramRun dump,
                   RunProgram(sany_dump, command, Capture::kStdout, setting));
  RunResult result;
  if (dump.wait_status != 0) {
    // Again, for what it says on standard error.
    ASSIGN_OR_RETURN(dump,
                     RunProgram(sany_dump, command, Capture::kOutput, setting));
    result.findings.push_back(ReadFinding(run, dump.output));
    return result;
  }
  absl::btree_map<std::string, std::string> files;
  for (const std::string &path : modules) {
    files.emplace(absl::StripSuffix(LastComponent(path), ".tla"), path);
  }
  ASSIGN_OR_RETURN(Model model, Model::Parse(dump.output, std::move(files)));
  return RunCheck(model, run).Run();
}

// CheckRun of each run, as many at once as there are CPUs.
absl::StatusOr<std::vector<RunResult>> CheckRuns(std::string_view sany_dump,
                                                 std::string_view work,
                                                 std::span<const TlcRun> runs) {
  std::vector<absl::StatusOr<RunResult>> results(runs.size());
  std::atomic<size_t> next = 0;
  std::vector<std::thread> threads;
  // 0 is a number of CPUs that is not known.
  size_t count = std::clamp<size_t>(std::thread::hardware_concurrency(), 1,
                                    std::max<size_t>(runs.size(), 1));
  threads.reserve(count);
  for (size_t i = 0; i < count; ++i) {
    threads.emplace_back([&] {
      for (size_t at = next++; at < runs.size(); at = next++) {
        results[at] = CheckRun(std::string(sany_dump),
                               absl::StrCat(work, "/", at), runs[at]);
      }
    });
  }
  for (std::thread &thread : threads) thread.join();
  std::vector<RunResult> found;
  for (absl::StatusOr<RunResult> &result : results) {
    RETURN_IF_ERROR(result.status());
    found.push_back(*std::move(result));
  }
  return found;
}

}  // namespace

std::string FormatSpecFinding(const SpecFinding &finding) {
  return absl::StrCat(finding.file, ":", finding.line, ": [", finding.check,
                      "] ", finding.message);
}

absl::StatusOr<SpecsRead> CheckSpecs(std::string_view sany_dump,
                                     std::string_view work,
                                     std::span<const TlcRun> runs) {
  ASSIGN_OR_RETURN(std::vector<RunResult> results,
                   CheckRuns(sany_dump, work, runs));
  SpecsRead read;
  std::vector<SpecFinding> &findings = read.findings;
  absl::btree_set<Definition> used;
  absl::btree_map<Definition, Place> properties;
  for (RunResult &result : results) {
    std::ranges::move(result.findings, std::back_inserter(findings));
    used.merge(result.used);
    properties.merge(result.properties);
    if (result.run) read.runs.push_back(*std::move(result.run));
  }
  // The configurations of a module are one: a property of any is checked.
  for (const auto &[definition, place] : properties) {
    if (used.contains(definition)) continue;
    const std::string &name = definition.second;
    findings.push_back(
        {.check = "properties",
         .file = place.file,
         .line = place.line,
         .name = name,
         .message = absl::StrCat(
             name,
             " is an invariant or temporal property no configuration checks "
             "and no definition a configuration reaches uses; fix: name it on "
             "an INVARIANT or PROPERTY line of a configuration, or delete the "
             "definition",
             kSeeConventions)});
  }
  constexpr auto kWhole = [](const SpecFinding &finding) {
    return std::tie(finding.file, finding.line, finding.check, finding.name,
                    finding.message);
  };
  std::ranges::sort(findings, {}, kWhole);
  auto repeated = std::ranges::unique(findings, {}, kWhole);
  findings.erase(repeated.begin(), repeated.end());
  return read;
}

}  // namespace dcfs
