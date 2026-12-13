// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
// What guest/sibylfs.sh says of a run once every script has been checked: the
// TEST lines and the lists of scripts, from the verdicts the loop measured.
// A pure function, so that a host test gives it made-up verdicts.
#ifndef TEST_QEMU_GUEST_SIBYLFS_REPORT_H_
#define TEST_QEMU_GUEST_SIBYLFS_REPORT_H_

#include <string>
#include <string_view>
#include <vector>

#include "absl/status/statusor.h"

namespace dcfs::testonly {

// One script's verdicts, each a sibylfs_check status (guest/sibylfs_lib.sh):
// 0 the model accepts the trace, 1 it rejects it, 2 it gave no verdict.
struct SibylfsVerdict {
  std::string script;
  int dcfs = 0;
  int backing = 0;
};

enum class SibylfsMode {
  // The run is on the backing file system alone (dcfs_sibylfs_native=1): the
  // model must reject exactly the scripts the backing list names.
  kNative,
  // The run is through dcfs: a script rejected through dcfs and accepted on
  // the backing file system is a regression, unless expected.
  kDcfs,
};

struct SibylfsReport {
  // What the guest prints, in order, without newlines: TEST lines, and the
  // `backing-rejected:`, `dcfs-rejected:`, `info:` and SUMMARY lines.
  std::vector<std::string> lines;
  // Whether a TEST line is a FAIL.
  bool failed = false;
  // Whether it is sibylfs-suite-sane that failed (the run proves nothing).
  bool suite_insane = false;
};

// The scripts of a `sibylfs.<fstype>.backing_divergences` file: its lines
// that start with a lower-case letter, in file order.
std::vector<std::string> ListedScripts(std::string_view file);

// The scripts of a `sibylfs.<fstype>.expected_divergences` file: its lines
// but the comments (`#` first) and the empty ones, sorted, each once.
std::vector<std::string> ExpectedScripts(std::string_view file);

// The verdicts file the loop writes: one "<script> <dcfs> <backing>" line per
// script. An error naming the line that is not that.
absl::StatusOr<std::vector<SibylfsVerdict>> ParseVerdicts(
    std::string_view file);

// The report of a run of `fstype`'s scripts: `listed` is ListedScripts of the
// backing's list (read in native mode only), `expected` ExpectedScripts of
// the expected list (dcfs mode only). In native mode a run that is not sane
// is reported alone, without the comparison.
SibylfsReport MakeSibylfsReport(SibylfsMode mode, std::string_view fstype,
                                const std::vector<SibylfsVerdict> &verdicts,
                                const std::vector<std::string> &listed,
                                const std::vector<std::string> &expected);

// The report of a run from the texts of its files, as `sibylfs_report report`
// takes them: `mode` is "native" or "dcfs". An error if the mode is neither
// or the verdicts are malformed.
absl::StatusOr<SibylfsReport> ReportFromTexts(std::string_view mode,
                                              std::string_view fstype,
                                              std::string_view verdicts_text,
                                              std::string_view listed_text,
                                              std::string_view expected_text);

// The exit status of `sibylfs_report report`, which guest/sibylfs.sh reads:
// 0 all passed, 1 a check failed, 2 sibylfs-suite-sane failed (the run
// proves nothing), 3 the report could not be made.
int SibylfsExitStatus(const absl::StatusOr<SibylfsReport> &report);

}  // namespace dcfs::testonly

#endif  // TEST_QEMU_GUEST_SIBYLFS_REPORT_H_
