// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
#include "tools/mutation/report.h"

#include <algorithm>
#include <array>
#include <cstddef>
#include <iterator>
#include <optional>
#include <span>
#include <string>
#include <string_view>
#include <tuple>
#include <utility>
#include <vector>

#include "absl/algorithm/container.h"
#include "absl/base/nullability.h"
#include "absl/container/btree_map.h"
#include "absl/strings/str_cat.h"
#include "absl/strings/str_format.h"
#include "absl/strings/str_replace.h"
#include "absl/types/optional_ref.h"
#include "tools/mutation/mutant.h"
#include "tools/mutation/mutant_record.h"
#include "tools/mutation/one_line.h"

namespace dcfs {
namespace {

// The columns of the table.
constexpr std::array kColumns = {
    MutantStatus::kKilled,     MutantStatus::kSurvived, MutantStatus::kInvalid,
    MutantStatus::kSuppressed, MutantStatus::kError,    MutantStatus::kFlaky};

// How much of a text a line quotes. chosen: with the rest of the line it fits a
// line of a log.
constexpr size_t kQuotedTokens = 70;
constexpr size_t kQuotedCondition = 100;
constexpr size_t kQuotedInList = 60;
constexpr size_t kQuotedError = 300;

using StatusCounts = absl::btree_map<MutantStatus, int>;

std::string TableRow(std::string_view name, const StatusCounts &counts) {
  std::string row = absl::StrCat("| ", name, " |");
  for (MutantStatus status : kColumns) {
    auto found = counts.find(status);
    absl::StrAppend(&row, " ", found == counts.end() ? 0 : found->second, " |");
  }
  int total = 0;
  for (const auto &[status, count] : counts) total += count;
  absl::StrAppend(&row, " ", total, " |\n");
  return row;
}

std::string_view Plural(size_t count) { return count == 1 ? "" : "s"; }

// `file:line in function: op`.
std::string Place(const Mutant &mutant) {
  return absl::StrCat(mutant.file, ":", mutant.line, " in ", mutant.function,
                      ": ", mutant.op);
}

std::string PlaceAndText(const MutantResult &result) {
  const Mutant &mutant = result.planned.mutant;
  return absl::StrCat(Place(mutant), ": `",
                      OneLine(mutant.before, kQuotedInList), "`");
}

// What a result that is neither killed nor a survivor has to say.
std::optional<std::string> TroubleLine(const MutantResult &result) {
  const Mutant &mutant = result.planned.mutant;
  if (result.status == MutantStatus::kInvalid &&
      result.planned.language == MutantLanguage::kTla) {
    return absl::StrCat("INVALID ", Place(mutant), ": ",
                        OneLine(result.detail, kQuotedCondition));
  }
  std::string name = absl::StrCat("mutant ", result.planned.id, " ",
                                  mutant.file, ":", mutant.line);
  if (result.status == MutantStatus::kFlaky) {
    return absl::StrCat("FLAKY ", name, " in ", mutant.function, ": ",
                        result.killer, " failed once and passed on a rerun");
  }
  if (result.status == MutantStatus::kError) {
    size_t cut =
        result.tail.size() - std::min(result.tail.size(), kQuotedError);
    return absl::StrCat(
        "ERROR ", name, ": ",
        absl::StrReplaceAll(result.tail.substr(cut), {{"\n", " "}}));
  }
  return std::nullopt;
}

// Which tests a mutant that nobody notices got through: how far they reach is
// what the branch is deleted on.
std::string TestsThatRan(absl::optional_ref<const TestsRun> run) {
  if (!run.has_value()) return "(which tests ran is not recorded)";
  std::string outside =
      run->outside == 0
          ? absl::StrCat("and no test of //test (the ", run->outside_small,
                         " small ones that run a daemon only with "
                         "--outside_tests)")
          : absl::StrCat("and the ", run->outside,
                         " small tests of //test that run a daemon");
  return absl::StrCat(
      "by the usual killers (the small tests of //dcfs and the trace test, ",
      run->inside, " of them linking the library), ", outside, "; never the ",
      run->medium, " medium, ", run->large, " large and ", run->enormous,
      " enormous tests that run a daemon");
}

struct NoticedMutants {
  // By which tests ran, which differs from library to library.
  std::vector<std::pair<std::string, std::vector<const MutantResult *>>> nobody;
  std::vector<const MutantResult *> inside;
  std::vector<const MutantResult *> outside;
  std::vector<const MutantResult *> unknown;
  bool any = false;
  bool outside_ran = false;
};

NoticedMutants Noticed(std::span<const MutantResult> results) {
  NoticedMutants noticed;
  for (const MutantResult &result : results) {
    bool survived = result.status == MutantStatus::kSurvived;
    if (!result.planned.drops_branch() ||
        (!survived && result.status != MutantStatus::kKilled)) {
      continue;
    }
    noticed.any = true;
    noticed.outside_ran = noticed.outside_ran || result.outside_ran;
    if (survived) {
      std::string tests = TestsThatRan(result.tests_run);
      auto same = absl::c_find_if(noticed.nobody, [&](const auto &some) {
        return some.first == tests;
      });
      if (same == noticed.nobody.end()) {
        same = noticed.nobody.insert(same, {tests, {}});
      }
      same->second.push_back(&result);
    } else if (result.killer_kind == TestKind::kInside) {
      noticed.inside.push_back(&result);
    } else if (result.killer_kind == TestKind::kOutside) {
      noticed.outside.push_back(&result);
    } else {
      noticed.unknown.push_back(&result);
    }
  }
  return noticed;
}

std::string InsideLine(const MutantResult &result) {
  std::string how = absl::StrCat("killed by ", result.killer, "; not counted");
  if (result.killers.has_value()) {
    size_t count = result.killers->size();
    how = absl::StrCat(count, " test", Plural(count));
  }
  return absl::StrCat(
      "  ", PlaceAndText(result), ": ", how,
      result.outside_unknown ? "; outside tests not known to pass" : "");
}

std::string Fenced(std::string_view heading,
                   std::span<const std::string> lines) {
  return absl::StrCat("\n## ", heading, "\n\n```\n", LinesText(lines), "```\n");
}

}  // namespace

std::string LinesText(std::span<const std::string> lines) {
  std::string text;
  for (const std::string &line : lines) absl::StrAppend(&text, line, "\n");
  return text;
}

std::string SummaryTable(std::span<const MutantResult> results,
                         std::optional<double> seconds, const NotRun &not_run) {
  constexpr double kSecondsPerHour = 3600;
  absl::btree_map<std::string, StatusCounts> by_operator;
  StatusCounts total;
  int ran = 0;
  double sum = 0;
  for (const MutantResult &result : results) {
    ++by_operator[result.planned.mutant.operator_name][result.status];
    ++total[result.status];
    if (result.status == MutantStatus::kSuppressed) continue;
    ++ran;
    sum += result.seconds;
  }
  std::string table = "| operator |";
  std::string rule = "|---|";
  for (MutantStatus status : kColumns) {
    absl::StrAppend(&table, " ", StatusName(status), " |");
    absl::StrAppend(&rule, "---:|");
  }
  absl::StrAppend(&table, " total |\n", rule, "---:|\n");
  for (const auto &[name, counts] : by_operator) {
    absl::StrAppend(&table, TableRow(name, counts));
  }
  using NotRunBecause = std::pair<size_t, std::string_view>;
  double took = seconds.value_or(sum);
  absl::StrAppend(
      &table, TableRow("**all**", total), "\n",
      absl::StrFormat("%d mutants ran in %.0fs: %.1f mutants per hour", ran,
                      took, took > 0 ? ran * kSecondsPerHour / took : 0));
  for (auto [count, why] : {NotRunBecause(not_run.budget, "over the budget"),
                            NotRunBecause(not_run.time, "time budget"),
                            NotRunBecause(not_run.disk, "disk nearly full")}) {
    if (count > 0) absl::StrAppend(&table, "; ", count, " not run (", why, ")");
  }
  return table;
}

std::string SurvivorLine(const MutantResult &result) {
  const Mutant &mutant = result.planned.mutant;
  std::string line = absl::StrCat("SURVIVOR ", Place(mutant), ": `");
  if (result.planned.drops_branch()) {
    // What replaces the condition has all of it.
    return absl::StrCat(line, OneLine(mutant.before, kQuotedCondition), "`");
  }
  auto [before, after] =
      TokenDiff(result.planned.language, mutant.before, mutant.replacement);
  return absl::StrCat(line, OneLine(before, kQuotedTokens), "` -> `",
                      OneLine(after, kQuotedTokens), "`");
}

std::vector<std::string> SurvivorLines(std::span<const MutantResult> results) {
  absl::btree_map<std::pair<std::string, std::string>,
                  std::vector<const MutantResult *>>
      by_function;
  std::vector<std::string> trouble;
  for (const MutantResult &result : results) {
    const Mutant &mutant = result.planned.mutant;
    if (result.status == MutantStatus::kSurvived) {
      by_function[{mutant.file, mutant.function}].push_back(&result);
    } else if (std::optional<std::string> line = TroubleLine(result)) {
      trouble.push_back(*std::move(line));
    }
  }
  std::vector<std::string> lines;
  for (auto &[where, some] : by_function) {
    lines.push_back(absl::StrCat("== ", where.first, " ", where.second, ": ",
                                 some.size(), " survivor",
                                 Plural(some.size())));
    absl::c_stable_sort(some, [](const MutantResult *absl_nonnull a,
                                 const MutantResult *absl_nonnull b) {
      return a->planned.mutant.line < b->planned.mutant.line;
    });
    for (const MutantResult *result : some) {
      lines.push_back(SurvivorLine(*result));
    }
  }
  absl::c_move(trouble, std::back_inserter(lines));
  return lines;
}

std::vector<std::string> WhoNoticesLines(
    std::span<const MutantResult> results) {
  NoticedMutants noticed = Noticed(results);
  if (!noticed.any) return {};
  std::vector<std::string> lines;
  if (noticed.nobody.empty()) lines.emplace_back("== nobody notices (0)");
  for (const auto &[tests, some] : noticed.nobody) {
    lines.push_back(
        absl::StrCat("== nobody notices (", some.size(), ") ", tests));
    for (const MutantResult *result : some) {
      lines.push_back(absl::StrCat("  ", PlaceAndText(*result)));
    }
  }
  lines.push_back(absl::StrCat(
      "== only tests that link the library notice (", noticed.inside.size(),
      ")", noticed.outside_ran ? "" : "; no outside test was run"));
  for (const MutantResult *result : noticed.inside) {
    lines.push_back(InsideLine(*result));
  }
  lines.push_back(absl::StrCat("== tests of the finished daemon notice (",
                               noticed.outside.size(), ")"));
  for (const MutantResult *result : noticed.outside) {
    lines.push_back(
        absl::StrCat("  ", PlaceAndText(*result), ": ", result->killer));
  }
  if (noticed.unknown.empty()) return lines;
  lines.push_back(
      absl::StrCat("== killed, kind unknown (", noticed.unknown.size(), ")"));
  for (const MutantResult *result : noticed.unknown) {
    lines.push_back(absl::StrCat("  ", PlaceAndText(*result)));
  }
  return lines;
}

std::string MutationReport(const ReportInput &input) {
  std::vector<std::string> survivors = SurvivorLines(input.results);
  auto count = absl::c_count_if(input.results, [](const MutantResult &result) {
    return result.status == MutantStatus::kSurvived;
  });
  std::string report = absl::StrCat(
      "## Mutation results\n\n", SummaryTable(input.results), "\n",
      Fenced(absl::StrCat("Survivors by function (", count, ")"), survivors));
  std::vector<std::string> who = WhoNoticesLines(input.results);
  if (!who.empty()) absl::StrAppend(&report, Fenced("Who notices", who));
  if (!input.files_left_out.empty()) {
    absl::StrAppend(&report,
                    Fenced(absl::StrCat("Files not mutated (",
                                        input.files_left_out.size(), ")"),
                           input.files_left_out));
  }
  int branches = 0;
  std::vector<std::string> skipped;
  for (const auto &[reason, number] : input.skipped) {
    branches += number;
    skipped.push_back(absl::StrCat(number, ": ", reason));
  }
  if (branches > 0) {
    absl::StrAppend(
        &report,
        Fenced(absl::StrCat(branches, " branches not mutated"), skipped));
  }
  if (input.problems.empty()) return report;
  absl::StrAppend(&report, "\n## Problems: the run is incomplete\n\n");
  for (const std::string &problem : input.problems) {
    absl::StrAppend(&report, "- ", problem, "\n");
  }
  return report;
}

}  // namespace dcfs
