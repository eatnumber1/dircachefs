// SPDX-License-Identifier: MIT
// The merge runner's real Operations: git and merge_lane run as child
// processes against the main checkout, the lanes and the runner's own clone
// (plan note docs/plan/notes/lane-containment-deploy-2026-10-31.md, section
// 8a, "The runner's checkout" and "Publish into main").
#ifndef DCFS_TOOLS_AGENTS_SPOOL_GIT_H_
#define DCFS_TOOLS_AGENTS_SPOOL_GIT_H_

#include <string>
#include <string_view>
#include <utility>
#include <vector>

#include "absl/status/status.h"
#include "absl/status/statusor.h"
#include "tools/agents/spool.pb.h"
#include "tools/agents/spool_runner.h"

namespace dcfs::spool {

// A program to run: argv[0] is its path (not searched for in PATH).
struct Command {
  std::vector<std::string> argv;
  // The directory it starts in; empty for the caller's own.
  std::string directory;
  // Variables (name, value) added to (or replacing in) the caller's
  // environment.
  std::vector<std::pair<std::string, std::string>> environment;
  // Whether standard error comes back with standard output; when false it
  // goes where the caller's goes.
  bool with_stderr = true;
};

struct CommandResult {
  // The exit status, or 128 plus the signal that ended the program, as a
  // shell reports it; 127 for a program that could not be started.
  int exit_code = 0;
  // Its standard output, and its standard error if `with_stderr`.
  std::string output;
};

// Runs `command` to its end with fork and exec. The error is that of starting
// it, reading its output or waiting for it; a program that fails is a result.
absl::StatusOr<CommandResult> RunCommand(const Command &command);

// Where the runner finds its programs and repositories.
struct GitPaths {
  std::string git;     // the git program
  std::string main;    // the main checkout, the only one the runner writes
  std::string runner;  // the runner's own clone of main (lanes/runner)
  std::string lanes;   // the directory that holds lane-N
  // The merge_lane command, run in the runner's checkout with DCFS_MAIN_REPO
  // naming it; [--check] --lane N --branch B are appended.
  std::vector<std::string> merge_lane;
};

class GitOperations : public Operations {
 public:
  explicit GitOperations(GitPaths paths) : paths_(std::move(paths)) {}

  bool LaneIsClone(int lane) override;
  bool LaneHasBranch(int lane, std::string_view branch) override;
  bool MainHasBranch(std::string_view branch) override;

  bool IsFastForward(const SpoolRequest &request) override;
  // Resets the runner's checkout to main's tip first (fetch main, checkout -B
  // main, clean -fd), refusing a checkout that shares main's repository.
  Outcome MergeLaneCheck(const SpoolRequest &request) override;
  Outcome MergeLaneMerge(const SpoolRequest &request) override;
  absl::Status PublishObjects(const SpoolRequest &request,
                              std::string_view commit) override;
  absl::Status FastForwardMain(const SpoolRequest &request,
                               std::string_view commit) override;
  absl::StatusOr<std::string> KeepFetch(const SpoolRequest &request) override;
  absl::Status KeepRef(const SpoolRequest &request,
                       std::string_view commit) override;
  bool MainHasObjects(const SpoolRequest &request,
                      std::string_view commit) override;
  bool MainAtCommit(const SpoolRequest &request,
                    std::string_view commit) override;
  bool MainHasKeepRef(const SpoolRequest &request,
                      std::string_view commit) override;

 private:
  std::string LanePath(std::string_view lane) const;
  // `git -C directory ARGS...`: its exit code and its output.
  absl::StatusOr<CommandResult> Git(std::string_view directory,
                                    std::vector<std::string> args,
                                    bool with_stderr = true) const;
  // `git -C directory ARGS...` to its end: an error, with git's output, unless
  // it exited 0.
  absl::Status GitSucceeds(std::string_view directory,
                           std::vector<std::string> args) const;
  // What `git -C directory ARGS...` printed on standard output when it exited
  // 0; an error otherwise.
  absl::StatusOr<std::string> GitStdout(std::string_view directory,
                                        std::vector<std::string> args) const;
  // The commit `revision` names in the repository at `directory`.
  absl::StatusOr<std::string> Commit(std::string_view directory,
                                     std::string_view revision) const;
  // merge_lane [--check] in the runner's checkout: passed when it exits 0.
  Outcome MergeLane(const SpoolRequest &request, bool check) const;
  absl::Status ResetRunnerCheckout() const;

  GitPaths paths_;
};

}  // namespace dcfs::spool

#endif  // DCFS_TOOLS_AGENTS_SPOOL_GIT_H_
