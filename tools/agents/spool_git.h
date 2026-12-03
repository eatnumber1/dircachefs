// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
// The merge runner's real Operations: git and merge_lane run as child
// processes against the main checkout, the lanes and the runner's own clone
// (plan note docs/plan/notes/lane-containment-deploy-2026-10-31.md, section
// 8a, "The runner's checkout" and "Publish into main").
#ifndef DCFS_TOOLS_AGENTS_SPOOL_GIT_H_
#define DCFS_TOOLS_AGENTS_SPOOL_GIT_H_

#include <optional>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

#include "absl/status/status.h"
#include "absl/status/statusor.h"
#include "dcfs/subprocess.h"
#include "tools/agents/spool.pb.h"
#include "tools/agents/spool_runner.h"

namespace dcfs::spool {

// Where the runner finds its programs and repositories.
struct GitPaths {
  std::string git;     // the git program
  std::string main;    // the main checkout, the only one the runner writes
  std::string runner;  // the runner's own clone of main (lanes/runner)
  std::string lanes;   // the directory that holds lane-N
  // The merge_lane command, run in the runner's checkout with DCFS_MAIN_REPO
  // naming it; [--check] --lane N --branch B are appended. Its first word is
  // the program's path, not searched for in PATH.
  std::vector<std::string> merge_lane;
};

class GitOperations : public Operations {
 public:
  // Every git it runs gets an environment built from the caller's when it is
  // constructed, without the caller's GIT_* variables, and runs no hook.
  explicit GitOperations(GitPaths paths);

  absl::StatusOr<bool> LaneIsClone(int lane) override;
  absl::StatusOr<bool> LaneHasBranch(int lane,
                                     std::string_view branch) override;
  absl::StatusOr<bool> MainHasBranch(std::string_view branch) override;

  absl::StatusOr<bool> IsFastForward(const SpoolRequest &request) override;
  // Resets the runner's checkout to main's tip first (fetch main, checkout -B
  // main, clean -fd); a checkout that shares main's repository is an error.
  absl::StatusOr<Outcome> MergeLaneCheck(const SpoolRequest &request) override;
  Outcome MergeLaneMerge(const SpoolRequest &request) override;
  absl::Status PublishObjects(const SpoolRequest &request,
                              std::string_view commit) override;
  absl::Status FastForwardMain(const SpoolRequest &request,
                               std::string_view commit) override;
  absl::StatusOr<std::string> KeepFetch(const SpoolRequest &request) override;
  absl::Status KeepRef(const SpoolRequest &request,
                       std::string_view commit) override;
  absl::StatusOr<bool> MainHasObjects(const SpoolRequest &request,
                                      std::string_view commit) override;
  absl::StatusOr<bool> MainAtCommit(const SpoolRequest &request,
                                    std::string_view commit) override;
  absl::StatusOr<bool> MainHasKeepRef(const SpoolRequest &request,
                                      std::string_view commit) override;

 private:
  std::string LanePath(std::string_view lane) const;
  // `git -C directory ARGS...` (RunProgram, dcfs/subprocess.h): its wait
  // status and its output, `capture`'s streams.
  absl::StatusOr<ProgramRun> Git(std::string_view directory,
                                 std::vector<std::string> args,
                                 Capture capture = Capture::kOutput) const;
  // `git -C directory ARGS...` to its end: an error, with git's output, unless
  // it exited 0.
  absl::Status GitSucceeds(std::string_view directory,
                           std::vector<std::string> args) const;
  // What `git -C directory ARGS...` printed on standard output when it exited
  // 0; an error otherwise.
  absl::StatusOr<std::string> GitStdout(std::string_view directory,
                                        std::vector<std::string> args) const;
  // `git -C directory ARGS...` asked a yes-or-no question: its standard
  // output when it exited 0, nullopt when it exited `no`, and an error when it
  // cannot tell (it could not start, was killed, or exited with any other
  // status).
  absl::StatusOr<std::optional<std::string>> GitAnswer(
      std::string_view directory, std::vector<std::string> args, int no) const;
  // The commit `revision` names in the repository at `directory`.
  absl::StatusOr<std::string> Commit(std::string_view directory,
                                     std::string_view revision) const;
  // The commit the ref names in the repository at `directory`, "" when it has
  // no such ref, and an error when git cannot tell.
  absl::StatusOr<std::string> RefCommit(std::string_view directory,
                                        std::string_view ref) const;
  // merge_lane [--check] in the runner's checkout: passed when it exits 0.
  Outcome MergeLane(const SpoolRequest &request, bool check) const;
  absl::Status ResetRunnerCheckout() const;

  GitPaths paths_;
  // The whole environment of each git it runs.
  std::vector<std::pair<std::string, std::string>> environment_;
};

}  // namespace dcfs::spool

#endif  // DCFS_TOOLS_AGENTS_SPOOL_GIT_H_
