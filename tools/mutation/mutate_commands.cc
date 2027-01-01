// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
#include "tools/mutation/mutate_commands.h"

#include <array>
#include <cstddef>
#include <cstdint>
#include <iterator>
#include <optional>
#include <span>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

#include "absl/algorithm/container.h"
#include "absl/container/btree_map.h"
#include "absl/container/btree_set.h"
#include "absl/status/status.h"
#include "absl/status/status_macros.h"
#include "absl/status/statusor.h"
#include "absl/strings/match.h"
#include "absl/strings/numbers.h"
#include "absl/strings/str_cat.h"
#include "absl/strings/str_join.h"
#include "absl/strings/str_split.h"
#include "absl/strings/strip.h"
#include "absl/time/time.h"
#include "bedrock/status.h"
#include "bedrock/testonly/files.h"
#include "simdjson.h"
#include "tools/mutation/candidates.h"
#include "tools/mutation/changed_lines.h"
#include "tools/mutation/cpp_arid.h"
#include "tools/mutation/cpp_mutants.h"
#include "tools/mutation/cpp_operators.h"
#include "tools/mutation/equivalent.h"
#include "tools/mutation/json_text.h"
#include "tools/mutation/killers.h"
#include "tools/mutation/mutant_record.h"
#include "tools/mutation/reach.h"
#include "tools/mutation/report.h"
#include "tools/mutation/rotation.h"
#include "tools/mutation/run_limits.h"
#include "tools/mutation/run_mutants.h"
#include "tools/mutation/scope_graph.h"
#include "tools/mutation/scratch_tree.h"
#include "tools/mutation/selection.h"
#include "tools/mutation/tla_rules.h"

namespace dcfs {
namespace {

constexpr int kDefaultSeed = 1;
// Of a sample. chosen: two mutants of each function are a run of a day.
constexpr int kDefaultPerFunction = 2;
// Of `changed`. chosen: a run that ends within the time budget.
constexpr int kDefaultBudget = 30;
constexpr int kDefaultBudgetMinutes = 120;

// The file, or nothing if no path is given or it is not there.
absl::StatusOr<std::string> ReadIfThere(const std::string &path) {
  if (path.empty()) return "";
  absl::StatusOr<std::string> text = ReadFileToString(path);
  if (absl::IsNotFound(text.status())) return "";
  return text;
}

absl::Status WriteIfAsked(const std::string &path, std::string_view text) {
  if (path.empty()) return absl::OkStatus();
  return WriteStringToFile(path, text);
}

// The count that a flag gives, of which 0 means that there is no bound.
std::optional<size_t> Bound(std::optional<int> given, int otherwise) {
  int count = given.value_or(otherwise);
  if (count <= 0) return std::nullopt;
  return static_cast<size_t>(count);
}

class MutateCommand {
 public:
  MutateCommand(const MutateFlags &flags,
                const MutateSurroundings &surroundings)
      : flags_(flags), surroundings_(surroundings) {}

  absl::StatusOr<int> Generate() {
    RETURN_IF_ERROR(NeedFlag("out", flags_.out));
    std::optional<PartOf> group;
    if (!flags_.group.empty()) {
      ASSIGN_OR_RETURN(group, GroupAlone());
    }
    ASSIGN_OR_RETURN(std::vector<PlannedMutant> found, Candidates());
    ASSIGN_OR_RETURN(std::vector<EquivalentMutant> entries, Equivalents());
    WarnOfEquivalents(entries, found);
    std::vector<PlannedMutant> mutants;
    if (group.has_value()) {
      ASSIGN_OR_RETURN(mutants, MutantsOfGroup(found, entries, *group));
    } else if (flags_.all) {
      mutants = found;
    } else {
      mutants = Sample(found, entries);
    }
    NumberMutants(mutants);
    RETURN_IF_ERROR(WriteStringToFile(flags_.out, MutantsJson(mutants)));
    absl::btree_map<std::string, int> by_operator;
    for (const PlannedMutant &planned : mutants) {
      ++by_operator[planned.mutant.operator_name];
    }
    Log(absl::StrCat(
        found.size(), " candidates, ", mutants.size(),
        group.has_value() ? absl::StrCat(" in group ", flags_.group) : " taken",
        ": ", absl::StrJoin(by_operator, ", ", absl::PairFormatter(" "))));
    return 0;
  }

