// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
#include "bedrock/proof/verdict.h"

#include <algorithm>
#include <array>
#include <cstddef>
#include <initializer_list>
#include <string>
#include <string_view>

#include "absl/strings/ascii.h"
#include "absl/strings/match.h"
#include "absl/strings/numbers.h"
#include "absl/strings/str_cat.h"
#include "absl/strings/str_split.h"

namespace bedrock {
namespace {

// Whether every condition holds (a chain of `&&` is a branch for each).
bool All(std::initializer_list<bool> conditions) {
  return std::ranges::all_of(conditions, [](bool holds) { return holds; });
}

// The number after `label` on the line that starts with it, if any.
bool NumberAfter(std::string_view line, std::string_view label, size_t &out) {
  if (!absl::StartsWith(line, label)) return false;
  line.remove_prefix(label.size());
  return absl::SimpleAtoi(absl::StripAsciiWhitespace(line), &out);
}

// What crux said: its counts, and which of the lines the verdict looks for it
// printed.
struct Scan {
  size_t paths = 0;
  size_t total = 0;
  size_t proved = 0;
  size_t disproved = 0;
  size_t incomplete = 0;
  size_t unknown = 0;
  bool valid = false;
  bool exited_zero = false;
  bool internal_error = false;
  bool disproved_the_named = false;
  bool assertion = false;
};

// Whether a line changes what the scan holds, whatever it says of it.
bool Touches(const Scan &scan) {
  return scan.paths + scan.total + scan.proved + scan.disproved +
                 scan.incomplete + scan.unknown >
             0 ||
         scan.valid || scan.exited_zero || scan.internal_error ||
         scan.disproved_the_named || scan.assertion;
}

void ScanLine(std::string_view line, std::string_view needle, bool named,
              Scan &scan) {
  NumberAfter(line, "[Crux] Total paths explored:", scan.paths);
  NumberAfter(line, "[Crux]   Total:", scan.total);
  NumberAfter(line, "[Crux]   Proved:", scan.proved);
  NumberAfter(line, "[Crux]   Disproved:", scan.disproved);
  NumberAfter(line, "[Crux]   Incomplete:", scan.incomplete);
  NumberAfter(line, "[Crux]   Unknown:", scan.unknown);
  scan.valid = scan.valid || line == "[Crux] Overall status: Valid.";
  scan.exited_zero = scan.exited_zero || line == "exit 0";
  scan.internal_error =
      scan.internal_error || absl::StrContains(line, "internal: error");
  scan.assertion = scan.assertion || absl::StrContains(line, "crucible_assert");
  scan.disproved_the_named =
      scan.disproved_the_named || (named && absl::StartsWith(line, needle));
}

// Whether every goal is proved, and at least one: valid, exit 0, no internal
// error.
bool EveryGoalIsProved(const Scan &scan) {
  return All({scan.valid, scan.exited_zero, !scan.internal_error,
              scan.total >= 1, scan.proved == scan.total, scan.disproved == 0,
              scan.incomplete == 0, scan.unknown == 0});
}

// Whether the run is a proof: with its paths merged crux counts none, and else
// at least one.
bool IsProof(const Scan &scan, bool merged) {
  return EveryGoalIsProved(scan) && (scan.paths == 0) == merged;
}

// A proof of nothing: the tool says Valid and exit 0, and finds no goal or no
// path; any other failure is no such thing.
bool IsProofOfNothing(const Scan &scan) {
  return All({!IsProof(scan, /*merged=*/false), scan.valid, scan.exited_zero,
              !scan.internal_error, scan.disproved == 0,
              std::min(scan.total, scan.paths) == 0});
}

// The error of the tool itself that a canary may expect, by `what`: what crux
// prints of it, or "" if `what` names a check.
std::string_view OwnErrorOf(std::string_view what) {
  if (what == "memory") return "[Crux]   Error during memory load";
  if (what == "memory-store") return "[Crux]   Memory store failed";
  if (what == "no-body") {
    return "[Crux]     No implementation or override found for pointer";
  }
  // It stops in what gtest prints of the value that a matcher refused.
  if (what == "matcher") {
    return "[Crux]   internal: error: in _ZN7testing8internal11GetTypeName";
  }
  return "";
}

// A canary's find: the check `what` names was disproved. An internal error of
// the tool is a find only where it is the one the canary expects; a check of
// the harness names itself in the output, any other thing the tool disproved
// (an error inside the decoder) is named by `what`.
bool IsFind(const Scan &scan, std::string_view what) {
  bool own = !OwnErrorOf(what).empty();
  return All(
      {scan.disproved + static_cast<size_t>(own) >= 1,
       static_cast<int>(scan.assertion) + static_cast<int>(!what.empty()) > 0,
       !scan.internal_error || own, !scan.valid, scan.disproved_the_named});
}

// The lines that carry a count, a status or an exit, whatever they say: the
// report prints them, so the kept text keeps them whole.
bool IsSummaryLine(std::string_view line) {
  constexpr auto kLabels = std::to_array<std::string_view>(
      {"[Crux] Total paths explored:", "[Crux]   Total:", "[Crux]   Proved:",
       "[Crux]   Disproved:", "[Crux]   Incomplete:", "[Crux]   Unknown:",
       "[Crux] Overall status:", "exit "});
  return std::ranges::any_of(kLabels, [&](std::string_view label) {
    return absl::StartsWith(line, label);
  });
}

std::string NeedleOf(std::string_view what) {
  // crux names a failed check of the harness in a line that starts
  // `[Crux]   TAG:`; words of its banner ("Using pointer width: 64") are no
  // find.
  std::string_view own = OwnErrorOf(what);
  return own.empty() ? absl::StrCat("[Crux]   ", what, ":") : std::string(own);
}

}  // namespace

std::string KeepScanned(std::string_view text, std::string_view what) {
  std::string needle = NeedleOf(what);
  std::string kept;
  for (std::string_view line : absl::StrSplit(text, '\n')) {
    Scan scan;
    ScanLine(line, needle, !what.empty(), scan);
    if (Touches(scan) || IsSummaryLine(line)) {
      absl::StrAppend(&kept, line, "\n");
    }
  }
  return kept;
}

Verdict Judge(std::string_view mode, std::string_view text,
              std::string_view what) {
  std::string needle = NeedleOf(what);
  Scan scan;
  for (std::string_view line : absl::StrSplit(text, '\n')) {
    ScanLine(line, needle, !what.empty(), scan);
  }
  Verdict verdict;
  verdict.report = absl::StrCat(
      "paths ", scan.paths, ", goals ", scan.total, ", proved ", scan.proved,
      ", disproved ", scan.disproved, ", incomplete ", scan.incomplete,
      ", unknown ", scan.unknown, scan.valid ? ", Valid" : ", not Valid",
      scan.exited_zero ? ", exit 0" : ", exit not 0");
  if (mode == "valid" || mode == "merged") {
    verdict.green = IsProof(scan, /*merged=*/mode == "merged");
    if (!verdict.green) {
      absl::StrAppend(&verdict.report, "\nNOT PROVED:\n", text);
    }
  } else if (mode == "empty") {
    verdict.green = IsProofOfNothing(scan);
    if (!verdict.green) {
      absl::StrAppend(&verdict.report,
                      "\nNOT A PROOF OF NOTHING (a proof, or another failure)");
    }
  } else if (mode == "found") {
    verdict.green = IsFind(scan, what);
    if (!verdict.green) {
      absl::StrAppend(&verdict.report,
                      "\nTHE PLANTED BREAK WAS NOT FOUND (expected: ", what,
                      "):\n", text);
    }
  } else {
    verdict.green = false;
    absl::StrAppend(&verdict.report, "\nUNKNOWN MODE ", mode);
  }
  return verdict;
}

}  // namespace bedrock
