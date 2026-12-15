// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
// What a line of a test's log says about its verdict, for the noisy job's
// determinism check (tools/noisy_verdicts.h) and for the history gate, which
// shows the failing ones of a failing test's log (tools/history_gate.h). Pure
// string work: no file is read.
#ifndef DCFS_TOOLS_VERDICT_LINES_H_
#define DCFS_TOOLS_VERDICT_LINES_H_

#include <string>
#include <string_view>

namespace dcfs::verdict_lines {

// `line` without its ANSI colour sequences (`ESC [ ... m`).
std::string WithoutColour(std::string_view line);

// Whether `line`, which has no colour, is a verdict line: a
// TEST/xfstests/gtest/TAP line, the summary of trace_validate.sh,
// run-qemu.sh's `== RESULT:` and kill lines, ALL-TESTS-PASSED and the
// expected-oops line.
bool IsVerdict(std::string_view line);

// Whether `line`, which has no colour, is a verdict line of a failure:
// `TEST X FAIL`, `xfstests: X fail`, `[  FAILED  ]`, `not ok N`, `FAIL:`,
// `== RESULT: FAIL` or `HANG-SUSPECTED`, trace_validate.sh's `FAIL` and
// `rejected:`, and run-qemu.sh's `ERROR:` lines.
bool IsFailure(std::string_view line);

}  // namespace dcfs::verdict_lines

#endif  // DCFS_TOOLS_VERDICT_LINES_H_