  absl::StatusOr<int> Run() {
    RETURN_IF_ERROR(NeedFlag("mutants", flags_.mutants));
    ASSIGN_OR_RETURN(std::string json, ReadFileToString(flags_.mutants));
    ASSIGN_OR_RETURN(std::vector<PlannedMutant> mutants, ParseMutants(json));
    return RunThese(mutants, /*over_budget=*/0,
                    Deadline(flags_.time_budget.value_or(0)));
  }

  absl::StatusOr<int> Changed() {
    RETURN_IF_ERROR(NeedFlag("range", flags_.range));
    RETURN_IF_ERROR(NeedFlag("result", flags_.result));
    std::optional<size_t> budget = Bound(flags_.max_mutants, kDefaultBudget);
    int seed = flags_.seed.value_or(kDefaultSeed);
    int minutes = flags_.time_budget.value_or(kDefaultBudgetMinutes);
    Log(absl::StrCat("seed ", seed, ", budget ", budget.value_or(0),
                     " mutants (0 is none), ", minutes,
                     " minutes (0 is no limit), shard ",
                     flags_.shard.empty() ? "all" : flags_.shard));
    // From here, so that the first build is in the budget.
    absl::StatusOr<std::optional<absl::Time>> deadline = Deadline(minutes);
    ASSIGN_OR_RETURN(std::vector<PlannedMutant> found, Candidates());
    ASSIGN_OR_RETURN(std::vector<EquivalentMutant> entries, Equivalents());
    ChangedSelection selection = SelectChanged(found, entries, seed, budget);
    Log(absl::StrCat(found.size(), " mutants in the changed functions: ",
                     selection.suppressed.size(), " suppressed, ",
                     selection.chosen.size(), " to run, ", selection.not_run,
                     " not run"));
    if (found.empty()) {
      surroundings_.run.print(
          "no mutants: the range touches no function in scope\n");
      return 0;
    }
    std::vector<PlannedMutant> mutants = std::move(selection.chosen);
    absl::c_move(selection.suppressed, std::back_inserter(mutants));
    NumberMutants(mutants);
    RETURN_IF_ERROR(WriteStringToFile(
        absl::StrCat(flags_.result, ".mutants.json"), MutantsJson(mutants)));
    return RunThese(mutants, selection.not_run, deadline);
  }

  // The report of result files, or of the shards of one run, whose problems
  // make the exit code 1.
  absl::StatusOr<int> Report(const std::vector<std::string> &files) {
    if (files.empty() && flags_.shards_dir.empty()) {
      return InvalidArgumentErrorBuilder()
             << "report: name result files or --shards_dir";
    }
    ShardResults shards;
    if (!flags_.shards_dir.empty()) {
      constexpr std::array kLanguages = {MutantLanguage::kCpp};
      ASSIGN_OR_RETURN(shards, ReadShards(flags_.shards_dir, kLanguages));
    }
    for (const std::string &file : files) {
      ASSIGN_OR_RETURN(std::string json, ReadFileToString(file));
      ASSIGN_OR_RETURN(std::vector<MutantResult> results, ParseResults(json));
      absl::c_move(results, std::back_inserter(shards.results));
    }
    RETURN_IF_ERROR(
        WriteIfAsked(flags_.merged_out, ResultsJson(shards.results)));
    ASSIGN_OR_RETURN(std::string left_out, ReadIfThere(flags_.plan_problems));
    std::vector<std::string> files_left_out =
        absl::StrSplit(left_out, '\n', absl::SkipWhitespace());
    ASSIGN_OR_RETURN(SkippedCounts skipped, ReadSkipped());
    surroundings_.run.print(MutationReport({.results = shards.results,
                                            .problems = shards.problems,
                                            .files_left_out = files_left_out,
                                            .skipped = std::move(skipped)}));
    return shards.problems.empty() ? 0 : 1;
  }

