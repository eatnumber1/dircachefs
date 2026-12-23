// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
// What guest/sibylfs.sh says of a run once every script is checked
// (guest/sibylfs_report.h):
//   sibylfs_report listed FILE
//   sibylfs_report report native|dcfs FSTYPE VERDICTS LISTED EXPECTED
// `listed` prints the scripts a backing_divergences FILE lists (none if it
// is missing). `report` prints the run's TEST lines from VERDICTS
// ("<script> <dcfs> <backing>" lines), LISTED (`listed`'s output) and
// EXPECTED (the file; a missing one names none). Exit status: see
// SibylfsExitStatus; 3 is also a wrong command line. Plain stdio: this runs
// in every guest image, so it links nothing it can do without.
#include <cstddef>
#include <cstdio>
#include <span>
#include <string>
#include <string_view>
#include <vector>

#include "absl/status/statusor.h"
#include "dcfs/span_of.h"
#include "test/qemu/guest/sibylfs_report.h"
#include "test/qemu/guest/sibylfs_report_files.h"

namespace {

constexpr int kUsage = 3;
constexpr size_t kListedArgc = 3;
constexpr size_t kReportArgc = 7;
// Where the arguments of `report` are.
constexpr size_t kModeArg = 2;
constexpr size_t kFstypeArg = 3;
constexpr size_t kVerdictsArg = 4;
constexpr size_t kListedArg = 5;
constexpr size_t kExpectedArg = 6;

int Fail(const std::string &what) {
  static_cast<void>(std::fprintf(stderr, "sibylfs_report: %s\n", what.c_str()));
  return kUsage;
}

int Listed(std::string_view path) {
  absl::StatusOr<std::string> file = dcfs::ReadOrEmpty(path);
  if (!file.ok()) return Fail(file.status().ToString());
  for (const std::string &script : dcfs::ListedScripts(*file)) {
    std::printf("%s\n", script.c_str());
  }
  return 0;
}

// The arguments of `report`: mode, fstype, then the verdicts, the listed
// scripts and the expected regressions.
int Report(const std::vector<std::string_view> &args) {
  absl::StatusOr<dcfs::SibylfsReport> report = dcfs::ReportFromFiles(
      args[kModeArg], args[kFstypeArg], args[kVerdictsArg], args[kListedArg],
      args[kExpectedArg]);
  if (!report.ok()) return Fail(report.status().ToString());
  for (const std::string &line : report->lines) {
    std::printf("%s\n", line.c_str());
  }
  if (std::fflush(stdout) == EOF) return Fail("cannot write the report");
  return dcfs::SibylfsExitStatus(report);
}

}  // namespace

int main(int argc, char *argv[]) {
  std::span<char *> argv_span = dcfs::SpanOf(argv, static_cast<size_t>(argc));
  std::vector<std::string_view> args(argv_span.begin(), argv_span.end());
  if (args.size() == kListedArgc && args[1] == "listed") {
    return Listed(args[2]);
  }
  if (args.size() == kReportArgc && args[1] == "report") return Report(args);
  return Fail(
      "usage: sibylfs_report listed FILE | report native|dcfs FSTYPE "
      "VERDICTS LISTED EXPECTED");
}
