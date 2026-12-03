// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
// spool_runner --spool=DIR --main_checkout=DIR --runner_checkout=DIR
//     --lanes=DIR [--once]
// The merge runner, the only writer of the main checkout (plan note
// docs/plan/notes/lane-containment-deploy-2026-10-31.md, sections 5 and 8a):
// it holds the spool's lock, answers what it had taken before a restart, then
// every request of incoming/ in name order, then waits for the next one. A
// request that fails in a way a restart cannot clear (a fast-forward of a
// dirty main) stops it: the queue waits in incoming/ for a human (fail-stop,
// section 5.5). tools/agents/spool_runner.service runs it as a user service.
// Exit codes: 0 after --once answered everything waiting; 1 an error; 2 usage.
#include <string>
#include <string_view>
#include <vector>

#include "absl/algorithm/container.h"
#include "absl/flags/flag.h"
#include "absl/flags/parse.h"
#include "absl/flags/usage.h"
#include "absl/status/status.h"
#include "absl/status/status_macros.h"
#include "absl/strings/str_format.h"
#include "dcfs/fd.h"
#include "tools/agents/spool_git.h"
#include "tools/agents/spool_runner.h"

// NOLINTBEGIN(misc-use-internal-linkage): the flag objects ABSL_FLAG defines
// are looked up by name from other translation units.
ABSL_FLAG(std::string, spool, "",
          "the spool directory, which must exist: incoming/, work/, answers/ "
          "and spool.lock.");
ABSL_FLAG(std::string, main_checkout, "",
          "the main checkout, the only one the runner writes.");
ABSL_FLAG(std::string, runner_checkout, "",
          "the runner's own clone of main (not a worktree of it), where "
          "merge_lane runs.");
ABSL_FLAG(std::string, lanes, "", "the directory that holds lane-N.");
ABSL_FLAG(std::string, git, "/usr/bin/git", "git's program.");
ABSL_FLAG(std::vector<std::string>, merge_lane,
          std::vector<std::string>({"/usr/bin/python3", "-I",
                                    "tools/agents/bazel_gate.py", "bazel",
                                    "run", "//tools/agents:merge_lane", "--"}),
          "comma-separated merge_lane command, run in the runner's checkout "
          "through the Bazel gate (section 5.4); [--check] --lane N --branch "
          "B are appended.");
ABSL_FLAG(bool, once, false,
          "answer what is waiting, then exit, instead of waiting for more.");
// NOLINTEND(misc-use-internal-linkage)

namespace {

constexpr std::string_view kUsage =
    "spool_runner --spool=DIR --main_checkout=DIR --runner_checkout=DIR "
    "--lanes=DIR [--once]: the merge runner, the only writer of main.";
constexpr int kErrorExit = 1;
constexpr int kUsageExit = 2;

absl::Status Serve(std::string_view spool, const dcfs::spool::GitPaths &paths,
                   bool once) {
  ASSIGN_OR_RETURN(dcfs::FileDescriptor lock, dcfs::spool::LockSpool(spool));
  dcfs::spool::GitOperations operations(paths);
  dcfs::spool::Runner runner(spool, operations);
  return runner.Serve([once] { return !once; });
}

}  // namespace

// NOLINTNEXTLINE(bugprone-exception-escape): only std::bad_alloc can escape.
int main(int argc, char **argv) {
  absl::SetProgramUsageMessage(kUsage);
  // ParseCommandLine leaves argv[0] and the positional arguments; there are
  // none.
  bool stray_arguments = absl::ParseCommandLine(argc, argv).size() != 1;
  dcfs::spool::GitPaths paths{.git = absl::GetFlag(FLAGS_git),
                              .main = absl::GetFlag(FLAGS_main_checkout),
                              .runner = absl::GetFlag(FLAGS_runner_checkout),
                              .lanes = absl::GetFlag(FLAGS_lanes),
                              .merge_lane = absl::GetFlag(FLAGS_merge_lane)};
  std::string spool = absl::GetFlag(FLAGS_spool);
  bool missing_directory = absl::c_any_of(
      std::vector<std::string_view>{spool, paths.main, paths.runner,
                                    paths.lanes},
      [](std::string_view directory) { return directory.empty(); });
  if (stray_arguments || missing_directory) {
    absl::FPrintF(stderr, "usage: %s\n", kUsage);
    return kUsageExit;
  }
  absl::Status served = Serve(spool, paths, absl::GetFlag(FLAGS_once));
  if (!served.ok()) {
    absl::FPrintF(stderr, "spool_runner: %s\n", served.ToString());
    return kErrorExit;
  }
  return 0;
}