  absl::StatusOr<int> Rotation() {
    ASSIGN_OR_RETURN(PartOf group, ParsePart(flags_.group),
                     _.SetPrepend() << "--group ");
    RETURN_IF_ERROR(NeedFlag("shards_dir", flags_.shards_dir));
    RETURN_IF_ERROR(NeedFlag("groups_dir", flags_.groups_dir));
    constexpr std::array kLanguages = {MutantLanguage::kCpp,
                                       MutantLanguage::kTla};
    ASSIGN_OR_RETURN(ShardResults shards,
                     ReadShards(flags_.shards_dir, kLanguages));
    ASSIGN_OR_RETURN(GroupResults groups,
                     ReadGroups(flags_.groups_dir, group.count));
    std::optional<std::vector<MutantResult>> previous;
    if (auto found = groups.find(group.part); found != groups.end()) {
      previous = found->second;
    }
    // An incomplete run leaves the group's last results for the badge, and for
    // the next run to be compared with.
    if (shards.problems.empty()) {
      groups[group.part] = shards.results;
      RETURN_IF_ERROR(
          WriteIfAsked(flags_.merged_out, ResultsJson(shards.results)));
    }
    RETURN_IF_ERROR(WriteIfAsked(flags_.survivors_out,
                                 LinesText(SurvivorLines(shards.results))));
    surroundings_.run.print(
        RotationReport({.group = group,
                        .shards = shards,
                        .previous = previous,
                        .previous_label = flags_.previous_label,
                        .groups_with_results = groups.size()}));
    if (std::optional<std::string> badge = BadgeInput(groups, group.count)) {
      RETURN_IF_ERROR(WriteIfAsked(flags_.badge_out, *badge));
    }
    return shards.problems.empty() ? 0 : kMutateError;
  }

  absl::StatusOr<int> Reach() {
    RETURN_IF_ERROR(NeedFlag("out", flags_.out));
    RETURN_IF_ERROR(NeedFlag("testlogs", flags_.testlogs));
    ASSIGN_OR_RETURN(std::string events, ReadFileToString(flags_.bep));
    auto read = [](const std::string &path) -> std::optional<std::string> {
      absl::StatusOr<std::string> text = ReadFileToString(path);
      return text.ok() ? std::optional(*std::move(text)) : std::nullopt;
    };
    auto lcov = [&](std::string_view label) {
      std::vector<std::string_view> parts =
          absl::StrSplit(absl::StripPrefix(label, "//"), ':');
      return read(absl::StrCat(flags_.testlogs, "/", absl::StrJoin(parts, "/"),
                               "/coverage.dat"));
    };
    auto line_count = [&](std::string_view file) -> std::optional<int> {
      std::optional<std::string> text =
          read(absl::StrCat(flags_.workspace, "/", file));
      if (!text.has_value()) return std::nullopt;
      return static_cast<int>(absl::c_count(*text, '\n'));
    };
    std::vector<std::string> notes;
    ReachTable table = MakeReachTable(
        TestsOfRun(events), {.lcov = lcov, .line_count = line_count}, notes);
    for (const std::string &note : notes) Log(note);
    RETURN_IF_ERROR(WriteStringToFile(flags_.out, ReachJson(table)));
    Log(absl::StrCat("reach: ", table.tests.size(), " tests with lines, ",
                     table.unknown.size(), " unknown, ", table.lines.size(),
                     " lines"));
    return 0;
  }

 private:
  void Log(std::string_view line) const { surroundings_.run.log(line); }

  static absl::Status NeedFlag(std::string_view name, std::string_view value) {
    if (!value.empty()) return absl::OkStatus();
    return InvalidArgumentErrorBuilder() << "needs --" << name;
  }

  absl::StatusOr<MutantLanguage> Language() const {
    std::optional<MutantLanguage> language = LanguageNamed(flags_.lang);
    if (language.has_value()) return *language;
    return InvalidArgumentErrorBuilder()
           << "--lang is cpp or tla, not `" << flags_.lang << "`";
  }

  // The path of the flag, or `name` in the workspace.
  std::string PathOr(const std::string &given, std::string_view name) const {
    if (!given.empty()) return given;
    return absl::StrCat(flags_.workspace, "/tools/mutation/", name);
  }

