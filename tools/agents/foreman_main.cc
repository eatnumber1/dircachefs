// SPDX-License-Identifier: MIT
// The foreman in C++ (docs/plan/notes/foreman-cpp-design-2026-10-27.md):
//   foreman launch --lane=DIR --branch=NAME --step=ID --runs=DIR [flags]
//   foreman stop --runs=DIR --run=ID
// launch prints the run id and exits while the run's owner goes on. Exit
// codes: 0 done, 3 refused (lane held, or unsafe to start in), 1 error, 2
// usage.
#include <string>
#include <string_view>
#include <vector>

#include "absl/flags/flag.h"
#include "absl/flags/parse.h"
#include "absl/flags/usage.h"
#include "absl/status/status.h"
#include "absl/status/statusor.h"
#include "absl/strings/str_cat.h"
#include "absl/strings/str_format.h"
#include "absl/strings/strip.h"
#include "tools/agents/foreman_launch.h"
#include "tools/agents/foreman_preflight.h"
#include "tools/agents/foreman_wait.h"
#include "tools/process_runner.h"

// NOLINTBEGIN(misc-use-internal-linkage): the flag objects ABSL_FLAG defines
// are looked up by name from other translation units.
ABSL_FLAG(std::string, lane, "", "launch: the lane's checkout.");
ABSL_FLAG(std::string, branch, "", "launch: the step's branch.");
ABSL_FLAG(std::string, step, "", "launch: the plan step, in the run id.");
ABSL_FLAG(std::string, base, "main", "launch: the ref a new branch starts at.");
ABSL_FLAG(std::string, runs, "",
          "launch, stop, wait: the directory of run directories.");
ABSL_FLAG(std::string, run, "", "stop, wait: the run id launch printed.");
ABSL_FLAG(std::string, until, "",
          "wait: wait until this state is reached or the run ends.");
ABSL_FLAG(std::string, launcher_address, "",
          "launch: where the run's reports go (recorded in launch.json).");
ABSL_FLAG(std::string, existing, "continue",
          "launch: `continue` an existing branch as it is, or `refuse` one "
          "that has commits the base lacks.");
ABSL_FLAG(std::string, worker_command, "true",
          "launch: the worker's shell command line (with no --backend).");
ABSL_FLAG(std::string, reviewer_command, "true",
          "launch: the reviewer's shell command line.");
ABSL_FLAG(std::string, backend, "",
          "launch: the CLI that runs the roles: `opencode`, or empty to run "
          "the --worker_command and --reviewer_command shell lines.");
ABSL_FLAG(std::string, backend_binary, "",
          "launch: the path of the backend's program (execv does not search "
          "PATH).");
ABSL_FLAG(std::string, model, "",
          "launch: provider/model of the worker (and of the reviewer, unless "
          "--reviewer_model).");
ABSL_FLAG(std::string, reviewer_model, "",
          "launch: provider/model of the "
          "reviewer.");
ABSL_FLAG(std::string, worker_prompt, "", "launch: what the worker is told.");
ABSL_FLAG(std::string, reviewer_prompt, "",
          "launch: what the reviewer is told.");
// NOLINTEND(misc-use-internal-linkage)

namespace {

constexpr int kUsageExit = 2;
constexpr int kRefusedExit = 3;
constexpr int kErrorExit = 1;

constexpr std::string_view kUsage =
    "usage: foreman launch --lane=DIR --branch=NAME --step=ID --runs=DIR\n"
    "       foreman stop --runs=DIR --run=ID\n"
    "       foreman wait [--runs=DIR] [--until=STATE] <RUN|--run=ID>\n";

// The value of `name` in the environment `envp` (main's third argument), or "".
std::string Env(char **envp, std::string_view name) {
  for (; *envp != nullptr; ++envp) {
    std::string_view entry = *envp;
    if (absl::ConsumePrefix(&entry, name) && absl::ConsumePrefix(&entry, "=")) {
      return std::string(entry);
    }
  }
  return "";
}

int Report(const absl::Status &status) {
  absl::FPrintF(stderr, "foreman: %s\n", status.ToString());
  return absl::IsUnavailable(status) || absl::IsFailedPrecondition(status) ||
                 absl::IsInvalidArgument(status)
             ? kRefusedExit
             : kErrorExit;
}

}  // namespace

