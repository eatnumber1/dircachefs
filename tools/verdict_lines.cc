// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
#include "tools/verdict_lines.h"

#include <regex>
#include <string>
#include <string_view>

namespace dcfs::verdict_lines {
namespace {

// What counts as a verdict (the TEST/xfstests/gtest/TAP lines of the guest
// tests, trace_validate.sh's summary, run-qemu.sh's result and kill lines,
// ALL-TESTS-PASSED and the expected-oops line).
const std::regex &Verdict() {
  static const std::regex kVerdict(
      R"(^(TEST \S+ (PASS|FAIL|SKIP|DISABLED)|xfstests: \S+ (pass|fail|notrun)|)"
      R"(\[ +(OK|FAILED|SKIPPED) +\] |ok \d+|not ok \d+|PASS:|FAIL:|)"
      R"(trace_validate\.sh: (\d+ valid|PASS|FAIL|rejected:)|)"
      R"(== RESULT: (PASS|FAIL|HANG-SUSPECTED)|run-qemu\.sh: QEMU killed at ')"
      R"(|ALL-TESTS-PASSED$|run-qemu\.sh: the guest's kernel oops is expected))");
  return kVerdict;
}

// The verdict lines of a failure, and run-qemu.sh's errors.
const std::regex &Failure() {
  static const std::regex kFailure(
      R"(^(TEST \S+ FAIL|xfstests: \S+ fail|\[ +FAILED +\] |not ok \d+|FAIL:|)"
      R"(trace_validate\.sh: (FAIL|rejected:)|)"
      R"(== RESULT: (FAIL|HANG-SUSPECTED)|run-qemu\.sh: ERROR:))");
  return kFailure;
}

const std::regex &Colour() {
  static const std::regex kColour("\x1b\\[[0-9;]*m");
  return kColour;
}

}  // namespace

std::string WithoutColour(std::string_view line) {
  return std::regex_replace(std::string(line), Colour(), "");
}

bool IsVerdict(std::string_view line) {
  return std::regex_search(std::string(line), Verdict());
}

bool IsFailure(std::string_view line) {
  return std::regex_search(std::string(line), Failure());
}

}  // namespace dcfs::verdict_lines