  // --group, with which no choice has a place.
  absl::StatusOr<PartOf> GroupAlone() const {
    using Choice = std::pair<std::string_view, bool>;
    for (auto [name, given] :
         {Choice("seed", flags_.seed.has_value()),
          Choice("per_function", flags_.per_function.has_value()),
          Choice("max_mutants", flags_.max_mutants.has_value()),
          Choice("all", flags_.all), Choice("range", !flags_.range.empty())}) {
      if (given) {
        return InvalidArgumentErrorBuilder()
               << "--group takes every mutant of the group: no --" << name;
      }
    }
    ASSIGN_OR_RETURN(PartOf group, ParsePart(flags_.group),
                     _.SetPrepend() << "--group ");
    return group;
  }

  std::vector<PlannedMutant> Sample(std::span<const PlannedMutant> found,
                                    std::span<const EquivalentMutant> entries) {
    int seed = flags_.seed.value_or(kDefaultSeed);
    std::optional<size_t> per_function =
        Bound(flags_.per_function, kDefaultPerFunction);
    Log(absl::StrCat("seed ", seed, " (--seed), per function ",
                     per_function.value_or(0),
                     " (--per_function, 0 is no bound)"));
    // The equivalent ones are out first, so that they take no place of a live
    // one, and go along, so that `run` counts them.
    auto [live, suppressed] = SplitEquivalents(found, entries);
    std::vector<PlannedMutant> sample = SampleMutants(live, seed, per_function);
    if (std::optional<size_t> count = Bound(flags_.max_mutants, 0)) {
      sample = TakeInTurns(sample, *count, seed);
    }
    absl::c_move(suppressed, std::back_inserter(sample));
    SortBySource(sample);
    return sample;
  }

  // Those of the language of --lang.
  absl::StatusOr<std::vector<EquivalentMutant>> Equivalents() const {
    ASSIGN_OR_RETURN(std::vector<EquivalentMutant> entries, AllEquivalents());
    bool tla = flags_.lang == LanguageName(MutantLanguage::kTla);
    std::erase_if(entries, [&](const EquivalentMutant &entry) {
      return absl::EndsWith(entry.file, ".tla") != tla;
    });
    return entries;
  }

  absl::StatusOr<std::vector<EquivalentMutant>> AllEquivalents() const {
    ASSIGN_OR_RETURN(std::string text,
                     ReadIfThere(PathOr(flags_.equivalent, "equivalent.txt")));
    return ParseEquivalents(text);
  }

  void WarnOfEquivalents(std::span<const EquivalentMutant> entries,
                         std::span<const PlannedMutant> found) const {
    // An entry of an operator that was not asked for matches nothing, which
    // tells nothing of its code.
    if (!flags_.operators.empty()) return;
    for (const std::string &warning : EquivalentWarnings(entries, found)) {
      Log(warning);
    }
  }

  absl::StatusOr<std::vector<PlannedMutant>> Candidates() {
    CandidateContext context = {.workspace = flags_.workspace,
                                .changed = {},
                                .git = surroundings_.git,
                                .log = surroundings_.run.log};
    if (!flags_.range.empty()) {
      ASSIGN_OR_RETURN(
          KnownRange known,
          KnownRangeOf(surroundings_.git, flags_.workspace, flags_.range));
      // A run that is narrower than the push is never silent.
      if (!known.note.empty()) Log(absl::StrCat("mutate: ", known.note));
      context.changed = std::move(known.range);
    }
    ASSIGN_OR_RETURN(MutantLanguage language, Language());
    if (language == MutantLanguage::kTla) return FindTla(context);
    return FindCpp(context);
  }

  absl::StatusOr<std::vector<PlannedMutant>> FindTla(
      const CandidateContext &context) {
    std::vector<std::string> modules = flags_.modules;
    for (const std::string &module : modules) {
      RETURN_IF_ERROR(
          ReadFileToString(absl::StrCat(flags_.workspace, "/", module))
              .status());
    }
    if (modules.empty()) {
      ASSIGN_OR_RETURN(std::string scope,
                       ReadFileToString(PathOr(flags_.scope, "tla_scope.txt")));
      ASSIGN_OR_RETURN(modules, ParseTlaScope(scope));
    }
    ASSIGN_OR_RETURN(std::string arid_text,
                     ReadFileToString(PathOr(flags_.arid, "tla_arid.txt")));
    ASSIGN_OR_RETURN(TlaAridRules arid, TlaAridRules::Parse(arid_text));
    ASSIGN_OR_RETURN(std::string sets_text,
                     ReadFileToString(PathOr(flags_.sets, "tla_sets.txt")));
    ASSIGN_OR_RETURN(std::vector<std::vector<std::string>> sets,
                     ParseTlaSets(sets_text));
    return TlaCandidates(context,
                         {.modules = modules, .arid = arid, .sets = sets});
  }

