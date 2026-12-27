// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
#include "tools/mutation/candidates.h"

#include <algorithm>
#include <array>
#include <cstddef>
#include <iterator>
#include <optional>
#include <span>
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
#include "absl/status/statusor.h"
#include "absl/strings/match.h"
#include "absl/strings/str_cat.h"
#include "absl/strings/str_split.h"
#include "absl/strings/strip.h"
#include "bedrock/status.h"
#include "bedrock/testonly/files.h"
#include "re2/re2.h"
#include "simdjson.h"
#include "tools/directories.h"
#include "tools/mutation/changed_lines.h"
#include "tools/mutation/cpp_ast.h"
#include "tools/mutation/cpp_mutants.h"
#include "tools/mutation/mutant.h"
#include "tools/mutation/mutant_record.h"
#include "tools/mutation/program_host.h"
#include "tools/mutation/scope_graph.h"
#include "tools/mutation/tla_module.h"
#include "tools/mutation/tla_operators.h"

namespace dcfs {
namespace {

// The lines of the file that the context's commits touch, or none if every line
// counts.
absl::StatusOr<std::optional<std::vector<LineRange>>> ChangedIn(
    const CandidateContext &context, std::string_view file) {
  if (context.changed.empty()) return std::nullopt;
  return ChangedLines(context.git, context.workspace, context.changed, file);
}

std::vector<PlannedMutant> Planned(std::vector<Mutant> mutants,
                                   MutantLanguage language,
                                   std::string_view target) {
  std::vector<PlannedMutant> planned;
  planned.reserve(mutants.size());
  for (Mutant &mutant : mutants) {
    planned.push_back({.mutant = std::move(mutant),
                       .language = language,
                       .target = std::string(target)});
  }
  return planned;
}

// The sources of the modules that `source` extends, and those that they
// extend, which are in the directory.
absl::StatusOr<std::vector<std::string>> ExtendedSources(
    const std::string &directory, std::string_view source) {
  std::vector<std::string> sources;
  absl::btree_set<std::string> seen;
  std::vector<std::string> left = ExtendedModules(source);
  while (!left.empty()) {
    std::string name = std::move(left.back());
    left.pop_back();
    if (!seen.insert(name).second) continue;
    absl::StatusOr<std::string> text =
        ReadFileToString(absl::StrCat(directory, "/", name, ".tla"));
    if (absl::IsNotFound(text.status())) continue;  // one of TLC's own
    RETURN_IF_ERROR(text.status());
    absl::c_move(ExtendedModules(*text), std::back_inserter(left));
    sources.push_back(*std::move(text));
  }
  return sources;
}

// The definitions that a configuration of the directory names as a VIEW.
absl::StatusOr<std::vector<std::string>> ViewsIn(const std::string &directory) {
  ASSIGN_OR_RETURN(std::vector<std::string> names, ListNames(directory));
  std::vector<std::string> views;
  for (const std::string &name : names) {
    if (!absl::EndsWith(name, ".cfg")) continue;
    ASSIGN_OR_RETURN(std::string config,
                     ReadFileToString(absl::StrCat(directory, "/", name)));
    absl::c_move(ViewNames(config), std::back_inserter(views));
  }
  return views;
}

// Finds the mutants of C++ files one after another.
class CppFinder {
 public:
  CppFinder(const CandidateContext &context, const CppCandidateInput &input)
      : context_(context), input_(input) {}

  absl::Status Begin() {
    ASSIGN_OR_RETURN(std::string root, Info("execution_root"));
    execution_root_ = std::move(root);
    ASSIGN_OR_RETURN(std::string bin, Info("bazel-bin"));
    bin_ = absl::StrCat("bazel-out", std::string_view(bin).substr(std::min(
                                         bin.size(), bin.find("/bazel-out") +
                                                         kBazelOut.size())));
    return absl::OkStatus();
  }

  // Adds the mutants of the file, or the problem with it.
  absl::Status Find(const CppCandidateFile &candidate, CppCandidateList &out) {
    const GraphFile &file = candidate.file;
    ASSIGN_OR_RETURN(
        std::string source,
        ReadFileToString(absl::StrCat(context_.workspace, "/", file.file)));
    ASSIGN_OR_RETURN(std::optional<std::string> dump, AstDumpOf(file));
    if (!dump.has_value()) {
      out.problems.push_back(
          {.file = file.file, .why = "could not be parsed (above)"});
      return absl::OkStatus();
    }
    ASSIGN_OR_RETURN(AstDump ast, AstDump::Parse(*dump, file.file));
    // The text has a branch and the dump no function of it if, say, the header
    // is included where an #if is false.
    static const absl::NoDestructor<RE2> kBranch(R"(\bif\s*\()");
    if (absl::EndsWith(file.file, ".h") && ast.functions().empty() &&
        RE2::PartialMatch(source, *kBranch)) {
      out.problems.push_back({.file = file.file,
                              .why = "its text has an `if (` and the AST dump "
                                     "holds no function of it"});
      return absl::OkStatus();
    }
    ASSIGN_OR_RETURN(std::optional<std::vector<LineRange>> changed,
                     ChangedIn(context_, file.file));
    std::vector<Mutant> found = CppMutants(ast,
                                           {.file = file.file,
                                            .source = source,
                                            .rules = candidate.rules,
                                            .arid = input_.arid,
                                            .operators = input_.operators,
                                            .changed = changed},
                                           out.skipped);
    context_.log(absl::StrCat(file.file, ": ", ast.functions().size(),
                              " functions, ", found.size(), " mutants"));
    absl::c_move(Planned(std::move(found), MutantLanguage::kCpp, file.owner),
                 std::back_inserter(out.mutants));
    return absl::OkStatus();
  }

