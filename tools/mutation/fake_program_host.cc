// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
#include "tools/mutation/fake_program_host.h"

#include <array>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

#include "absl/algorithm/container.h"
#include "absl/status/status_macros.h"
#include "absl/status/statusor.h"
#include "absl/strings/str_join.h"
#include "bedrock/status.h"
#include "tools/mutation/program_host.h"
#include "tools/script_test.h"
#include "weakens/process_runner.h"

namespace dcfs {

void FakeProgramHost::Fake(std::string_view name, Answer answer) {
  fakes_.insert_or_assign(std::string(name), std::move(answer));
}

absl::StatusOr<ProgramOutcome> FakeProgramHost::Run(
    const ProgramRequest &request) {
  constexpr std::array<std::string_view, 4> kReal = {"chmod", "git", "rm",
                                                     "tar"};
  RETURN_IF_ERROR(gatekeeper_());
  const std::string &name = request.argv.front();
  std::vector<std::string> arguments(request.argv.begin() + 1,
                                     request.argv.end());
  if (auto fake = fakes_.find(name); fake != fakes_.end()) {
    calls_[name].push_back(absl::StrJoin(arguments, " "));
    return fake->second(request);
  }
  if (!absl::c_contains(kReal, name)) {
    return PermissionDeniedErrorBuilder()
           << "the test has no fake of " << absl::StrJoin(request.argv, " ");
  }
  ASSIGN_OR_RETURN(std::string program,
                   ResolveProgram(name, ScriptEnv("PATH")));
  ASSIGN_OR_RETURN(
      ScriptOutcome outcome,
      RunScript(program, arguments,
                {.capture = request.stdout_only ? ScriptCapture::kStdout
                                                : ScriptCapture::kOutput,
                 .directory = request.directory}));
  return ProgramOutcome{.exit_code = outcome.exit_code,
                        .output = std::move(outcome.output)};
}

std::vector<std::string> FakeProgramHost::CallsOf(std::string_view name) const {
  auto calls = calls_.find(name);
  return calls == calls_.end() ? std::vector<std::string>() : calls->second;
}

}  // namespace dcfs