  absl::StatusOr<std::vector<CppOperator>> Operators() const {
    std::vector<CppOperator> operators;
    for (const std::string &name : flags_.operators) {
      std::optional<CppOperator> named = CppOperatorNamed(name);
      if (!named.has_value()) {
        return InvalidArgumentErrorBuilder() << "no operator " << name;
      }
      operators.push_back(*named);
    }
    if (operators.empty()) {
      operators.assign(kDefaultCppOperators.begin(),
                       kDefaultCppOperators.end());
    }
    return operators;
  }

  absl::StatusOr<GraphScope> CppScope() const {
    if (flags_.from_graph) {
      return ScopeFromGraph(surroundings_.host, flags_.bazel, flags_.workspace,
                            flags_.files);
    }
    ASSIGN_OR_RETURN(std::string text,
                     ReadFileToString(PathOr(flags_.scope, "scope.txt")));
    ASSIGN_OR_RETURN(std::vector<CppScopeFile> files, ParseCppScope(text));
    GraphScope scope;
    for (CppScopeFile &file : files) {
      scope.files.push_back({.file = {.file = file.file,
                                      .owner = file.target,
                                      .compile_source = file.file,
                                      .target = file.target},
                             .rules = std::move(file.rules)});
    }
    return scope;
  }

  absl::StatusOr<std::vector<PlannedMutant>> FindCpp(
      const CandidateContext &context) {
    ASSIGN_OR_RETURN(std::vector<CppOperator> operators, Operators());
    ASSIGN_OR_RETURN(std::string arid_text,
                     ReadFileToString(PathOr(flags_.arid, "arid.txt")));
    ASSIGN_OR_RETURN(CppAridRules arid, CppAridRules::Parse(arid_text));
    ASSIGN_OR_RETURN(GraphScope scope, CppScope());
    ASSIGN_OR_RETURN(CppCandidateList found,
                     CppCandidates(context, {.host = surroundings_.host,
                                             .bazel = flags_.bazel,
                                             .files = scope.files,
                                             .arid = arid,
                                             .operators = operators}));
    // A file of the graph that has no mutants is named. One of scope.txt, which
    // a person wrote, must have them.
    if (!flags_.from_graph && !found.problems.empty()) {
      const FileProblem &first = found.problems.front();
      return InternalErrorBuilder()
             << "clang failed on " << first.file << ": " << first.why;
    }
    absl::c_move(found.problems, std::back_inserter(scope.problems));
    std::vector<std::string> problems;
    for (const FileProblem &problem : scope.problems) {
      problems.push_back(absl::StrCat(problem.file, ": ", problem.why));
      Log(absl::StrCat("NOT MUTATED ", problems.back()));
    }
    RETURN_IF_ERROR(WriteIfAsked(flags_.problems_out, LinesText(problems)));
    JsonObject skipped;
    for (const auto &[reason, count] : found.skipped) {
      Log(absl::StrCat("no mutant made for ", count, ": ", reason));
      skipped.AddNumber(reason, count);
    }
    RETURN_IF_ERROR(WriteIfAsked(flags_.skipped_out,
                                 absl::StrCat(skipped.ToString(), "\n")));
    return std::move(found.mutants);
  }

  absl::StatusOr<SkippedCounts> ReadSkipped() const {
    ASSIGN_OR_RETURN(std::string text, ReadIfThere(flags_.plan_skipped));
    SkippedCounts skipped;
    if (text.empty()) return skipped;
    simdjson::dom::parser parser;
    simdjson::dom::object counts;
    if (parser.parse(text).get(counts) != simdjson::SUCCESS) {
      return InvalidArgumentErrorBuilder()
             << flags_.plan_skipped << " is not a JSON object";
    }
    for (auto [reason, value] : counts) {
      int64_t count = 0;
      if (value.get(count) == simdjson::SUCCESS) {
        skipped[std::string(reason)] = static_cast<int>(count);
      }
    }
    return skipped;
  }

