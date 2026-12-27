// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
#include "tools/mutation/program_host.h"

#include <string>
#include <string_view>
#include <utility>
#include <vector>

#include "absl/status/status.h"
#include "absl/status/status_builder.h"
#include "absl/status/status_macros.h"
#include "absl/status/statusor.h"
#include "absl/strings/str_cat.h"
#include "absl/strings/str_join.h"
#include "absl/time/time.h"
#include "bedrock/ret_check.h"
#include "bedrock/status.h"
#include "bedrock/syscalls.h"
#include "tools/gate_child.h"
#include "weakens/process_runner.h"

namespace dcfs {
namespace {

// timeout(1): the exit code if the time is over, and if it then had to kill.
constexpr int kTimeoutExpired = 124;
constexpr int kTimeoutKilled = 137;
// chosen: time for a Bazel client to tell its server, which cancels the build.
constexpr std::string_view kKillAfter = "--kill-after=60";

}  // namespace

ProgramHost::~ProgramHost() = default;

absl::StatusOr<ProgramOutcome> ChildProgramHost::Run(
    const ProgramRequest &request) {
  RET_CHECK(!request.argv.empty());
  std::vector<std::string> argv = {"env", "-C", request.directory};
  if (request.time_limit.has_value()) {
    argv.insert(argv.end(),
                {"timeout", std::string(kKillAfter),
                 absl::StrCat(absl::ToInt64Seconds(*request.time_limit))});
  }
  argv.insert(argv.end(), request.argv.begin(), request.argv.end());
  ASSIGN_OR_RETURN(std::string env, ResolveProgram("env", path_));
  ProgramOutcome outcome;
  ASSIGN_OR_RETURN(
      ChildResult result,
      RunWatched(env, argv,
                 {.streams = request.stdout_only ? ChildStreams::kStdout
                                                 : ChildStreams::kBoth,
                  .path = path_},
                 *signals_, [&outcome](std::string_view chunk) {
                   outcome.output.append(chunk);
                 }));
  if (result.interrupted) {
    // RunWatched leaves the signal there, where it would end the next program.
    RETURN_IF_ERROR(syscalls::signalfd_read(*signals_).status());
    return absl::StatusBuilder(absl::StatusCode::kCancelled)
           << "a signal ended the run";
  }
  bool expired =
      result.exit_code == kTimeoutExpired || result.exit_code == kTimeoutKilled;
  if (request.time_limit.has_value() && expired) {
    return ProgramOutcome{
        .exit_code = kOutOfTime,
        .output = absl::StrCat("out of time after ",
                               absl::FormatDuration(*request.time_limit), ": ",
                               absl::StrJoin(request.argv, " "))};
  }
  outcome.exit_code = result.exit_code;
  return outcome;
}

absl::StatusOr<std::string> OutputOfProgram(ProgramHost &host,
                                            const ProgramRequest &request) {
  ASSIGN_OR_RETURN(ProgramOutcome outcome, host.Run(request));
  if (outcome.exit_code != 0) {
    return InternalErrorBuilder()
           << absl::StrJoin(request.argv, " ") << " exited "
           << outcome.exit_code << ": " << outcome.output;
  }
  return std::move(outcome.output);
}

}  // namespace dcfs
