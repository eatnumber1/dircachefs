// SPDX-License-Identifier: MIT
#include "tools/agents/foreman_finish.h"

#include <algorithm>
#include <array>
#include <cmath>
#include <cstddef>
#include <cstdint>
#include <optional>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

#include "absl/status/status.h"
#include "absl/status/statusor.h"
#include "absl/strings/numbers.h"
#include "absl/strings/str_cat.h"
#include "absl/strings/str_format.h"
#include "absl/strings/str_join.h"
#include "absl/strings/str_split.h"
#include "google/protobuf/json/json.h"
#include "google/protobuf/struct.pb.h"
#include "tools/agents/foreman.pb.h"
#include "tools/agents/foreman_backend.h"

namespace dcfs::foreman {
namespace {

// The CLI the sessions ran under; the ledger's agent column and tokens.json's
// backend field (foreman.py OPENCODE_LEDGER_AGENT).
constexpr std::string_view kBackend = "opencode";

// The lines of the last review that summary.md keeps (foreman.py
// generate_summary: the last 40 lines).
constexpr size_t kLastReviewLines = 40;

// A figure that may be unknown: the sum over sessions is unknown when any of
// them is (foreman.py sum_known).
std::optional<int64_t> Plus(std::optional<int64_t> sum,
                            std::optional<int64_t> next) {
  if (!sum.has_value() || !next.has_value()) return std::nullopt;
  return *sum + *next;
}

std::optional<int64_t> Input(const Session &s) {
  if (!s.usage.has_input_tokens()) return std::nullopt;
  return s.usage.input_tokens();
}
std::optional<int64_t> Output(const Session &s) {
  if (!s.usage.has_output_tokens()) return std::nullopt;
  return s.usage.output_tokens();
}
std::optional<int64_t> Thinking(const Session &s) {
  if (!s.usage.has_thinking_tokens()) return std::nullopt;
  return s.usage.thinking_tokens();
}
std::optional<int64_t> CacheRead(const Session &s) {
  if (!s.usage.has_cache_read_tokens()) return std::nullopt;
  return s.usage.cache_read_tokens();
}
std::optional<int64_t> CacheCreation(const Session &s) {
  if (!s.usage.has_cache_creation_tokens()) return std::nullopt;
  return s.usage.cache_creation_tokens();
}
// total_tokens is input plus output, as everywhere else in foreman.py.
std::optional<int64_t> Total(const Session &s) {
  return Plus(Input(s), Output(s));
}
std::optional<double> Cost(const Session &s) {
  if (!s.usage.has_cost_usd()) return std::nullopt;
  return s.usage.cost_usd();
}

// The sum of a figure over the sessions.
template <typename Figure>
std::optional<int64_t> Sum(const std::vector<const Session *> &sessions,
                           Figure figure) {
  std::optional<int64_t> sum = 0;
  for (const Session *session : sessions) sum = Plus(sum, figure(*session));
  return sum;
}

std::optional<double> SumCost(const std::vector<const Session *> &sessions) {
  double sum = 0;
  for (const Session *session : sessions) {
    std::optional<double> cost = Cost(*session);
    if (!cost.has_value()) return std::nullopt;
    sum += *cost;
  }
  return sum;
}

std::vector<const Session *> Pointers(const std::vector<Session> &sessions) {
  std::vector<const Session *> pointers;
  pointers.reserve(sessions.size());
  for (const Session &session : sessions) pointers.push_back(&session);
  return pointers;
}

google::protobuf::Value Number(std::optional<int64_t> count) {
  google::protobuf::Value value;
  if (count.has_value()) {
    value.set_number_value(static_cast<double>(*count));
  } else {
    value.set_null_value(google::protobuf::NULL_VALUE);
  }
  return value;
}

google::protobuf::Value Number(std::optional<double> amount) {
  google::protobuf::Value value;
  if (amount.has_value()) {
    value.set_number_value(*amount);
  } else {
    value.set_null_value(google::protobuf::NULL_VALUE);
  }
  return value;
}

google::protobuf::Value Text(std::string_view text) {
  google::protobuf::Value value;
  value.set_string_value(std::string(text));
  return value;
}

// The five counts of tokens.json's `usage` and `total` (foreman.py
// COUNT_KEYS) over `sessions`.
google::protobuf::Struct Counts(const std::vector<const Session *> &sessions) {
  google::protobuf::Struct counts;
  auto &fields = *counts.mutable_fields();
  fields["input_tokens"] = Number(Sum(sessions, Input));
  fields["output_tokens"] = Number(Sum(sessions, Output));
  fields["thinking_tokens"] = Number(Sum(sessions, Thinking));
  fields["cache_read_tokens"] = Number(Sum(sessions, CacheRead));
  fields["total_tokens"] = Number(Sum(sessions, Total));
  return counts;
}

google::protobuf::Value SessionRecord(const Session &session) {
  google::protobuf::Value value;
  auto &fields = *value.mutable_struct_value()->mutable_fields();
  fields["role"] = Text(session.role);
  fields["name"] = Text(session.name);
  fields["model"] = Text(session.model);
  *fields["usage"].mutable_struct_value() = Counts({&session});
  fields["subagent_calls"] = Number(std::optional<int64_t>(0));
  fields["duration_s"] =
      Number(std::optional<double>(session.usage.duration_s()));
  fields["backend"] = Text(kBackend);
  fields["requested_model"] = Text(session.model);
  fields["cache_creation_tokens"] = Number(CacheCreation(session));
  fields["cost_usd"] = Number(Cost(session));
  if (!session.denials.empty()) {
    auto *denials = fields["permission_denials"].mutable_list_value();
    for (const std::string &denial : session.denials) {
      *denials->add_values() = Text(denial);
    }
  }
  return value;
}

std::string Shown(std::optional<int64_t> count) {
  return count.has_value() ? absl::StrCat(*count) : "unknown";
}

// The markdown table of tokens.json's sessions (foreman.py tokens_table).
std::string TokensTable(const std::vector<Session> &sessions) {
  std::vector<std::string> lines = {
      "| role | model | input | output | thinking | cache read | total |",
      "|---|---|---|---|---|---|---|"};
  // `labels` are the first cells, as foreman.py prints them: the total row has
  // an empty model cell, which is a single space between its pipes.
  auto row = [](std::string_view labels,
                const std::vector<const Session *> &of) {
    return absl::StrCat(labels, Shown(Sum(of, Input)), " | ",
                        Shown(Sum(of, Output)), " | ", Shown(Sum(of, Thinking)),
                        " | ", Shown(Sum(of, CacheRead)), " | ",
                        Shown(Sum(of, Total)), " |");
  };
  for (const Session &session : sessions) {
    lines.push_back(
        row(absl::StrCat("| ", session.role, " | ", session.model, " | "),
            {&session}));
  }
  lines.push_back(row("| total | | ", Pointers(sessions)));
  lines.emplace_back("");
  std::optional<double> cost = SumCost(Pointers(sessions));
  lines.push_back(
      cost.has_value()
          ? absl::StrFormat("cost $%.4f (the CLI's list-price estimate)", *cost)
          : "cost unknown (the CLI sent no result)");
  return absl::StrJoin(lines, "\n");
}

// The modes by name, as foreman.py's ledger notes have them (`mode=single`),
// indexed by RunMode.
constexpr std::array<std::string_view, 4> kModeNames = {"turns", "orchestrator",
                                                        "single", "read-only"};

std::string_view ModeName(RunMode mode) { return kModeNames.at(mode); }

std::string_view StripTrailingNewlines(std::string_view text) {
  while (text.ends_with('\n')) text.remove_suffix(1);
  return text;
}

// The last `kLastReviewLines` lines of `text`.
std::string LastLines(std::string_view text) {
  std::vector<std::string_view> lines = absl::StrSplit(text, '\n');
  // absl::StrSplit gives at least one element, empty for empty text.
  if (lines.back().empty()) lines.pop_back();
  size_t keep = std::min(lines.size(), kLastReviewLines);
  auto first = lines.end() - static_cast<std::ptrdiff_t>(keep);
  return std::string(
      StripTrailingNewlines(absl::StrJoin(first, lines.end(), "\n")));
}

// The figure of a ledger column: empty when unknown, never 0.
std::string Column(std::optional<int64_t> count) {
  return count.has_value() ? absl::StrCat(*count) : "";
}

// foreman.py rounds the cost to four places for the notes (round(cost, 4)).
// Python rounds the exact binary value of the double, a tie going to the even
// digit; the scaled product cost * 10^4 is itself rounded to a double, so
// rounding it (std::round, or nearbyint(3)) can land on a tie that the cost
// is not on (0.00035 is below 3.5e-4 and rounds down in Python, but 0.00035 *
// 10^4 is exactly 3.5). printf's %.4f converts the exact value to decimal and
// rounds it in the current mode, to nearest even by default (absl::StrFormat
// follows printf(3) here, as the ties tests check; fenv(3)); the digits are
// read back as the double nearest to them, which is what round returns.
std::string RoundedCost(std::optional<double> cost) {
  if (!cost.has_value()) return "unknown";
  std::string fixed = absl::StrFormat("%.4f", *cost);
  double rounded = 0;
  // The digits parse back; should they not, they are the answer as they are.
  return absl::SimpleAtod(fixed, &rounded) ? absl::StrCat(rounded) : fixed;
}

std::vector<std::string> LedgerRow(const LedgerInput &input,
                                   const std::vector<const Session *> &group,
                                   int rounds) {
  std::optional<int64_t> total = Sum(group, Total);
  std::optional<int64_t> read = Sum(group, CacheRead);
  std::optional<int64_t> created = Sum(group, CacheCreation);
  // Cache reads are part of tokens, as in the dashboard's rows for Claude
  // subagents, and cache creation is input too.
  std::optional<int64_t> tokens = Plus(Plus(total, read), created);
  double duration = 0;
  std::vector<std::string> breakdown;
  for (const Session *session : group) {
    duration += session->usage.duration_s();
    breakdown.push_back(
        absl::StrCat(session->name, "=", Shown(Total(*session))));
  }
  std::string notes = absl::StrCat("foreman mode=", ModeName(input.mode), "; ");
  if (!input.parent.empty()) {
    absl::StrAppend(&notes, "parent=", input.parent, "; ");
  }
  absl::StrAppend(&notes, absl::StrJoin(breakdown, "; "),
                  "; cost_usd=", RoundedCost(SumCost(group)),
                  "; requested=", group.front()->model);
  if (input.failed) absl::StrAppend(&notes, "; failed");
  std::vector<std::string> argv = input.dashboard_lanes_cmd;
  argv.insert(argv.end(),
              {"ledger", "add", absl::StrCat("step=", input.step),
               absl::StrCat("agent=", kBackend),
               absl::StrCat("model=", group.front()->model),
               absl::StrCat("tokens=", Column(tokens)),
               absl::StrCat("duration_s=",
                            static_cast<int64_t>(std::nearbyint(duration))),
               absl::StrCat("input_tokens=", Column(Sum(group, Input))),
               absl::StrCat("output_tokens=", Column(Sum(group, Output))),
               absl::StrCat("cache_read_tokens=", Column(read)),
               absl::StrCat("rounds=", rounds), absl::StrCat("notes=", notes),
               absl::StrCat("cache_creation_tokens=", Column(created))});
  return argv;
}

}  // namespace

absl::StatusOr<std::string> TokensJson(const std::vector<Session> &sessions) {
  google::protobuf::Struct tokens;
  auto &fields = *tokens.mutable_fields();
  auto *recorded = fields["sessions"].mutable_list_value();
  for (const Session &session : sessions) {
    *recorded->add_values() = SessionRecord(session);
  }
  std::vector<const Session *> all = Pointers(sessions);
  google::protobuf::Struct total = Counts(all);
  (*total.mutable_fields())["cache_creation_tokens"] =
      Number(Sum(all, CacheCreation));
  (*total.mutable_fields())["cost_usd"] = Number(SumCost(all));
  *fields["total"].mutable_struct_value() = std::move(total);
  std::string json;
  absl::Status printed = google::protobuf::json::MessageToJsonString(
      tokens, &json, {.add_whitespace = true});
  if (!printed.ok()) return printed;
  return absl::StrCat(json, "\n");
}

std::string SummaryMarkdown(const SummaryInput &input) {
  std::vector<std::string> lines;
  lines.push_back(absl::StrCat("# ", input.step));
  lines.emplace_back("");
  if (input.mode == RUN_MODE_READ_ONLY) {
    lines.push_back(absl::StrCat("read-only run in ", input.lane));
  } else {
    lines.push_back(absl::StrCat("branch ", input.branch, " in ", input.lane,
                                 ", base ", input.base));
  }
  if (!input.error.empty()) {
    lines.insert(lines.end(), {"", "## error", input.error});
  }
  if (input.mode != RUN_MODE_READ_ONLY) {
    lines.insert(
        lines.end(),
        {"", "## commits", std::string(StripTrailingNewlines(input.commits)),
         "", "## uncommitted",
         std::string(StripTrailingNewlines(input.uncommitted))});
  }
  if (input.mode == RUN_MODE_ORCHESTRATOR) {
    lines.insert(lines.end(),
                 {"", "## last review", LastLines(input.last_review)});
  }
  if (input.checked_history) {
    lines.insert(lines.end(), {"", "## history check"});
    for (const std::string &line : input.history) {
      lines.push_back(absl::StrCat("- ", line));
    }
  }
  lines.insert(lines.end(), {"", "## tokens", TokensTable(input.sessions)});
  std::vector<std::string> denials;
  for (const Session &session : input.sessions) {
    denials.insert(denials.end(), session.denials.begin(),
                   session.denials.end());
  }
  if (!denials.empty()) {
    lines.insert(lines.end(),
                 {"", "## permission denials (calls the CLI refused)"});
    for (const std::string &denial : denials) {
      lines.push_back(absl::StrCat("- ", denial));
    }
  }
  return absl::StrCat(absl::StrJoin(lines, "\n"), "\n");
}

std::string ReportMarkdown(std::string_view text) {
  std::string kept;
  while (!text.empty()) {
    size_t end = text.find('\n');
    std::string_view line =
        end == std::string_view::npos ? text : text.substr(0, end + 1);
    text.remove_prefix(line.size());
    if (!IsJobCompleteLine(line)) absl::StrAppend(&kept, line);
  }
  return kept;
}

std::vector<std::vector<std::string>> LedgerCommands(const LedgerInput &input) {
  // One row per requested model, in the order the models first appear.
  std::vector<std::vector<const Session *>> groups;
  for (const Session &session : input.sessions) {
    bool placed = false;
    for (std::vector<const Session *> &group : groups) {
      if (group.front()->model == session.model) {
        group.push_back(&session);
        placed = true;
        break;
      }
    }
    if (!placed) groups.push_back({&session});
  }
  std::vector<std::vector<std::string>> commands;
  commands.reserve(groups.size());
  for (size_t i = 0; i < groups.size(); ++i) {
    commands.push_back(LedgerRow(input, groups[i], i == 0 ? input.rounds : 0));
  }
  return commands;
}

}  // namespace dcfs::foreman
