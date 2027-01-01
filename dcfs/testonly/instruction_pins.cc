// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
#include "dcfs/testonly/instruction_pins.h"

#include <algorithm>
#include <cstddef>
#include <cstdint>
#include <cstdlib>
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
#include "absl/status/statusor.h"
#include "absl/strings/match.h"
#include "absl/strings/numbers.h"
#include "absl/strings/str_cat.h"
#include "absl/strings/str_format.h"
#include "absl/strings/str_split.h"
#include "absl/strings/strip.h"
#include "bedrock/status.h"
#include "re2/re2.h"

namespace dcfs {
namespace {

constexpr std::string_view kTriggerPrefix = "desc: Trigger: Client Request: ";
constexpr std::string_view kTotalsPrefix = "totals: ";
constexpr std::string_view kFunctionPrefix = "fn=";
constexpr std::string_view kCalleePrefix = "cfn=";
constexpr std::string_view kCallsPrefix = "calls=";
// The rows of the pins file: `op/NAME COUNT` and `pass/NAME/PASS COUNT | PLACE`
// (which //tools:grows_tool reads as counts) and `fn/NAME`, count and function
// (three fields, tab-separated).
constexpr std::string_view kOperationRow = "op/";
constexpr std::string_view kPassRow = "pass/";
constexpr std::string_view kBeforePlace = " | ";
// How the place begins (FuturePass::place).
constexpr std::string_view kPlace = R"((general|russ \d{4}-\d{2}-\d{2}): \S.*)";
constexpr std::string_view kFunctionRow = "fn/";
constexpr size_t kOperationFields = 2;
constexpr size_t kFunctionFields = 3;
// A percentage is a hundredth.
constexpr uint64_t kPercentBase = 100;
// How many of the functions that moved most a failure names.
constexpr size_t kReportedFunctionCount = 10;

bool IsCostLine(std::string_view line) {
  return !line.empty() && line.front() >= '0' && line.front() <= '9';
}

// The cost of a `<position> <cost>` line.
bool CostOf(std::string_view line, uint64_t &cost) {
  size_t space = line.find(' ');
  return space != std::string_view::npos &&
         absl::SimpleAtoi(line.substr(space + 1), &cost);
}

using FunctionCounts = std::vector<std::pair<std::string, uint64_t>>;

// `function` as a row has it (kPinnedNameBytes).
std::string RowName(std::string function) {
  if (function.size() <= kPinnedNameBytes) return function;
  function.resize(kPinnedNameBytes);
  return absl::StrCat(function, "...");
}

// The functions with the most instructions of their own, the most first, each
// a row of its own even where two cut names are the same.
FunctionCounts Top(const absl::btree_map<std::string, uint64_t> &self) {
  FunctionCounts all(self.begin(), self.end());
  // Equal counts by name, so that the order is the same every time.
  absl::c_sort(all, [](const auto &a, const auto &b) {
    return a.second != b.second ? a.second > b.second : a.first < b.first;
  });
  if (all.size() > kPinnedFunctionCount) all.resize(kPinnedFunctionCount);
  for (auto &[function, count] : all) function = RowName(std::move(function));
  return all;
}

// A row's name, and how many rows of the same name come before it.
using RowKey = std::pair<std::string, size_t>;

// The rows `top` by their keys, so that the rows of one cut name pair up with
// another run's in their order.
absl::btree_map<RowKey, uint64_t> ByRow(const FunctionCounts &top) {
  absl::btree_map<std::string, size_t> seen;
  absl::btree_map<RowKey, uint64_t> rows;
  for (const auto &[function, count] : top) {
    rows[{function, seen[function]++}] = count;
  }
  return rows;
}

std::string Percent(uint64_t measured, uint64_t pin) {
  double change = 0.0;
  if (pin != 0) {
    change = static_cast<double>(kPercentBase) *
             (static_cast<double>(measured) - static_cast<double>(pin)) /
             static_cast<double>(pin);
  }
  return absl::StrFormat("%+.2f%%", change);
}

// What the lines of one callgrind dump say, as they come.
class DumpReader {
 public:
  explicit DumpReader(const CountedCode &code) : code_(code) {}

