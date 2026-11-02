// SPDX-License-Identifier: MIT
#include "tools/agents/spool_git.h"

#include <fcntl.h>  // AT_SYMLINK_NOFOLLOW
// WIFSIGNALED, WTERMSIG and WEXITSTATUS, and setenv(3): misc-include-cleaner
// attributes them to this C header (docs/style.md, "A POSIX macro").
// NOLINTNEXTLINE(modernize-deprecated-headers): they are defined here.
#include <stdlib.h>
#include <sys/socket.h>
#include <sys/types.h>
#include <unistd.h>

#include <iterator>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

#include "absl/status/status.h"
#include "absl/status/status_macros.h"
#include "absl/status/statusor.h"
#include "absl/strings/ascii.h"
#include "absl/strings/str_cat.h"
#include "absl/strings/str_split.h"
#include "dcfs/backing_syscalls.h"
#include "dcfs/fd.h"
#include "dcfs/status.h"
#include "dcfs/subprocess.h"
#include "dcfs/syscalls.h"
#include "dcfs/syscalls_process.h"
#include "tools/agents/spool.pb.h"
#include "tools/agents/spool_runner.h"

namespace dcfs::spool {
namespace {

// What the child exits with when it cannot get to the program: sh(1)'s
// convention (126: found but could not be run, 127: not found), as RunProgram
// (dcfs/subprocess.h) does.
constexpr int kRedirectFailed = 126;
constexpr int kNotStarted = 127;
// As a shell reports a death by signal: 128 plus the signal (bash(1), "Exit
// Status").
constexpr int kSignalStatusBase = 128;

// In the child: standard output, and standard error if `with_stderr`,
// become `fd`.
absl::Status Redirect(bool with_stderr, const FileDescriptor &fd) {
  RETURN_IF_ERROR(syscalls::dup2(fd, STDOUT_FILENO));
  if (with_stderr) RETURN_IF_ERROR(syscalls::dup2(fd, STDERR_FILENO));
  return absl::OkStatus();
}

// In the child, after the fork: adds NAME=value entries to the environment
// that execv(2) hands on (execve(2) is not allowed here,
// tools/banned_symbols.txt).
void AddEnvironment(const std::vector<std::string> &environment) {
  // NOLINTBEGIN(concurrency-mt-unsafe): the runner has one thread, and this is
  // the child of its fork: nothing else reads the environment.
  for (const std::string &entry : environment) {
    size_t equals = entry.find('=');
    if (equals == std::string::npos) continue;
    setenv(entry.substr(0, equals).c_str(), entry.substr(equals + 1).c_str(),
           1);
  }
  // NOLINTEND(concurrency-mt-unsafe)
}

std::string Trimmed(std::string_view text) {
  return std::string(absl::StripTrailingAsciiWhitespace(text));
}

}  // namespace

absl::StatusOr<CommandResult> RunCommand(const Command &command) {
  if (command.argv.empty()) {
    return InvalidArgumentErrorBuilder() << "no program";
  }
  ASSIGN_OR_RETURN(auto channel, syscalls::socketpair(AF_UNIX, SOCK_STREAM, 0));
  ASSIGN_OR_RETURN(pid_t child, syscalls::fork());
  if (child == 0) {
    if (!Redirect(command.with_stderr, channel.second).ok()) {
      syscalls::_exit(kRedirectFailed);
    }
    if (!command.directory.empty() &&
        !syscalls::chdir(command.directory).ok()) {
      syscalls::_exit(kNotStarted);
    }
    AddEnvironment(command.environment);
    syscalls::execv(command.argv.front(), command.argv).IgnoreError();
    syscalls::_exit(kNotStarted);
  }
  CommandResult result;
  absl::Status read = absl::OkStatus();
  channel.second.Close().IgnoreError();
  absl::StatusOr<std::string> output = ReadAll(channel.first);
  if (output.ok()) {
    result.output = *std::move(output);
  } else {
    read = output.status();
    // A child with output pending is blocked writing it; it ends only when
    // nobody can read it any more (EPIPE).
    channel.first.Close().IgnoreError();
  }
  // A child that was started is always waited for.
  int wait_status = 0;
  RETURN_IF_ERROR(syscalls::waitpid(child, &wait_status, 0).status());
  RETURN_IF_ERROR(read);
  result.exit_code = WIFSIGNALED(wait_status)
                         ? kSignalStatusBase + WTERMSIG(wait_status)
                         : WEXITSTATUS(wait_status);
  return result;
}

std::string GitOperations::LanePath(std::string_view lane) const {
  return absl::StrCat(paths_.lanes, "/lane-", lane);
}

absl::StatusOr<CommandResult> GitOperations::Git(std::string_view directory,
                                                 std::vector<std::string> args,
                                                 bool with_stderr) const {
  Command command{.argv = {paths_.git, "-C", std::string(directory)},
                  .with_stderr = with_stderr};
  command.argv.insert(command.argv.end(), std::make_move_iterator(args.begin()),
                      std::make_move_iterator(args.end()));
  return RunCommand(command);
}

absl::Status GitOperations::GitSucceeds(std::string_view directory,
                                        std::vector<std::string> args) const {
  std::string name = args.front();
  ASSIGN_OR_RETURN(CommandResult run, Git(directory, std::move(args)));
  if (run.exit_code != 0) {
    return FailedPreconditionErrorBuilder()
           << "git " << name << " failed in " << directory << ": "
           << Trimmed(run.output);
  }
  return absl::OkStatus();
}

absl::StatusOr<std::string> GitOperations::GitStdout(
    std::string_view directory, std::vector<std::string> args) const {
  std::string name = args.front();
  ASSIGN_OR_RETURN(CommandResult run,
                   Git(directory, std::move(args), /*with_stderr=*/false));
  if (run.exit_code != 0) {
    return FailedPreconditionErrorBuilder()
           << "git " << name << " failed in " << directory;
  }
  return std::move(run.output);
}

absl::StatusOr<std::string> GitOperations::Commit(
    std::string_view directory, std::string_view revision) const {
  ASSIGN_OR_RETURN(std::string sha,
                   GitStdout(directory, {"rev-parse", "--verify", "--quiet",
                                         absl::StrCat(revision, "^{commit}")}));
  return Trimmed(sha);
}

// A clone has its own repository: `git rev-parse --git-dir` run at its top
// prints ".git" (git-rev-parse(1), --git-dir: "The path shown, when relative,
// is relative to the current working directory"). A worktree's .git is a file
// naming main's repository, and a directory below main finds main's .git: both
// print another path.
bool GitOperations::LaneIsClone(int lane) {
  absl::StatusOr<std::string> git_dir =
      GitStdout(LanePath(absl::StrCat(lane)), {"rev-parse", "--git-dir"});
  return git_dir.ok() && Trimmed(*git_dir) == ".git";
}

bool GitOperations::LaneHasBranch(int lane, std::string_view branch) {
  return Commit(LanePath(absl::StrCat(lane)),
                absl::StrCat("refs/heads/", branch))
      .ok();
}

bool GitOperations::MainHasBranch(std::string_view branch) {
  return Commit(paths_.main, absl::StrCat("refs/heads/", branch)).ok();
}

bool GitOperations::IsFastForward(const SpoolRequest &request) {
  absl::StatusOr<std::string> main_tip = Commit(paths_.main, "refs/heads/main");
  if (!main_tip.ok()) return false;
  // git-merge-base(1), --is-ancestor: exits 0 if the first commit is an
  // ancestor of the second; the lane must have main's tip to say so.
  return GitSucceeds(LanePath(request.lane()),
                     {"merge-base", "--is-ancestor", *main_tip,
                      absl::StrCat("refs/heads/", request.branch())})
      .ok();
}

// The runner's checkout at main's tip, its own repository (section 8a, "The
// runner's checkout"): a worktree of main shares main's objects, so a fetch
// there would write main (formal/lane_containment.tla, above RunnerCrash).
absl::Status GitOperations::ResetRunnerCheckout() const {
  std::vector<std::string> common = {"rev-parse", "--path-format=absolute",
                                     "--git-common-dir"};
  ASSIGN_OR_RETURN(std::string runner_common, GitStdout(paths_.runner, common));
  ASSIGN_OR_RETURN(std::string main_common, GitStdout(paths_.main, common));
  if (Trimmed(runner_common) == Trimmed(main_common)) {
    return FailedPreconditionErrorBuilder()
           << "the runner's checkout " << paths_.runner
           << " shares the main repository; it must be a clone of its own";
  }
  RETURN_IF_ERROR(GitSucceeds(paths_.runner,
                              {"fetch", "-q", paths_.main, "refs/heads/main"}));
  // -f: a changed file of a crashed request does not stop the reset; clean
  // -fd, not -x: Bazel's ignored convenience symlinks stay (section 8a).
  RETURN_IF_ERROR(GitSucceeds(
      paths_.runner, {"checkout", "-q", "-f", "-B", "main", "FETCH_HEAD"}));
  return GitSucceeds(paths_.runner, {"clean", "-q", "-f", "-d"});
}

absl::StatusOr<CommandResult> GitOperations::MergeLane(
    const SpoolRequest &request, bool check) const {
  Command command{
      .argv = paths_.merge_lane,
      .directory = paths_.runner,
      .environment = {absl::StrCat("DCFS_MAIN_REPO=", paths_.runner)}};
  if (check) command.argv.emplace_back("--check");
  for (std::string_view arg :
       {std::string_view("--lane"), std::string_view(request.lane()),
        std::string_view("--branch"), std::string_view(request.branch())}) {
    command.argv.emplace_back(arg);
  }
  return RunCommand(command);
}

Outcome GitOperations::MergeLaneCheck(const SpoolRequest &request) {
  absl::Status reset = ResetRunnerCheckout();
  if (!reset.ok()) {
    return {.ok = false,
            .tail = absl::StrCat("resetting the runner's checkout: ", reset)};
  }
  absl::StatusOr<CommandResult> run = MergeLane(request, /*check=*/true);
  if (!run.ok()) {
    return {.ok = false,
            .tail = absl::StrCat("running merge_lane: ", run.status())};
  }
  return {.ok = run->exit_code == 0, .tail = std::move(run->output)};
}

Outcome GitOperations::MergeLaneMerge(const SpoolRequest &request) {
  absl::StatusOr<CommandResult> run = MergeLane(request, /*check=*/false);
  if (!run.ok()) {
    return {.ok = false,
            .tail = absl::StrCat("running merge_lane: ", run.status())};
  }
  if (run->exit_code != 0) return {.ok = false, .tail = std::move(run->output)};
  absl::StatusOr<std::string> commit = Commit(paths_.runner, "refs/heads/main");
  if (!commit.ok()) {
    return {.ok = false,
            .tail = absl::StrCat(
                run->output, "reading the merged commit: ", commit.status())};
  }
  return {.ok = true, .tail = std::move(run->output), .commit = *commit};
}

// Objects only: no ref and no FETCH_HEAD of main changes (git-fetch(1),
// --no-write-fetch-head). The runner's main is the checked commit; fetching
// the ref, not the commit's name, needs no uploadpack.allowAnySHA1InWant
// (git-config(1): "Defaults to false").
absl::Status GitOperations::PublishObjects(const SpoolRequest &request,
                                           std::string_view commit) {
  RETURN_IF_ERROR(
      GitSucceeds(paths_.main, {"fetch", "-q", "--no-write-fetch-head",
                                paths_.runner, "refs/heads/main"}));
  if (!MainHasObjects(request, commit)) {
    return FailedPreconditionErrorBuilder()
           << "the runner's checkout did not give main the objects of "
           << commit;
  }
  return absl::OkStatus();
}

// The read-only checks of section 8a, "Publish into main", then the
// fast-forward. A retry after the ref moved is "Already up to date" and exits
// 0 (git-merge(1)).
absl::Status GitOperations::FastForwardMain(const SpoolRequest & /*request*/,
                                            std::string_view commit) {
  absl::StatusOr<std::string> head =
      GitStdout(paths_.main, {"symbolic-ref", "-q", "HEAD"});
  if (!head.ok() || Trimmed(*head) != "refs/heads/main") {
    return FailedPreconditionErrorBuilder() << "main is not on refs/heads/main";
  }
  ASSIGN_OR_RETURN(std::string changed,
                   GitStdout(paths_.main, {"status", "--porcelain",
                                           "--untracked-files=no"}));
  if (!changed.empty()) {
    return FailedPreconditionErrorBuilder()
           << "main has an uncommitted change: " << Trimmed(changed);
  }
  // Every file the commits add must have no file of main's at its path: git
  // overwrites an ignored one (gitignore(5)), and refuses an untracked one only
  // as a whole.
  ASSIGN_OR_RETURN(std::string added,
                   GitStdout(paths_.main, {"diff", "--name-only",
                                           "--no-renames", "--diff-filter=A",
                                           "-z", "HEAD", std::string(commit)}));
  for (std::string_view path : absl::StrSplit(added, '\0', absl::SkipEmpty())) {
    if (backing::Fstatat(DirFd::Cwd(), absl::StrCat(paths_.main, "/", path),
                         AT_SYMLINK_NOFOLLOW)
            .ok()) {
      return FailedPreconditionErrorBuilder()
             << "main has an untracked file " << path
             << " where the commits add one";
    }
  }
  return GitSucceeds(paths_.main,
                     {"merge", "-q", "--ff-only", std::string(commit)});
}

absl::StatusOr<std::string> GitOperations::KeepFetch(
    const SpoolRequest &request) {
  std::string lane = LanePath(request.lane());
  std::string ref = absl::StrCat("refs/heads/", request.branch());
  ASSIGN_OR_RETURN(std::string commit, Commit(lane, ref));
  RETURN_IF_ERROR(GitSucceeds(
      paths_.main, {"fetch", "-q", "--no-write-fetch-head", lane, ref}));
  if (!MainHasObjects(request, commit)) {
    // The branch moved between the two reads: the commit read first is not
    // what the fetch brought.
    return FailedPreconditionErrorBuilder()
           << "lane-" << request.lane() << "'s branch moved during the fetch";
  }
  return commit;
}

// Create-only: an empty <oldvalue> makes sure "that the ref you are creating
// does not exist" (git-update-ref(1)).
absl::Status GitOperations::KeepRef(const SpoolRequest &request,
                                    std::string_view commit) {
  return GitSucceeds(
      paths_.main,
      {"update-ref", absl::StrCat("refs/heads/keep-", request.name()),
       std::string(commit), ""});
}

// Every object the commit reaches is in main: a fetch that stopped part way
// may have left some of them loose (git-rev-list(1), --missing=error).
bool GitOperations::MainHasObjects(const SpoolRequest & /*request*/,
                                   std::string_view commit) {
  return GitSucceeds(paths_.main,
                     {"rev-list", "--quiet", "--objects", "--missing=error",
                      std::string(commit), "--not", "refs/heads/main"})
      .ok();
}

bool GitOperations::MainAtCommit(const SpoolRequest & /*request*/,
                                 std::string_view commit) {
  absl::StatusOr<std::string> tip = Commit(paths_.main, "refs/heads/main");
  return tip.ok() && *tip == commit;
}

bool GitOperations::MainHasKeepRef(const SpoolRequest &request,
                                   std::string_view commit) {
  absl::StatusOr<std::string> keep =
      Commit(paths_.main, absl::StrCat("refs/heads/keep-", request.name()));
  return keep.ok() && *keep == commit;
}

}  // namespace dcfs::spool