 private:
  static constexpr std::string_view kBazelOut = "/bazel-out";

  absl::StatusOr<std::string> Bazel(std::vector<std::string> arguments) {
    ProgramRequest request = {
        .argv = {input_.bazel.begin(), input_.bazel.end()},
        .directory = context_.workspace,
        .stdout_only = true};
    absl::c_move(arguments, std::back_inserter(request.argv));
    return OutputOfProgram(input_.host, request);
  }

  absl::StatusOr<std::string> Info(std::string_view key) {
    ASSIGN_OR_RETURN(std::string value, Bazel({"info", std::string(key)}));
    return std::string(absl::StripSuffix(value, "\n"));
  }

  // Builds what compiling the sources of the target needs, and downloads it: a
  // build with a remote cache leaves a generated header there, and clang then
  // takes the sysroot's older one. Those of the target that was built last are
  // the ones that stay, so a target is prepared again after another.
  absl::Status Prepare(const std::string &target) {
    if (prepared_ == target) return absl::OkStatus();
    RETURN_IF_ERROR(
        Bazel({"build", "--output_groups=compilation_prerequisites_INTERNAL_",
               "--remote_download_toplevel", target})
            .status());
    prepared_ = target;
    return absl::OkStatus();
  }

  absl::StatusOr<std::vector<std::string>> CommandOf(const GraphFile &file) {
    std::pair key(file.target, file.compile_source);
    auto known = commands_.find(key);
    if (known != commands_.end()) return known->second;
    ASSIGN_OR_RETURN(
        std::string actions,
        Bazel({"aquery", "--output=jsonproto",
               absl::StrCat("mnemonic(CppCompile, ", file.target, ")")}));
    ASSIGN_OR_RETURN(std::vector<std::string> command,
                     CompileArguments(actions, bin_, file.compile_source));
    commands_.emplace(std::move(key), command);
    return command;
  }

  // Nothing if clang refuses the file.
  absl::StatusOr<std::optional<std::string>> AstDumpOf(const GraphFile &file) {
    ASSIGN_OR_RETURN(std::vector<std::string> command, CommandOf(file));
    RETURN_IF_ERROR(Prepare(file.target));
    std::string_view scope =
        absl::StartsWith(file.file, "bedrock/") ? "bedrock::" : "dcfs::";
    absl::c_move(AstDumpArguments(file.compile_source, scope),
                 std::back_inserter(command));
    ASSIGN_OR_RETURN(ProgramOutcome outcome,
                     input_.host.Run({.argv = std::move(command),
                                      .directory = execution_root_,
                                      .stdout_only = true}));
    if (outcome.exit_code != 0) return std::nullopt;
    return std::move(outcome.output);
  }