  absl::Status Read(std::string_view line) {
    if (absl::StartsWith(line, kTriggerPrefix)) {
      profile_.name = std::string(line.substr(kTriggerPrefix.size()));
      has_name_ = true;
    } else if (absl::StartsWith(line, kTotalsPrefix)) {
      if (!absl::SimpleAtoi(line.substr(kTotalsPrefix.size()),
                            &profile_.total)) {
        return absl::InvalidArgumentError(absl::StrCat("bad totals: ", line));
      }
      has_total_ = true;
    } else if (absl::StartsWith(line, kFunctionPrefix)) {
      function_ = std::string(line.substr(kFunctionPrefix.size()));
    } else if (absl::StartsWith(line, kCalleePrefix)) {
      callee_ = std::string(line.substr(kCalleePrefix.size()));
    } else if (absl::StartsWith(line, kCallsPrefix)) {
      after_call_ = true;
    } else if (IsCostLine(line)) {
      return ReadCost(line);
    }
    return absl::OkStatus();
  }

  absl::StatusOr<OperationProfile> Finish() {
    if (!has_name_ || !has_total_) {
      return absl::InvalidArgumentError(
          "no trigger or totals line in the dump");
    }
    AccountForTestCode();
    return std::move(profile_);
  }

 private:
  absl::Status ReadCost(std::string_view line) {
    uint64_t cost = 0;
    if (!CostOf(line, cost)) {
      return absl::InvalidArgumentError(absl::StrCat("bad cost: ", line));
    }
    if (!after_call_) {
      profile_.self[function_] += cost;
      return absl::OkStatus();
    }
    // The line after `calls=` is the call's inclusive cost, not the
    // function's own.
    after_call_ = false;
    edges_[{function_, callee_}] += cost;
    if (absl::StartsWith(callee_, code_.loop_entry)) {
      profile_.served += cost;
      entries_.insert(callee_);
    }
    return absl::OkStatus();
  }

  bool IsTestOnly(const std::string &function) const {
    return StartsWithAny(function, code_.test_only);
  }

  // The functions called, at any depth, by `starts` (the starts too when
  // `with_starts`): those with a path of calls from them.
  absl::btree_set<std::string> CalledBy(
      const absl::btree_set<std::string> &starts, bool with_starts) const {
    absl::btree_set<std::string> reached;
    if (with_starts) reached = starts;
    std::vector<std::string> pending(starts.begin(), starts.end());
    while (!pending.empty()) {
      std::string at = std::move(pending.back());
      pending.pop_back();
      for (auto next = edges_.lower_bound({at, std::string()});
           next != edges_.end() && next->first.first == at; ++next) {
        if (reached.insert(next->first.second).second) {
          pending.push_back(next->first.second);
        }
      }
    }
    return reached;
  }

  // What of `served` is the test's own code, and which test code ran that
  // nothing accounts for. A hook's inclusive cost holds what it calls, so test
  // code below a hook (a hook or a trampoline reached through a plain
  // function) is counted once, in the outer hook's cost.
  void AccountForTestCode() {
    absl::btree_set<std::string> reached = CalledBy(entries_, true);
    absl::btree_set<std::string> hooks;
    for (const std::string &function : reached) {
      if (StartsWithAny(function, code_.hooks)) hooks.insert(function);
    }
    absl::btree_set<std::string> below_hooks = CalledBy(hooks, false);
    CountTrampolines(reached, below_hooks);
    CountHooks(reached, below_hooks);
    profile_.served -= std::min(profile_.served, profile_.test_code);
    absl::erase_if(profile_.self,
                   [&](const auto &entry) { return IsTestOnly(entry.first); });
  }

  // The trampolines' own instructions, outside the hooks; test code that is
  // neither a trampoline nor a hook is named.
  void CountTrampolines(const absl::btree_set<std::string> &reached,
                        const absl::btree_set<std::string> &below_hooks) {
    for (const std::string &function : reached) {
      if (!IsTestOnly(function)) continue;
      if (StartsWithAny(function, code_.trampolines)) {
        if (!below_hooks.contains(function)) {
          profile_.test_code += profile_.self[function];
        }
      } else if (!StartsWithAny(function, code_.hooks)) {
        profile_.unexpected.push_back(function);
      }
    }
  }

  // The inclusive cost of each call of a hook from the production code or a
  // trampoline, outside the other hooks.
  void CountHooks(const absl::btree_set<std::string> &reached,
                  const absl::btree_set<std::string> &below_hooks) {
    for (const auto &[edge, cost] : edges_) {
      const auto &[caller, callee] = edge;
      if (reached.contains(caller) && StartsWithAny(callee, code_.hooks) &&
          !IsHookOrOther(caller) && !below_hooks.contains(caller)) {
        profile_.test_code += cost;
      }
    }
  }

  // Whether `function` is test code that is not a trampoline: a hook's own
  // callees are in its inclusive cost already.
  bool IsHookOrOther(const std::string &function) const {
    return IsTestOnly(function) && !StartsWithAny(function, code_.trampolines);
  }