  absl::StatusOr<std::optional<absl::Time>> Deadline(int minutes) const {
    if (minutes <= 0) return std::nullopt;
    ASSIGN_OR_RETURN(absl::Time now, surroundings_.run.clock());
    return now + absl::Minutes(minutes);
  }

  // The part of `whole` that --only, --shard and --sample name.
  absl::StatusOr<SplitMutants> Mine(
      const std::vector<PlannedMutant> &whole) const {
    std::vector<PlannedMutant> mine = whole;
    if (!flags_.only.empty()) {
      absl::btree_set<int> ids;
      for (std::string_view text : absl::StrSplit(flags_.only, ',')) {
        int id = 0;
        if (!absl::SimpleAtoi(text, &id)) {
          return InvalidArgumentErrorBuilder()
                 << "--only wants ids, not `" << text << "`";
        }
        ids.insert(id);
      }
      std::erase_if(mine, [&](const PlannedMutant &planned) {
        return !ids.contains(planned.id);
      });
    }
    if (!flags_.shard.empty()) {
      ASSIGN_OR_RETURN(PartOf shard, ParsePart(flags_.shard),
                       _.SetPrepend() << "--shard ");
      mine = ShardOf(mine, shard);
    }
    ASSIGN_OR_RETURN(std::vector<EquivalentMutant> entries, AllEquivalents());
    SplitMutants split = SplitEquivalents(mine, entries);
    if (flags_.sample > 0) {
      split.live = TakeInTurns(split.live, static_cast<size_t>(flags_.sample),
                               flags_.seed.value_or(kDefaultSeed));
    }
    return split;
  }

  // Of the mutants that the last run of --group killed.
  absl::StatusOr<absl::btree_map<MutantIdentity, std::string>> LastKillers()
      const {
    absl::btree_map<MutantIdentity, std::string> killers;
    if (flags_.groups_dir.empty()) return killers;
    ASSIGN_OR_RETURN(PartOf group, ParsePart(flags_.group),
                     _.SetPrepend() << "--group ");
    ASSIGN_OR_RETURN(GroupResults groups,
                     ReadGroups(flags_.groups_dir, group.count));
    for (const MutantResult &last : groups[group.part]) {
      if (last.status != MutantStatus::kKilled || last.killer.empty()) continue;
      killers.emplace(IdentityOf(last.planned), last.killer);
    }
    Log(absl::StrCat("the last run killed ", killers.size(),
                     " mutants, whose killers run first"));
    return killers;
  }

  absl::StatusOr<int> RunThese(
      const std::vector<PlannedMutant> &whole, size_t over_budget,
      absl::StatusOr<std::optional<absl::Time>> deadline) {
    RETURN_IF_ERROR(NeedFlag("result", flags_.result));
    RETURN_IF_ERROR(deadline.status());
    ASSIGN_OR_RETURN(SplitMutants mine, Mine(whole));
    if (!flags_.manifest_out.empty()) {
      std::vector<PlannedMutant> covered = mine.live;
      absl::c_copy(mine.suppressed, std::back_inserter(covered));
      RETURN_IF_ERROR(WriteStringToFile(
          flags_.manifest_out, ManifestJson(ManifestOf(covered, whole))));
    }
    ASSIGN_OR_RETURN(auto last_killers, LastKillers());
    RunOptions options = {
        .bazel = {.argv = flags_.bazel, .jobs = flags_.jobs},
        .phases = ParsePhases(flags_.killers),
        .time_limit = absl::Seconds(flags_.timeout),
        .baseline_time_limit = absl::Seconds(flags_.baseline_timeout),
        .baseline = flags_.baseline,
        .deadline = *deadline,
        .outside_tests = flags_.outside_tests,
        .count_killers = flags_.count_killers,
        .batch_size = Bound(flags_.batch, 1).value_or(1),
        .last_killers = std::move(last_killers),
        .trim_disk_cache = flags_.trim_disk_cache,
        .show_output = flags_.show_output};
    if (options.phases.empty()) {
      if (flags_.tier != "small" && flags_.tier != "medium") {
        return InvalidArgumentErrorBuilder()
               << "--tier is small or medium, not `" << flags_.tier << "`";
      }
      MutantLanguage language =
          whole.empty() ? MutantLanguage::kCpp : whole.front().language;
      options.phases = DefaultPhases(language, flags_.tier == "small");
    }
    ReachTable reach;
    if (!flags_.reach.empty()) {
      if (flags_.count_killers) {
        return InvalidArgumentErrorBuilder()
               << "--reach does not count killers: leave out --count_killers";
      }
      ASSIGN_OR_RETURN(std::string json, ReadFileToString(flags_.reach));
      ASSIGN_OR_RETURN(reach, ParseReach(json));
      options.reach = &reach;
    }
    std::vector<MutantResult> results;
    results.reserve(mine.suppressed.size());
    for (const PlannedMutant &planned : mine.suppressed) {
      results.push_back(
          {.planned = planned, .status = MutantStatus::kSuppressed});
    }
    ASSIGN_OR_RETURN(RunResults run, RunInCopy(mine.live, options, results));
    run.not_run.budget = over_budget;
    absl::c_move(run.results, std::back_inserter(results));
    RETURN_IF_ERROR(WriteStringToFile(flags_.result, ResultsJson(results)));
    return Finish(results, run);
  }

