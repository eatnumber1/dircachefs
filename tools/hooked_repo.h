// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
// A scratch repository with the tracked git hooks (tools/githooks) and their
// programs installed, for the tests of the hooks (git is on the host only).
#ifndef DCFS_TOOLS_HOOKED_REPO_H_
#define DCFS_TOOLS_HOOKED_REPO_H_

#include <cstddef>
#include <optional>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

#include "tools/script_test.h"

namespace dcfs {

using HookVariables = std::vector<std::pair<std::string, std::string>>;

struct HookRunOptions {
  std::optional<std::string_view> input = std::nullopt;
  // The repository, if empty.
  std::string directory = {};
  HookVariables environment = {};
};

class HookedRepo {
 public:
  // Makes the repository in the new directory `name`, on the branch main and
  // with itself as origin: a lane's origin is the main checkout, a local path.
  // Every failure is one of the test that runs.
  explicit HookedRepo(std::string_view name);

  const std::string &root() const { return root_; }
  std::string Path(std::string_view relative) const;
  std::string InstalledHook() const;

  // Runs `program` (found on PATH unless it has a '/').
  ScriptOutcome Run(std::string_view program,
                    const std::vector<std::string> &args,
                    const HookRunOptions &options = {}) const;
  ScriptOutcome TryGit(const std::vector<std::string> &args,
                       const HookRunOptions &options = {}) const;
  // git, which must succeed; what it printed, without the last newline.
  std::string Git(const std::vector<std::string> &args,
                  const HookRunOptions &options = {}) const;
  std::string Rev(std::string_view revision) const;
  void InstallHooks(const std::vector<std::string> &args = {},
                    const HookRunOptions &options = {}) const;

  void Write(std::string_view relative, std::string_view text) const;
  // Commits the message `message`, with no change needed.
  ScriptOutcome CommitMessage(std::string_view message) const;
  // Writes and stages the files (path, text), and commits them with the
  // subject `subject` and the lines `trailers`.
  ScriptOutcome CommitFiles(
      const std::vector<std::pair<std::string, std::string>> &files,
      std::string_view subject, std::string_view trailers = "") const;

  // Puts the fake Bazel (tools/fake_hook_bazel.cc) at tools/bazel, which
  // fails if `fails`. BazelLog has a line for each run.
  void PutBazel(bool fails = false);
  std::string BazelLog() const;

  // Runs `program` with its first call of git failing, then its second, and so
  // on for the first `calls` of them, and expects `refused` each time; then
  // with none failing, which it returns.
  ScriptOutcome RunWithEachGitFailing(std::string_view program,
                                      const std::vector<std::string> &args,
                                      int refused, size_t calls) const;

 private:
  std::string root_;
  bool bazel_fails_ = false;
};

// A message the hook accepts, with the lines `trailers`.
std::string GoodMessage(std::string_view subject,
                        std::string_view trailers = "");

}  // namespace dcfs

#endif  // DCFS_TOOLS_HOOKED_REPO_H_