  static bool StartsWithAny(std::string_view name,
                            std::span<const std::string_view> prefixes) {
    return absl::c_any_of(prefixes, [&](std::string_view prefix) {
      return absl::StartsWith(name, prefix);
    });
  }

  CountedCode code_;
  absl::btree_map<std::pair<std::string, std::string>, uint64_t> edges_;
  absl::btree_set<std::string> entries_;
  OperationProfile profile_;
  std::string function_;
  std::string callee_;
  bool after_call_ = false;
  bool has_name_ = false;
  bool has_total_ = false;
};

// The instructions that `pin` leaves to future passes.
uint64_t Exempt(const Pin &pin) {
  return absl::c_accumulate(
      pin.future_passes, uint64_t{0},
      [](uint64_t sum, const FuturePass &pass) { return sum + pass.count; });
}

// The report of an operation that is not within the policy of its pin; none
// if it is.
std::optional<std::string> Judge(const std::string &name, const Pin &pin,
                                 const OperationProfile &run);

// Each function's instructions less its pin's, those that differ, the largest
// change first, as report lines.
std::string MovedFunctions(const Pin &pin, const OperationProfile &run) {
  absl::btree_map<RowKey, std::pair<uint64_t, uint64_t>> moved;
  for (const auto &[row, count] : ByRow(pin.top)) moved[row].first = count;
  for (const auto &[row, count] : ByRow(Top(run.self))) {
    moved[row].second = count;
  }
  std::vector<std::pair<int64_t, std::string>> deltas;
  for (const auto &[row, counts] : moved) {
    int64_t delta = static_cast<int64_t>(counts.second) -
                    static_cast<int64_t>(counts.first);
    if (delta != 0) deltas.emplace_back(delta, row.first);
  }
  absl::c_sort(deltas, [](const auto &a, const auto &b) {
    return std::llabs(a.first) != std::llabs(b.first)
               ? std::llabs(a.first) > std::llabs(b.first)
               : a.second < b.second;
  });
  if (deltas.size() > kReportedFunctionCount) {
    deltas.resize(kReportedFunctionCount);
  }
  std::string lines;
  for (const auto &[delta, function] : deltas) {
    absl::StrAppend(&lines, "\n    ", absl::StrFormat("%+d", delta), "  ",
                    function);
  }
  return lines;
}

std::optional<std::string> Judge(const std::string &name, const Pin &pin,
                                 const OperationProfile &run) {
  uint64_t pinned = pin.served;
  uint64_t counted = run.served;
  uint64_t exempt = Exempt(pin);
  uint64_t hundredfold = counted * kPercentBase;
  uint64_t middle = (pinned + exempt) * kPercentBase;
  uint64_t allowed = pinned * kInstructionPolicyPercent;
  bool above = hundredfold > middle + allowed;
  bool below = hundredfold < middle - allowed;
  if (!above && !below) return std::nullopt;
  std::string passes;
  if (exempt > 0) {
    passes = absl::StrCat(" and ", exempt, " for future LLVM passes");
  }
  return absl::StrCat(name, ": ", counted, " instructions against the pin of ",
                      pinned, passes, " (", Percent(counted, pinned + exempt),
                      "), more than ", kInstructionPolicyPercent, "% ",
                      above ? "above: explain the added work or remove it "
                              "(a change that clearly simplifies the code "
                              "may cost up to 2% more per operation if its "
                              "commit says so; raise the pin with its Grows "
                              "line)"
                            : "below: lower the pin to keep the gain (or "
                              "take out the pass/ row, if its pass came)",
                      MovedFunctions(pin, run));
}

}  // namespace

absl::StatusOr<OperationProfile> ParseCallgrindDump(std::string_view dump,
                                                    const CountedCode &code) {
  DumpReader reader(code);
  for (std::string_view line : absl::StrSplit(dump, '\n')) {
    absl::Status read = reader.Read(line);
    if (!read.ok()) return read;
  }
  return reader.Finish();
}

namespace {

// The `op/` row `line` (without its prefix) says, into `pins`.
absl::Status ReadOperationRow(std::string_view line,
                              absl::btree_map<std::string, Pin> &pins) {
  std::vector<std::string_view> fields = absl::StrSplit(line, ' ');
  uint64_t count = 0;
  if (fields.size() != kOperationFields ||
      !absl::SimpleAtoi(fields[1], &count)) {
    return absl::InvalidArgumentError(absl::StrCat("bad pins line: op/", line));
  }
  pins[std::string(fields[0])].served = count;
  return absl::OkStatus();
}

// The `pass/` row `line` (without its prefix) says, into `pins`, which has
// its operation already.
absl::Status ReadPassRow(std::string_view line,
                         absl::btree_map<std::string, Pin> &pins) {
  std::pair<std::string_view, std::string_view> row =
      absl::StrSplit(line, absl::MaxSplits(kBeforePlace, 1));
  std::pair<std::string_view, std::string_view> fields =
      absl::StrSplit(row.first, absl::MaxSplits(' ', 1));
  std::pair<std::string_view, std::string_view> names =
      absl::StrSplit(fields.first, absl::MaxSplits('/', 1));
  auto pin = pins.find(names.first);
  uint64_t count = 0;
  if (pin == pins.end() || names.second.empty() ||
      !RE2::FullMatch(row.second, kPlace) ||
      !absl::SimpleAtoi(fields.second, &count) ||
      absl::c_any_of(pin->second.future_passes, [&](const FuturePass &other) {
        return other.name == names.second;
      })) {
    return InvalidArgumentErrorBuilder() << "bad pins line: pass/" << line;
  }
  pin->second.future_passes.push_back({.name = std::string(names.second),
                                       .count = count,
                                       .place = std::string(row.second)});
  return absl::OkStatus();
}

// The `fn/` row `line` (without its prefix) says, into `pins`.
absl::Status ReadFunctionRow(std::string_view line,
                             absl::btree_map<std::string, Pin> &pins) {
  std::vector<std::string_view> fields = absl::StrSplit(line, '\t');
  uint64_t count = 0;
  if (fields.size() != kFunctionFields ||
      !absl::SimpleAtoi(fields[1], &count)) {
    return absl::InvalidArgumentError(absl::StrCat("bad pins line: fn/", line));
  }
  pins[std::string(fields[0])].top.emplace_back(std::string(fields[2]), count);
  return absl::OkStatus();
}

}  // namespace

absl::StatusOr<absl::btree_map<std::string, Pin>> ParsePins(
    std::string_view text) {
  absl::btree_map<std::string, Pin> pins;
  for (std::string_view line : absl::StrSplit(text, '\n')) {
    if (line.empty() || line.front() == '#') continue;
    absl::Status read = absl::OkStatus();
    if (absl::ConsumePrefix(&line, kOperationRow)) {
      read = ReadOperationRow(line, pins);
    } else if (absl::ConsumePrefix(&line, kPassRow)) {
      read = ReadPassRow(line, pins);
    } else if (absl::ConsumePrefix(&line, kFunctionRow)) {
      read = ReadFunctionRow(line, pins);
    } else {
      read = absl::InvalidArgumentError(absl::StrCat("bad pins line: ", line));
    }
    if (!read.ok()) return read;
  }
  return pins;
}

std::string RenderPins(
    std::string_view header, std::span<const std::string_view> order,
    const absl::btree_map<std::string, Pin> &pins,
    const absl::btree_map<std::string, OperationProfile> &measured) {
  std::string out(header);
  for (std::string_view name : order) {
    auto found = measured.find(std::string(name));
    if (found == measured.end()) continue;
    auto before = pins.find(name);
    Pin pin = before == pins.end() ? Pin{} : before->second;
    uint64_t served = found->second.served;
    absl::StrAppend(&out, kOperationRow, name, " ",
                    served - std::min(served, Exempt(pin)), "\n");
    for (const FuturePass &pass : pin.future_passes) {
      absl::StrAppend(&out, kPassRow, name, "/", pass.name, " ", pass.count,
                      kBeforePlace, pass.place, "\n");
    }
  }
  for (std::string_view name : order) {
    auto found = measured.find(std::string(name));
    if (found == measured.end()) continue;
    for (const auto &[function, count] : Top(found->second.self)) {
      absl::StrAppend(&out, kFunctionRow, name, "\t", count, "\t", function,
                      "\n");
    }
  }
  return out;
}

std::vector<std::string> ComparePins(
    const absl::btree_map<std::string, Pin> &pins,
    const absl::btree_map<std::string, OperationProfile> &measured) {
  std::vector<std::string> failures;
  absl::btree_set<std::string> names;
  for (const auto &[name, pin] : pins) names.insert(name);
  for (const auto &[name, profile] : measured) names.insert(name);
  for (const std::string &name : names) {
    auto pin = pins.find(name);
    auto run = measured.find(name);
    if (pin == pins.end()) {
      failures.push_back(absl::StrCat(name, ": measured ", run->second.served,
                                      " instructions and has no pin"));
    } else if (run == measured.end()) {
      failures.push_back(absl::StrCat(name, ": pinned at ", pin->second.served,
                                      " instructions and not measured"));
    } else if (std::optional<std::string> report =
                   Judge(name, pin->second, run->second)) {
      failures.push_back(*std::move(report));
    }
  }
  return failures;
}

}  // namespace dcfs