  // Runs the mutants in a copy of the tree, which is deleted whatever happens.
  absl::StatusOr<RunResults> RunInCopy(
      std::span<const PlannedMutant> mutants, const RunOptions &options,
      std::span<const MutantResult> suppressed) {
    ASSIGN_OR_RETURN(ScratchTree tree, ScratchTree::Create(flags_.scratch));
    auto save = [&](std::span<const MutantResult> so_far) {
      std::vector<MutantResult> all(suppressed.begin(), suppressed.end());
      absl::c_copy(so_far, std::back_inserter(all));
      return WriteStringToFile(flags_.result, ResultsJson(all));
    };
    absl::Status copied = tree.CopyFrom(surroundings_.host, flags_.workspace);
    absl::StatusOr<RunResults> run =
        copied.ok() ? RunMutants({.mutants = mutants,
                                  .options = options,
                                  .host = surroundings_.host,
                                  .tree = tree,
                                  .surroundings = surroundings_.run,
                                  .save = save})
                    : absl::StatusOr<RunResults>(copied);
    LogIfFailed(tree.Remove(surroundings_.host), "the copy of the tree stays");
    return run;
  }

  // Prints and writes what the run found.
  absl::StatusOr<int> Finish(std::span<const MutantResult> results,
                             const RunResults &run) {
    std::string table = SummaryTable(results, run.seconds, run.not_run);
    Log(table);
    std::vector<std::string> survivors = SurvivorLines(results);
    surroundings_.run.print(LinesText(survivors));
    surroundings_.run.print(LinesText(WhoNoticesLines(results)));
    RETURN_IF_ERROR(WriteIfAsked(flags_.survivors_out, LinesText(survivors)));
    RETURN_IF_ERROR(
        WriteIfAsked(flags_.summary_out, absl::StrCat(table, "\n")));
    auto any = [&](MutantStatus status) {
      return absl::c_any_of(results, [status](const MutantResult &result) {
        return result.status == status;
      });
    };
    // A nearly full disk is an error, or a nightly run would mark its commits
    // as done.
    if (run.not_run.disk > 0 || any(MutantStatus::kError)) return kMutateError;
    bool survived = any(MutantStatus::kSurvived);
    return flags_.fail_on_survivor && survived ? kMutateSurvivor : 0;
  }

  const MutateFlags &flags_;
  const MutateSurroundings &surroundings_;
};

}  // namespace

absl::StatusOr<int> RunMutateCommand(std::string_view command,
                                     const std::vector<std::string> &files,
                                     const MutateFlags &flags,
                                     const MutateSurroundings &surroundings) {
  MutateCommand run(flags, surroundings);
  if (command == "report") return run.Report(files);
  if (!files.empty()) {
    return InvalidArgumentErrorBuilder()
           << command << " takes no argument: " << files.front();
  }
  if (command == "generate") return run.Generate();
  if (command == "run") return run.Run();
  if (command == "changed") return run.Changed();
  if (command == "rotation") return run.Rotation();
  if (command == "reach") return run.Reach();
  return InvalidArgumentErrorBuilder() << "no command `" << command << "`";
}

}  // namespace dcfs
