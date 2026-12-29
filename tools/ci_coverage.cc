// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
#include "tools/ci_coverage.h"

#include <cstdint>
#include <span>
#include <string>
#include <string_view>
#include <vector>

#include "absl/status/status.h"
#include "absl/status/status_macros.h"
#include "absl/status/statusor.h"
#include "absl/strings/ascii.h"
#include "absl/strings/str_cat.h"
#include "bedrock/status.h"
#include "tools/ci_test_driver.h"
#include "tools/coverage/reached_by_proofs.h"
#include "tools/coverage_gate.h"
#include "tools/lcov_report.h"
#include "tools/text_files.h"

namespace dcfs {
namespace {

// `bazel info KEY`, of the output base `base` options name.
absl::StatusOr<std::string> Info(std::vector<std::string> command,
                                 std::string_view key, CiHost &host) {
  command.insert(command.end(), {"info", std::string(key)});
  ASSIGN_OR_RETURN(CiProcessResult ran, host.Run(CiBazelArgv(command), true));
  if (ran.exit_code != 0) {
    return InternalErrorBuilder()
           << "bazel info " << key << " ended with " << ran.exit_code;
  }
  return std::string(absl::StripAsciiWhitespace(ran.output));
}

std::vector<std::string> Targets(const CiEnvironment &environment) {
  std::vector<std::string> targets = {"--", "//..."};
  if (!environment.kvm) {
    targets.insert(targets.end(), {"-//test/qemu:pjdfstest_test_xfs",
                                   "-//test/qemu:pjdfstest_test_btrfs"});
  }
  return targets;
}

// The exit status of `bazel coverage` in the output base `base`. Only what
// the tests need is built: `//...` also built the style findings and the IR
// reports, which no test of this run reads.
absl::StatusOr<int> RunCoverage(std::span<const std::string> args,
                                const std::string &base,
                                const CiEnvironment &environment,
                                CiHost &host) {
  std::vector<std::string> command = {base, "coverage", "--keep_going",
                                      "--build_tests_only"};
  if (!environment.profile.empty()) {
    ASSIGN_OR_RETURN(std::vector<std::string> profile,
                     CiProfileArgs(environment.profile, host));
    command.insert(command.end(), profile.begin(), profile.end());
  }
  command.insert(command.end(), args.begin(), args.end());
  std::vector<std::string> targets = Targets(environment);
  command.insert(command.end(), targets.begin(), targets.end());
  ASSIGN_OR_RETURN(CiProcessResult ran, host.Run(CiBazelArgv(command), false));
  return ran.exit_code;
}

// The lines that the proofs which took a test's place run (docs/coverage.md,
// "The lines that proofs run").
absl::StatusOr<std::string> LinesOfProofs(const std::string &base,
                                          CiHost &host) {
  constexpr std::string_view kTarget = "//tools/parser_proof:reached_lines";
  std::vector<std::string> command = {base, "build",
                                      "--remote_download_outputs=toplevel",
                                      std::string(kTarget)};
  ASSIGN_OR_RETURN(CiProcessResult ran, host.Run(CiBazelArgv(command), false));
  if (ran.exit_code != 0) {
    return InternalErrorBuilder()
           << "the build of " << kTarget << " ended with " << ran.exit_code;
  }
  ASSIGN_OR_RETURN(std::string bin, Info({base}, "bazel-bin", host));
  return host.ReadFile(
      absl::StrCat(bin, "/tools/parser_proof/reached_lines.txt"));
}

// Publishes the report of the run in the output base `base` and judges it.
absl::Status JudgeReport(const std::string &base,
                         const CiEnvironment &environment, CiHost &host) {
  ASSIGN_OR_RETURN(std::string output, Info({base}, "output_path", host));
  ASSIGN_OR_RETURN(
      std::string report,
      host.ReadFile(absl::StrCat(output, "/_coverage/_coverage_report.dat")));
  if (report.empty()) {
    return FailedPreconditionErrorBuilder() << "the combined report is empty";
  }
  RETURN_IF_ERROR(host.MakeDirectories("ci-coverage"));
  ASSIGN_OR_RETURN(std::string reached, LinesOfProofs(base, host));
  ASSIGN_OR_RETURN(bedrock::CoverageWithProofs with_proofs,
                   bedrock::AddReachedLines(CutToOurCode(report), reached,
                                            [&host](std::string_view path) {
                                              return host.ReadFile(path);
                                            }));
  host.Out(absl::StrCat("coverage: ", with_proofs.lines_added,
                        " lines that only proofs run are counted, ",
                        with_proofs.branches_left_out,
                        " of their branches are left out\n"));
  const std::string &lcov = with_proofs.lcov;
  RETURN_IF_ERROR(
      host.WriteFile("ci-coverage/coverage.lcov", lcov, OldText::kReplaced));
  // What runs hidden_names.cc is a plain host cc_test, metadata_cache.cc a
  // guest's unit test, and main.cc only the end-to-end tests: hits there prove
  // the whole path from a guest through its coverage disk to the report.
  for (std::string_view source :
       {"dcfs/hidden_names.cc", "dcfs/metadata_cache.cc", "dcfs/main.cc"}) {
    ASSIGN_OR_RETURN(uint64_t run, LinesRun(lcov, source));
    host.Out(absl::StrCat("coverage: ", run, " lines of ", source, " ran\n"));
  }
  ASSIGN_OR_RETURN(std::string baseline,
                   host.ReadFile("dcfs/coverage_baseline.txt"));
  ASSIGN_OR_RETURN(
      CoverageVerdict verdict,
      JudgeCoverage(lcov, baseline, with_proofs.branches_left_out));
  host.Out(verdict.report);
  RETURN_IF_ERROR(host.WriteFile("ci-coverage/gate.txt", verdict.report,
                                 OldText::kReplaced));
  if (!verdict.note.empty() && !environment.summary.empty()) {
    RETURN_IF_ERROR(
        host.WriteFile(environment.summary, verdict.note, OldText::kKept));
  }
  if (verdict.passed) return absl::OkStatus();
  return FailedPreconditionErrorBuilder() << verdict.failure;
}

absl::StatusOr<int> CoverageStatus(std::span<const std::string> args,
                                   const CiEnvironment &environment,
                                   CiHost &host) {
  // The runner's default output base, named so that the gate leaves it alone:
  // on a developer's machine it gives coverage a base of its own, while this
  // job has one configuration, and its toolchain restored in this base.
  ASSIGN_OR_RETURN(std::string base, Info({}, "output_base", host));
  base = absl::StrCat("--output_base=", base);
  ASSIGN_OR_RETURN(int status, RunCoverage(args, base, environment, host));
  host.Err(absl::StrCat(host.AcceleratorLine(), "\n"));
  absl::Status judged = JudgeReport(base, environment, host);
  if (judged.ok()) return status;
  host.Err(absl::StrCat("coverage: ", judged, "\n"));
  return 1;
}

}  // namespace

int DriveCiCoverage(std::span<const std::string> args,
                    const CiEnvironment &environment, CiHost &host) {
  absl::StatusOr<int> status = CoverageStatus(args, environment, host);
  if (!status.ok()) {
    host.Err(absl::StrCat("coverage: ", status.status(), "\n"));
    return 1;
  }
  if (*status != 0) CiKeepLogs("coverage", host);
  return *status;
}

}  // namespace dcfs
