// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
#include "tools/apalache_test_runner.h"

#include <string>
#include <string_view>

#include "absl/strings/str_cat.h"
#include "re2/re2.h"
#include "tools/tlc_test_runner.h"

namespace dcfs {
namespace {

// Apalache's exit status for each error of the model: a violation, and a
// deadlock too.
constexpr int kModelError = 12;

// Whether a line of `output` begins with a match of `pattern`. After it comes
// the time.
bool HasLine(std::string_view output, std::string_view pattern) {
  return RE2::PartialMatch(output, absl::StrCat("(?m)^", pattern, "(\\s|$)"));
}

}  // namespace

std::string WrongApalacheOutcome(const TlcRun &run, int length,
                                 ApalacheOutcome expected) {
  if (expected == ApalacheOutcome::kNoError) {
    if (run.status != 0 || !HasLine(run.output, "The outcome is: NoError")) {
      return absl::StrCat("expected no error, got exit status ", run.status);
    }
    if (!HasLine(run.output,
                 absl::StrCat("Checker reports no error up to computation "
                              "length ",
                              length))) {
      return absl::StrCat("Apalache did not check ", length, " steps");
    }
    return "";
  }
  if (run.status != kModelError ||
      !HasLine(run.output, "The outcome is: Error")) {
    return absl::StrCat("expected a violation, got exit status ", run.status);
  }
  if (!HasLine(run.output,
               absl::StrCat("State ", length,
                            ": state invariant [0-9]+ violated\\."))) {
    return absl::StrCat("the violation is not in state ", length);
  }
  return "";
}

}  // namespace dcfs