  const CandidateContext &context_;
  const CppCandidateInput &input_;
  std::string execution_root_;
  std::string bin_;
  std::string prepared_;
  absl::btree_map<std::pair<std::string, std::string>, std::vector<std::string>>
      commands_;
};

}  // namespace

absl::StatusOr<std::vector<std::string>> ParseTlaScope(std::string_view text) {
  std::vector<std::string> modules;
  for (std::string_view line : absl::StrSplit(text, '\n')) {
    std::vector<std::string_view> words =
        absl::StrSplit(line.substr(0, line.find('#')), absl::ByAnyChar(" \t"),
                       absl::SkipEmpty());
    if (words.empty()) continue;
    if (words.size() != 2 || words[0] != "module") {
      return InvalidArgumentErrorBuilder()
             << "tla_scope.txt: cannot read `" << line << "`";
    }
    modules.emplace_back(words[1]);
  }
  return modules;
}

absl::StatusOr<std::vector<PlannedMutant>> TlaCandidates(
    const CandidateContext &context, const TlaCandidateInput &input) {
  std::vector<PlannedMutant> mutants;
  for (const std::string &file : input.modules) {
    std::string path = absl::StrCat(context.workspace, "/", file);
    absl::StatusOr<std::string> source = ReadFileToString(path);
    if (absl::IsNotFound(source.status())) {
      context.log(absl::StrCat(file, ": not in this tree, skipped"));
      continue;
    }
    RETURN_IF_ERROR(source.status());
    ASSIGN_OR_RETURN(std::optional<std::vector<LineRange>> changed,
                     ChangedIn(context, file));
    if (changed.has_value() && changed->empty()) continue;
    std::string directory = path.substr(0, path.rfind('/'));
    ASSIGN_OR_RETURN(std::vector<std::string> extended,
                     ExtendedSources(directory, *source));
    ASSIGN_OR_RETURN(std::vector<std::string> views, ViewsIn(directory));
    ASSIGN_OR_RETURN(std::vector<Mutant> found,
                     TlaMutants({.file = file,
                                 .source = *source,
                                 .extended = extended,
                                 .arid = &input.arid,
                                 .views = views,
                                 .sets = input.sets,
                                 .changed = changed}),
                     _.SetPrepend() << file << ": ");
    absl::c_move(Planned(std::move(found), MutantLanguage::kTla, ""),
                 std::back_inserter(mutants));
  }
  return mutants;
}

absl::StatusOr<GraphScope> ScopeFromGraph(ProgramHost &host,
                                          std::span<const std::string> bazel,
                                          const std::string &workspace,
                                          std::string_view prefix) {
  ProgramRequest query = {.argv = {bazel.begin(), bazel.end()},
                          .directory = workspace,
                          .stdout_only = true};
  for (std::string_view argument :
       {"query",
        "kind(\"cc_.* rule\", //bedrock/... + //dcfs/... + //fusewire/...)",
        "--output=streamed_jsonproto", "--noimplicit_deps"}) {
    query.argv.emplace_back(argument);
  }
  ASSIGN_OR_RETURN(std::string printed, OutputOfProgram(host, query));
  ASSIGN_OR_RETURN(std::vector<CppRule> rules, ParseCppRules(printed));
  ASSIGN_OR_RETURN(
      std::string listed,
      OutputOfProgram(host, {.argv = {"git", "ls-files", "-z", "--", "bedrock",
                                      "dcfs", "fusewire"},
                             .directory = workspace,
                             .stdout_only = true}));
  std::vector<std::string> files =
      absl::StrSplit(listed, '\0', absl::SkipEmpty());
  auto read = [&](std::string_view file) -> std::optional<std::string> {
    absl::StatusOr<std::string> text =
        ReadFileToString(absl::StrCat(workspace, "/", file));
    return text.ok() ? std::optional(*std::move(text)) : std::nullopt;
  };
  GraphFiles found = FilesToMutate(rules, files, prefix, read);
  GraphScope scope = {.files = {}, .problems = std::move(found.problems)};
  for (GraphFile &file : found.files) {
    scope.files.push_back({.file = std::move(file), .rules = {.all = true}});
  }
  return scope;
}

absl::StatusOr<CppCandidateList> CppCandidates(const CandidateContext &context,
                                               const CppCandidateInput &input) {
  CppFinder finder(context, input);
  RETURN_IF_ERROR(finder.Begin());
  CppCandidateList out;
  for (const CppCandidateFile &file : input.files) {
    RETURN_IF_ERROR(finder.Find(file, out));
  }
  return out;
}

namespace {

std::vector<std::string> StringsOf(simdjson::dom::array words) {
  std::vector<std::string> strings;
  for (simdjson::dom::element each : words) {
    std::string_view word;
    if (each.get(word) == simdjson::SUCCESS) strings.emplace_back(word);
  }
  return strings;
}

// Without the flags that name an output, or the source.
std::vector<std::string> WithoutOutputs(
    std::span<const std::string> arguments) {
  constexpr std::array<std::string_view, 3> kWithValue = {"-MF", "-o", "-c"};
  std::vector<std::string> kept;
  for (size_t i = 0; i < arguments.size(); ++i) {
    if (absl::c_contains(kWithValue, arguments[i])) {
      ++i;
    } else if (arguments[i] != "-MD") {
      kept.push_back(arguments[i]);
    }
  }
  return kept;
}

}  // namespace

absl::StatusOr<std::vector<std::string>> CompileArguments(
    std::string_view actions, std::string_view bin, std::string_view source) {
  simdjson::dom::parser parser;
  simdjson::dom::array listed;
  if (parser.parse(actions.data(), actions.size())
          .at_key("actions")
          .get(listed) != simdjson::SUCCESS) {
    return InternalErrorBuilder() << "an aquery without actions";
  }
  std::string built_in = absl::StrCat(bin, "/");
  for (simdjson::dom::element action : listed) {
    simdjson::dom::array words;
    if (action.at_key("arguments").get(words) != simdjson::SUCCESS) continue;
    std::vector<std::string> arguments = StringsOf(words);
    if (!absl::c_contains(arguments, source) ||
        absl::c_none_of(arguments, [&](const std::string &argument) {
          return absl::StrContains(argument, built_in);
        })) {
      continue;
    }
    return WithoutOutputs(arguments);
  }
  return NotFoundErrorBuilder()
         << "no action of " << bin << " compiles " << source;
}

}  // namespace dcfs