// NOLINTNEXTLINE(bugprone-exception-escape): only std::bad_alloc can escape.
int main(int argc, char **argv, char **envp) {
  absl::SetProgramUsageMessage(kUsage);
  const std::vector<char *> rest = absl::ParseCommandLine(argc, argv);
  if (rest.size() < 2 || rest.size() > 3) {
    absl::FPrintF(stderr, "%s", kUsage);
    return kUsageExit;
  }
  const std::string_view command = rest[1];
  if (command == "stop") {
    const absl::Status stopped = dcfs::foreman::RequestStop(
        absl::StrCat(absl::GetFlag(FLAGS_runs), "/", absl::GetFlag(FLAGS_run)));
    return stopped.ok() ? 0 : Report(stopped);
  }
  if (command == "wait") {
    std::string run_dir;
    if (!absl::GetFlag(FLAGS_runs).empty() &&
        !absl::GetFlag(FLAGS_run).empty()) {
      run_dir = absl::StrCat(absl::GetFlag(FLAGS_runs), "/",
                             absl::GetFlag(FLAGS_run));
    } else if (!absl::GetFlag(FLAGS_run).empty()) {
      run_dir = absl::GetFlag(FLAGS_run);
    } else if (rest.size() == 3) {
      if (!absl::GetFlag(FLAGS_runs).empty()) {
        run_dir = absl::StrCat(absl::GetFlag(FLAGS_runs), "/", rest[2]);
      } else {
        run_dir = rest[2];
      }
    } else {
      absl::FPrintF(stderr, "%s", kUsage);
      return kUsageExit;
    }
    const absl::StatusOr<dcfs::foreman::WaitResult> waited =
        dcfs::foreman::WaitForRun({
            .run_dir = run_dir,
            .until_state = absl::GetFlag(FLAGS_until),
        });
    if (!waited.ok()) return Report(waited.status());
    absl::PrintF("%s\n", waited->outcome);
    return waited->outcome == "refuse" ? kRefusedExit : 0;
  }
  if (command != "launch") {
    absl::FPrintF(stderr, "%s", kUsage);
    return kUsageExit;
  }
  dcfs::foreman::LaunchOptions options = {
      .lane = absl::GetFlag(FLAGS_lane),
      .branch = absl::GetFlag(FLAGS_branch),
      .step = absl::GetFlag(FLAGS_step),
      .base = absl::GetFlag(FLAGS_base),
      .runs_dir = absl::GetFlag(FLAGS_runs),
      .launcher_address = absl::GetFlag(FLAGS_launcher_address),
      .worker_command = absl::GetFlag(FLAGS_worker_command),
      .reviewer_command = absl::GetFlag(FLAGS_reviewer_command),
      .backend = absl::GetFlag(FLAGS_backend),
      .backend_binary = absl::GetFlag(FLAGS_backend_binary),
      .model = absl::GetFlag(FLAGS_model),
      .reviewer_model = absl::GetFlag(FLAGS_reviewer_model),
      .worker_prompt = absl::GetFlag(FLAGS_worker_prompt),
      .reviewer_prompt = absl::GetFlag(FLAGS_reviewer_prompt)};
  const std::string existing = absl::GetFlag(FLAGS_existing);
  if (existing != "continue" && existing != "refuse") {
    absl::FPrintF(stderr, "%s", kUsage);
    return kUsageExit;
  }
  options.existing = existing == "refuse" ? dcfs::foreman::Existing::kRefuse
                                          : dcfs::foreman::Existing::kContinue;
  dcfs::test_first::ProcessRunner git(Env(envp, "PATH"));
  const absl::StatusOr<dcfs::foreman::LaunchResult> launched =
      dcfs::foreman::Launch(git, options);
  if (!launched.ok()) return Report(launched.status());
  absl::PrintF("%s\n", launched->run_id);
  return 0;
}
