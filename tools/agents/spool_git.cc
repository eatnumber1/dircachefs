// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
#include "tools/agents/spool_git.h"

#include <fcntl.h>     // AT_SYMLINK_NOFOLLOW
#include <sys/wait.h>  // W_EXITCODE

#include <cerrno>
#include <iterator>
#include <optional>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

#include "absl/status/status.h"
#include "absl/status/status_macros.h"
#include "absl/status/statusor.h"
#include "absl/strings/ascii.h"
#include "absl/strings/match.h"
#include "absl/strings/str_cat.h"
#include "absl/strings/str_split.h"
#include "absl/strings/strip.h"
#include "dcfs/backing_syscalls.h"
#include "dcfs/fd.h"
#include "dcfs/status.h"
#include "dcfs/subprocess.h"
#include "dcfs/syscalls_process.h"
#include "tools/agents/spool.pb.h"
#include "tools/agents/spool_runner.h"

namespace dcfs::spool {
namespace {

std::string Trimmed(std::string_view text) {
  return std::string(absl::StripTrailingAsciiWhitespace(text));
}

// Whether the program exited with status 0: the wait status "shall be 0 if
// and only if the status returned is from a terminated child process" that
// returned 0 from main or called exit with 0 (POSIX.1-2017, wait()).
bool ExitedZero(const ProgramRun &run) { return run.wait_status == 0; }

// The whole environment of every git the runner runs (git(1), "ENVIRONMENT
// VARIABLES"): the runner's own without its GIT_* variables, any of which
// could point git elsewhere (GIT_DIR "specifies a path to use instead of the
// default .git") or lend main objects it does not have
// (GIT_ALTERNATE_OBJECT_DIRECTORIES); then no system-wide configuration
// (GIT_CONFIG_NOSYSTEM), messages in the C locale, and the identity of the
// reflog entries it writes (GIT_COMMITTER_NAME is used "when writing
// reflogs"). GIT_EXEC_PATH is not passed on: paths_.git names the git program,
// which finds its own helpers (git(1), --exec-path), and an inherited value
// would point it at others.
std::vector<std::pair<std::string, std::string>> GitEnvironment() {
  std::vector<std::pair<std::string, std::string>> environment;
  for (std::string_view variable : syscalls::environment()) {
    if (variable.starts_with("GIT_")) continue;
    environment.push_back(absl::StrSplit(variable, absl::MaxSplits('=', 1)));
  }
  // Last: the child sets each after an inherited one of the same name, and
  // setenv(3) replaces it.
  environment.insert(environment.end(),
                     {{"GIT_CONFIG_NOSYSTEM", "1"},
                      {"LC_ALL", "C"},
                      {"GIT_COMMITTER_NAME", "dcfs merge runner"},
                      {"GIT_COMMITTER_EMAIL", "spool-runner@dcfs.invalid"}});
  return environment;
}

}  // namespace

GitOperations::GitOperations(GitPaths paths)
    : paths_(std::move(paths)), environment_(GitEnvironment()) {}

std::string GitOperations::LanePath(std::string_view lane) const {
  return absl::StrCat(paths_.lanes, "/lane-", lane);
}

absl::StatusOr<ProgramRun> GitOperations::Git(std::string_view directory,
                                              std::vector<std::string> args,
                                              Capture capture) const {
  // No hook runs: the real main's core.hooksPath is a tracked directory, which
  // a lane's commit could add a hook to, and git looks for each hook in that
  // directory (git-config(1), core.hooksPath), which /dev/null is not.
  std::vector<std::string> argv = {paths_.git, "-c", "core.hooksPath=/dev/null",
                                   "-C", std::string(directory)};
  argv.insert(argv.end(), std::make_move_iterator(args.begin()),
              std::make_move_iterator(args.end()));
  // The runner has one thread, as an environment for the child requires
  // (dcfs/subprocess.h).
  return RunProgram(paths_.git, argv, capture,
                    {.environment = environment_, .replace_environment = true});
}

absl::Status GitOperations::GitSucceeds(std::string_view directory,
                                        std::vector<std::string> args) const {
  std::string name = args.front();
  ASSIGN_OR_RETURN(ProgramRun run, Git(directory, std::move(args)));
  if (!ExitedZero(run)) {
    return FailedPreconditionErrorBuilder()
           << "git " << name << " failed in " << directory << ": "
           << Trimmed(run.output);
  }
  return absl::OkStatus();
}

absl::StatusOr<std::string> GitOperations::GitStdout(
    std::string_view directory, std::vector<std::string> args) const {
  std::string name = args.front();
  ASSIGN_OR_RETURN(ProgramRun run,
                   Git(directory, std::move(args), Capture::kStdout));
  if (!ExitedZero(run)) {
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
// print another path. A lane that is absent or has no .git returns false; git
// failing to start, killed or erroring is an error.
absl::StatusOr<bool> GitOperations::LaneIsClone(int lane) {
  std::string path = LanePath(absl::StrCat(lane));
  absl::StatusOr<struct stat> dir_st =
      backing::Fstatat(DirFd::Cwd(), path, AT_SYMLINK_NOFOLLOW);
  if (!dir_st.ok()) {
    if (StatusToErrno(dir_st.status()) == ENOENT) return false;
    return dir_st.status();
  }
  absl::StatusOr<struct stat> git_st = backing::Fstatat(
      DirFd::Cwd(), absl::StrCat(path, "/.git"), AT_SYMLINK_NOFOLLOW);
  if (!git_st.ok()) {
    if (StatusToErrno(git_st.status()) == ENOENT) return false;
    return git_st.status();
  }
  ASSIGN_OR_RETURN(std::string git_dir,
                   GitStdout(path, {"rev-parse", "--git-dir"}));
  return Trimmed(git_dir) == ".git";
}

absl::StatusOr<bool> GitOperations::LaneHasBranch(int lane,
                                                  std::string_view branch) {
  std::string path = LanePath(absl::StrCat(lane));
  absl::StatusOr<struct stat> dir_st =
      backing::Fstatat(DirFd::Cwd(), path, AT_SYMLINK_NOFOLLOW);
  if (!dir_st.ok()) {
    if (StatusToErrno(dir_st.status()) == ENOENT) return false;
    return dir_st.status();
  }
  ASSIGN_OR_RETURN(std::string sha,
                   RefCommit(path, absl::StrCat("refs/heads/", branch)));
  return !sha.empty();
}

absl::StatusOr<bool> GitOperations::MainHasBranch(std::string_view branch) {
  ASSIGN_OR_RETURN(std::string sha,
                   RefCommit(paths_.main, absl::StrCat("refs/heads/", branch)));
  return !sha.empty();
}

// git-merge-base(1), --is-ancestor: exits 0 if the first commit is an
// ancestor of the second, 1 if not; any other exit is an error.
absl::StatusOr<bool> GitOperations::IsFastForward(const SpoolRequest &request) {
  ASSIGN_OR_RETURN(std::string main_tip,
                   Commit(paths_.main, "refs/heads/main"));
  std::string lane = LanePath(request.lane());
  constexpr int kMissingObject = 1;
  ASSIGN_OR_RETURN(
      std::optional<std::string> tip_exists,
      GitAnswer(lane, {"cat-file", "-e", main_tip}, kMissingObject));
  if (!tip_exists.has_value()) return false;

  // The lane's branch is not asked for first: git cannot name an absent one,
  // so merge-base exits with its error status, not 1.
  constexpr int kNotAncestor = 1;
  ASSIGN_OR_RETURN(std::optional<std::string> is_ancestor,
                   GitAnswer(lane,
                             {"merge-base", "--is-ancestor", main_tip,
                              absl::StrCat("refs/heads/", request.branch())},
                             kNotAncestor));
  return is_ancestor.has_value();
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

Outcome GitOperations::MergeLane(const SpoolRequest &request,
                                 bool check) const {
  std::vector<std::string> argv = paths_.merge_lane;
  if (check) argv.emplace_back("--check");
  for (std::string_view arg :
       {std::string_view("--lane"), std::string_view(request.lane()),
        std::string_view("--branch"), std::string_view(request.branch())}) {
    argv.emplace_back(arg);
  }
  std::vector<std::pair<std::string, std::string>> environment = environment_;
  environment.emplace_back("DCFS_MAIN_REPO", paths_.runner);
  // The runner has one thread, as an environment for the child requires
  // (dcfs/subprocess.h).
  absl::StatusOr<ProgramRun> run =
      RunProgram(argv.front(), argv, Capture::kOutput,
                 {.directory = paths_.runner,
                  .environment = environment,
                  .replace_environment = true});
  if (!run.ok()) {
    return {.ok = false,
            .tail = absl::StrCat("running merge_lane: ", run.status())};
  }
  return {.ok = ExitedZero(*run), .tail = std::move(run->output)};
}

absl::StatusOr<Outcome> GitOperations::MergeLaneCheck(
    const SpoolRequest &request) {
  // The runner removes nothing it did not make, a stale lock included: the
  // operator clears what the reset reports.
  RETURN_IF_ERROR(ResetRunnerCheckout())
      << "the runner's checkout cannot be reset to main's tip, and the "
         "operator must clear it";
  return MergeLane(request, /*check=*/true);
}

Outcome GitOperations::MergeLaneMerge(const SpoolRequest &request) {
  Outcome merged = MergeLane(request, /*check=*/false);
  if (!merged.ok) return merged;
  absl::StatusOr<std::string> commit = Commit(paths_.runner, "refs/heads/main");
  if (!commit.ok()) {
    return {.ok = false,
            .tail = absl::StrCat(
                merged.tail, "reading the merged commit: ", commit.status())};
  }
  merged.commit = *std::move(commit);
  return merged;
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
  ASSIGN_OR_RETURN(bool published, MainHasObjects(request, commit));
  if (!published) {
    return FailedPreconditionErrorBuilder()
           << "the runner's checkout did not give main the objects of "
           << commit;
  }
  return absl::OkStatus();
}

// The read-only checks of section 8a, "Publish into main", then the
// fast-forward. A retry after the ref moved exits 0: "If all named commits
// are already ancestors of HEAD, git merge will exit early with the message
// 'Already up to date.'" (git-merge(1)).
absl::Status GitOperations::FastForwardMain(const SpoolRequest & /*request*/,
                                            std::string_view commit) {
  // git-symbolic-ref(1), -q: a detached HEAD makes it "exit with non-zero
  // status silently": 1, as TheFastForwardRefusesAMainOffItsBranch measures.
  // Any other failure is an error, not an answer.
  constexpr int kDetached = 1;
  ASSIGN_OR_RETURN(
      std::optional<std::string> head,
      GitAnswer(paths_.main, {"symbolic-ref", "-q", "HEAD"}, kDetached));
  if (!head.has_value() || Trimmed(*head) != "refs/heads/main") {
    return FailedPreconditionErrorBuilder() << "main is not on refs/heads/main";
  }
  ASSIGN_OR_RETURN(std::string changed,
                   GitStdout(paths_.main, {"status", "--porcelain",
                                           "--untracked-files=no"}));
  if (!changed.empty()) {
    return FailedPreconditionErrorBuilder()
           << "main has an uncommitted change: " << Trimmed(changed);
  }
  // No file of main's, untracked or ignored, may be at a path the commits add
  // or above it (section 8a, "Publish into main"): the check names the path
  // before git touches the tree. A tracked file or directory there does not
  // count: the status check passed, so it is as HEAD has it, and the commits
  // replace it. git-ls-files(1) lists the untracked files, ignored ones too
  // with no exclude option, "just its name (with a trailing slash)" for a
  // directory of them (--directory). Such a directory above an added path
  // does not count: the file that would be in the way is inside it, where
  // git's merge finds it.
  ASSIGN_OR_RETURN(std::string added,
                   GitStdout(paths_.main, {"diff", "--name-only",
                                           "--no-renames", "--diff-filter=A",
                                           "-z", "HEAD", std::string(commit)}));
  ASSIGN_OR_RETURN(
      std::string others,
      GitStdout(paths_.main, {"ls-files", "-z", "--others", "--directory"}));
  for (std::string_view path : absl::StrSplit(added, '\0', absl::SkipEmpty())) {
    for (std::string_view other :
         absl::StrSplit(others, '\0', absl::SkipEmpty())) {
      // A directory of main's that is no tracked path's, listed with its
      // trailing slash, is above an added path without being in its way: git
      // writes the path into it, and refuses by itself if a file is there.
      bool directory = absl::ConsumeSuffix(&other, "/");
      bool above = absl::StartsWith(path, absl::StrCat(other, "/"));
      if (other == path || (above && !directory) ||
          absl::StartsWith(other, absl::StrCat(path, "/"))) {
        return FailedPreconditionErrorBuilder()
               << "main has an untracked or ignored file in the way of " << path
               << ", which the commits add";
      }
    }
  }
  // --no-overwrite-ignore: an ignored file that comes in the way after the
  // check stops the merge, which would otherwise "Silently overwrite ignored
  // files from the merge result" (git-merge(1)).
  return GitSucceeds(paths_.main,
                     {"merge", "-q", "--ff-only", "--no-overwrite-ignore",
                      std::string(commit)});
}

absl::StatusOr<std::string> GitOperations::KeepFetch(
    const SpoolRequest &request) {
  std::string lane = LanePath(request.lane());
  std::string ref = absl::StrCat("refs/heads/", request.branch());
  ASSIGN_OR_RETURN(std::string tip, Commit(lane, ref));
  RETURN_IF_ERROR(GitSucceeds(
      paths_.main, {"fetch", "-q", "--no-write-fetch-head", lane, ref}));
  // The branch moved between the read and the fetch: the fetch brought
  // another commit's objects, and a keep ref at `tip` would name objects main
  // may not have. A race with the lane's own git, refused here.
  ASSIGN_OR_RETURN(bool fetched, MainHasObjects(request, tip));
  if (!fetched) {
    return FailedPreconditionErrorBuilder()
           << "lane-" << request.lane() << "'s branch moved in the fetch";
  }
  return tip;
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

absl::StatusOr<std::optional<std::string>> GitOperations::GitAnswer(
    std::string_view directory, std::vector<std::string> args, int no) const {
  std::string name = args.front();
  ASSIGN_OR_RETURN(ProgramRun run,
                   Git(directory, std::move(args), Capture::kStdout));
  if (ExitedZero(run)) return std::move(run.output);
  // W_EXITCODE (<sys/wait.h>) is the wait status of a program that exited
  // with `no`; a signal, or any other status, is not git's answer.
  if (run.wait_status == W_EXITCODE(no, 0)) return std::nullopt;
  return FailedPreconditionErrorBuilder()
         << "git " << name << " could not tell in " << directory
         << " (wait status " << run.wait_status << ")";
}

absl::StatusOr<std::string> GitOperations::RefCommit(
    std::string_view directory, std::string_view ref) const {
  // rev-parse --verify --quiet answers a name that is not valid by exiting
  // "with non-zero status silently" (git-rev-parse(1)): 1, as a main without
  // the ref measures (AMainWithoutItsBranchRefusesEverything).
  constexpr int kNotAName = 1;
  ASSIGN_OR_RETURN(std::optional<std::string> sha,
                   GitAnswer(directory,
                             {"rev-parse", "--verify", "--quiet",
                              absl::StrCat(ref, "^{commit}")},
                             kNotAName));
  return sha.has_value() ? Trimmed(*sha) : "";
}

// Every object the commit reaches is in main: a fetch that stopped part way
// may have left some of them out. rev-list --objects --missing=print prints
// reachable objects, prefixing any missing object with '?' (git-rev-list(1)),
// and exits 0 on a clean traversal: any non-zero exit (such as 128 on
// repository corruption or bad revisions) is an error, so the runner fail-stops
// rather than treating corruption as missing objects (R9). cat-file -e checks
// the commit object itself first, which exits 1 (kMissingObject) when missing.
absl::StatusOr<bool> GitOperations::MainHasObjects(
    const SpoolRequest & /*request*/, std::string_view commit) {
  constexpr int kMissingObject = 1;
  ASSIGN_OR_RETURN(
      std::optional<std::string> commit_exists,
      GitAnswer(paths_.main, {"cat-file", "-e", std::string(commit)},
                kMissingObject));
  if (!commit_exists.has_value()) return false;

  ASSIGN_OR_RETURN(
      std::string listed,
      GitStdout(paths_.main, {"rev-list", "--objects", "--no-object-names",
                              "--missing=print", std::string(commit), "--not",
                              "refs/heads/main"}));
  // Only the object IDs are read: --no-object-names "does not print the names
  // of the object IDs that are found" (git-rev-list(1)), so no tracked path
  // name reaches the output, whatever characters it holds. The first line is
  // the commit, which cat-file found, so a missing object is never at the
  // start of the output.
  return !absl::StrContains(listed, "\n?");
}

absl::StatusOr<bool> GitOperations::MainAtCommit(
    const SpoolRequest & /*request*/, std::string_view commit) {
  ASSIGN_OR_RETURN(std::string tip, RefCommit(paths_.main, "refs/heads/main"));
  return tip == commit;
}

absl::StatusOr<bool> GitOperations::MainHasKeepRef(const SpoolRequest &request,
                                                   std::string_view commit) {
  ASSIGN_OR_RETURN(
      std::string keep,
      RefCommit(paths_.main, absl::StrCat("refs/heads/keep-", request.name())));
  return keep == commit;
}

}  // namespace dcfs::spool
