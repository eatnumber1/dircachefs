// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
// Which checks a guest skipped, and whether they are the checks its target
// lists in expected_skips. One rule for both runners: run-qemu.sh asks
// pressure_probe --skips, and uml_runner asks UmlSkipsProblem (uml_verdict.h),
// and both call CompareSkips.
#ifndef TEST_QEMU_SKIP_CHECK_H_
#define TEST_QEMU_SKIP_CHECK_H_

#include <optional>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

namespace dcfs {

// A check a guest said it skipped: its name and the reason it gave.
using SkippedName = std::pair<std::string, std::string>;
using SkipReport = std::vector<SkippedName>;

// `line` without its ANSI control sequences (ESC [ ... and a final byte: the
// colours gtest gives its lines when the guest's console is a terminal, an
// erase-line) and without CRs.
std::string PlainLine(std::string_view line);

// The check a plain log line says was skipped, with the rest of the line as
// the reason, or nothing: "TEST NAME SKIP (reason)" of guest/lib.sh's skip, or
// gtest's "[  SKIPPED ] Suite.Test (N ms)" (its summary lines, "1 test,
// listed below:", name no test).
std::optional<SkippedName> SkippedCheck(std::string_view line);

// The gtest case a plain log line says started ("[ RUN      ] Suite.Test"), or
// "".
std::string_view RanCase(std::string_view line);

// What differs between the skips `list` (the names of --expected-skips=A,B;
// "?A" may also not skip) expects and the `seen` ones.
struct SkipComparison {
  // Each a failure of the run: a skip the list does not give (once per name,
  // with the guest's reason), and a listed name that did not skip.
  std::vector<std::string> problems;
  // A may-pass name that did not skip: said, not a failure.
  std::vector<std::string> notes;
};

// In a `sharded` run a name with no "[ RUN      ]" line in `ran` is another
// shard's case. A check that skipped in one boot and passed in another is in
// `seen` (the caller joins the boots).
SkipComparison CompareSkips(bool sharded, std::string_view list,
                            const SkipReport &seen,
                            const std::vector<std::string> &ran);

}  // namespace dcfs

#endif  // TEST_QEMU_SKIP_CHECK_H_
