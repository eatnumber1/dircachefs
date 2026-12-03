// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
#include "tools/agents/foreman_history.h"

#include <fcntl.h>
#include <sys/stat.h>
#include <sys/types.h>

#include <cstddef>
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
#include "absl/strings/str_join.h"
#include "absl/strings/str_split.h"
#include "dcfs/backing_syscalls.h"
#include "dcfs/fd.h"
#include "dcfs/status.h"
#include "dcfs/syscalls.h"
#include "tools/test_first.h"

namespace dcfs::foreman {
namespace {

// The history checks of a step branch (foreman.py SUBJECTS_SCRIPT,
// TEST_FIRST_TARGET and PLAN_DIR; kWeakensTarget has no foreman.py twin). A
// slice whose commits touch only docs/plan/ is a plan revision: it changes no
// code, so it has no test to run first, and test_first_tool would refuse each
// file of its first commit that is neither a test file nor evidence
// (tools/test_first.cc, AddChange).
constexpr std::string_view kSubjectsScript = ".github/ci/commit_subjects.sh";
constexpr std::string_view kTestFirstTarget = "//tools:test_first_tool";
constexpr std::string_view kWeakensTarget = "//tools:weakens_tool";
// Every Bazel the checks run goes through the gate
// (docs/rules/process/parallelism-and-budget.md): main's copy, which the gate
// checkout holds, so that a branch that changes the gate is not judged by it,
// as with the other checkers. `python3 -I` puts neither the script's directory
// nor the user site on sys.path; the path is relative to the directory the
// command runs in (InDirectory).
constexpr std::string_view kBazelGate = "tools/agents/bazel_gate.py";
constexpr std::string_view kPlanDir = "docs/plan/";

// What a shell says for a program it cannot find (127) or cannot execute
// (126) (POSIX sh, "Exit Status for Commands").
constexpr int kNotFound = 127;
constexpr int kNotExecutable = 126;

using test_first::CommandResult;
using test_first::CommandRunner;

absl::StatusOr<CommandResult> Git(CommandRunner &runner, std::string_view dir,
                                  std::vector<std::string> args) {
  std::vector<std::string> argv = {"git", "-C", std::string(dir)};
  argv.insert(argv.end(), args.begin(), args.end());
  return runner.Run(argv);
}

// The command that runs `options.bazel` through the gate, to be run in the gate
// checkout.
std::vector<std::string> GatedBazel(const HistoryOptions &options) {
  return {"python3", "-I", std::string(kBazelGate), options.bazel};
}

// `argv` run in `dir`: a CommandRunner has no working directory of its own,
// and the checks need one (the subjects script reads the lane's git, test
// first runs from the gate).
std::vector<std::string> InDirectory(std::string_view dir,
                                     const std::vector<std::string> &argv) {
  std::vector<std::string> wrapped = {"sh", "-c",
                                      R"sh(cd -- "$1" && shift && exec "$@")sh",
                                      "sh", std::string(dir)};
  wrapped.insert(wrapped.end(), argv.begin(), argv.end());
  return wrapped;
}

// foreman.py plan_only_slice: every file the commits touch is under
// docs/plan/. The files of a commit are what `git diff-tree` lists for it
// alone, as test_first_tool's ChangedFiles reads them: `-r` recurses, and
// `--no-renames` turns rename detection off, so a rename is a delete and an
// add; `--root` diffs a first commit against the empty tree. A merge lists no
// files there, so a slice holding one is not plan-only however plan-like its
// other commits look: the merge can land code no commit of the slice lists. A
// slice that touches no file at all is not plan-only either. Anything git
// cannot answer keeps the check on: a missed skip fails the run as it did
// before the skip existed, a wrong one would hide a failing check.
absl::StatusOr<bool> PlanOnly(CommandRunner &runner, std::string_view lane,
                              const std::vector<std::string> &commits) {
  std::vector<std::string> args = {"rev-list", "--parents",
                                   "--no-walk=unsorted"};
  args.insert(args.end(), commits.begin(), commits.end());
  ASSIGN_OR_RETURN(CommandResult parents, Git(runner, lane, args));
  if (parents.exit_code != 0) return false;
  for (std::string_view line : absl::StrSplit(parents.output, '\n')) {
    // A third word is a second parent: a merge.
    std::vector<std::string_view> words =
        absl::StrSplit(line, ' ', absl::SkipEmpty());
    if (words.size() > 2) return false;
  }
  bool any = false;
  for (const std::string &commit : commits) {
    ASSIGN_OR_RETURN(CommandResult files,
                     Git(runner, lane,
                         {"diff-tree", "--no-commit-id", "--name-only", "-r",
                          "--no-renames", "--root", commit}));
    if (files.exit_code != 0) return false;
    for (std::string_view file : absl::StrSplit(
             files.output, absl::ByAnyChar(" \n"), absl::SkipEmpty())) {
      any = true;
      if (!file.starts_with(kPlanDir)) return false;
    }
  }
  return any;
}

// Whether `gate` is a checkout: a directory (or a link to one) with a `.git` in
// it (foreman.py prepare_gate_checkout, os.path.exists of `.git`). Nothing, a
// file, or a link to nowhere is not one, and neither is an error.
absl::StatusOr<bool> HasCheckout(const std::string &gate) {
  absl::StatusOr<struct stat> top = syscalls::stat(gate);
  if (absl::IsNotFound(top.status())) return false;
  RETURN_IF_ERROR(top.status());
  if (!S_ISDIR(top->st_mode)) return false;
  absl::StatusOr<struct stat> git = syscalls::stat(gate + "/.git");
  if (absl::IsNotFound(git.status())) return false;
  RETURN_IF_ERROR(git.status());
  return true;
}

// The entry at `path` itself, a symbolic link not followed (lstat(2)); NotFound
// if there is none.
absl::StatusOr<struct stat> StatEntry(const std::string &path) {
  return backing::Fstatat(DirFd::Cwd(), path, AT_SYMLINK_NOFOLLOW);
}

// The getdents64 buffer: a performance choice (the loop reads to the end, so
// any size gives the same result).
constexpr size_t kDirentBytes = 32768;

// The mode a directory is given before its entries are removed: the owner may
// list and change it (git leaves a checkout's directories read-only).
constexpr mode_t kRemovableDirMode = 0700;

// The names in the open directory `dir` except "." and "..".
absl::StatusOr<std::vector<std::string>> ListDirectory(
    const FileDescriptor &dir) {
  std::vector<std::string> names;
  std::vector<char> buf(kDirentBytes);
  while (true) {
    // getdents64(2) ERRORS: EBADF, EFAULT, EINVAL (a buffer this large) and
    // ENOTDIR (an open directory) cannot happen; ENOENT is a directory removed
    // while open, which only another process can do. All are returned as they
    // are.
    ASSIGN_OR_RETURN(ssize_t n,
                     backing::Getdents64(dir, buf.data(), buf.size()));
    if (n == 0) break;
    for (ssize_t pos = 0; pos < n;) {
      const auto *entry =
          reinterpret_cast<const syscalls::linux_dirent64 *>(buf.data() + pos);
      pos += entry->d_reclen;
      std::string_view name(entry->d_name);
      if (name == "." || name == "..") continue;
      names.emplace_back(name);
    }
  }
  return names;
}

// A directory being emptied by RemoveTree: its open descriptor, the names in it
// that are still to be removed, and its own name in its parent.
struct OpenDirectory {
  FileDescriptor fd;
  std::vector<std::string> names;
  std::string name;
};

// Opens the directory `name` of `parent` (the current directory when `parent`
// is null) without following a symlink, makes it writable (git leaves the
// checkout's directories read-only to everyone but the owner) and lists it.
// Nothing when it cannot be opened; a directory that cannot be listed has no
// names, so it is left as it is.
std::optional<OpenDirectory> OpenForRemoval(DirFd parent,
                                            const std::string &name) {
  absl::StatusOr<FileDescriptor> fd =
      backing::Openat(parent, name, O_RDONLY | O_DIRECTORY | O_NOFOLLOW);
  if (!fd.ok()) return std::nullopt;
  backing::Fchmod(*fd, kRemovableDirMode).IgnoreError();
  absl::StatusOr<std::vector<std::string>> names = ListDirectory(*fd);
  return OpenDirectory{
      .fd = *std::move(fd),
      .names = names.ok() ? *std::move(names) : std::vector<std::string>{},
      .name = name};
}

// Removes the tree at `path` if there is one, not following a symlink. Best
// effort: a failure here never hides the error that led to it
// (RemovePartialGate looks for the entry again). Each entry is removed by its
// name in its open parent directory, never by a path joined from the names
// above it, so the depth of the tree is bounded by the open files and not by
// PATH_MAX; the walk is a stack of open directories instead of recursion.
void RemoveTree(const std::string &path) {
  std::vector<OpenDirectory> open;
  std::optional<OpenDirectory> root = OpenForRemoval(DirFd::Cwd(), path);
  if (!root.has_value()) return;
  open.push_back(*std::move(root));
  while (!open.empty()) {
    OpenDirectory &top = open.back();
    if (top.names.empty()) {
      // Emptied, or left as it is: remove it from its parent (or, for the
      // tree itself, from where it is).
      std::string name = std::move(top.name);
      open.pop_back();
      if (open.empty()) {
        backing::Unlinkat(DirFd::Cwd(), path, AT_REMOVEDIR).IgnoreError();
      } else {
        backing::Unlinkat(open.back().fd, name, AT_REMOVEDIR).IgnoreError();
      }
      continue;
    }
    std::string name = std::move(top.names.back());
    top.names.pop_back();
    // lstat, not d_type: a filesystem may leave d_type unknown.
    absl::StatusOr<struct stat> st =
        backing::Fstatat(top.fd, name, AT_SYMLINK_NOFOLLOW);
    if (st.ok() && S_ISDIR(st->st_mode)) {
      std::optional<OpenDirectory> child = OpenForRemoval(top.fd, name);
      if (child.has_value()) open.push_back(*std::move(child));
    } else {
      backing::Unlinkat(top.fd, name, 0).IgnoreError();
    }
  }
}

// Removes what a failed `worktree add` left at `gate`, if anything: a directory
// with no checkout in it, or a file or link (foreman.py prepare_gate_checkout
// removes the same three). No Bazel ran there, so it is not the persistent
// checkout, and `worktree add` refuses a path that exists. A link is removed,
// not what it names.
absl::Status RemovePartialGate(const std::string &gate) {
  absl::StatusOr<struct stat> left = StatEntry(gate);
  if (absl::IsNotFound(left.status())) return absl::OkStatus();
  RETURN_IF_ERROR(left.status());
  if (S_ISDIR(left->st_mode)) {
    // Best effort and silent (RemoveTree), so the entry is looked for again
    // below.
    RemoveTree(gate);
  } else {
    RETURN_IF_ERROR(syscalls::unlink(gate));
  }
  absl::StatusOr<struct stat> after = StatEntry(gate);
  if (absl::IsNotFound(after.status())) return absl::OkStatus();
  RETURN_IF_ERROR(after.status());
  return InternalErrorBuilder()
         << "history check could not remove the partial gate " << gate;
}

// Checks out main's tip beside the lane and returns its path (foreman.py
// prepare_gate_checkout). The checkout is a detached worktree of the lane's
// own repository (https://git-scm.com/docs/git-worktree) at `<lane>.gate`,
// moved to main's current tip on every call; Bazel's disk cache is shared by
// every checkout, so the gate's builds are mostly cache hits. The tip is read
// from main's repository and fetched without writing the lane's FETCH_HEAD,
// which the lane's own work uses
// (https://git-scm.com/docs/git-fetch#Documentation/git-fetch.txt---no-write-fetch-head).
absl::StatusOr<std::string> PrepareGate(CommandRunner &runner,
                                        const HistoryOptions &options) {
  ASSIGN_OR_RETURN(CommandResult tip,
                   Git(runner, options.main_repo,
                       {"rev-parse", "--verify", "main^{commit}"}));
  CommandResult fetched;
  if (tip.exit_code == 0) {
    ASSIGN_OR_RETURN(fetched, Git(runner, options.lane,
                                  {"fetch", "-q", "--no-write-fetch-head",
                                   options.main_repo, "main"}));
  }
  if (tip.exit_code != 0 || fetched.exit_code != 0) {
    return InternalErrorBuilder()
           << "history check could not read main: git failed: "
           << absl::StripAsciiWhitespace(tip.exit_code != 0 ? tip.output
                                                            : fetched.output);
  }
  std::string tip_commit(absl::StripAsciiWhitespace(tip.output));
  std::string gate = GatePath(options.lane);
  // A gate directory deleted by hand leaves a registration that makes
  // `worktree add` refuse the path (git-worktree, "prune").
  RETURN_IF_ERROR(Git(runner, options.lane, {"worktree", "prune"}).status());
  ASSIGN_OR_RETURN(bool present, HasCheckout(gate));
  if (!present) RETURN_IF_ERROR(RemovePartialGate(gate));
  CommandResult placed;
  if (present) {
    ASSIGN_OR_RETURN(
        placed, Git(runner, gate,
                    {"checkout", "-q", "--force", "--detach", tip_commit}));
  } else {
    ASSIGN_OR_RETURN(
        placed, Git(runner, options.lane,
                    {"worktree", "add", "-q", "--detach", gate, tip_commit}));
  }
  if (placed.exit_code != 0) {
    return InternalErrorBuilder()
           << "history check could not check out main at " << gate << ": "
           << absl::StripAsciiWhitespace(placed.output);
  }
  return gate;
}

// Whether the gate failed to run Bazel: it prints a line that starts
// `bazel_gate: ` before any output of Bazel and exits 1, which is also the code
// of a failed check (tools/agents/bazel_gate.py, main; the same test as
// GateFailed in tools/test_first.cc). A failed check is a finding for the
// worker; a gate that could not run is not.
bool GateFailed(const HistoryCheck &check) {
  constexpr std::string_view kGatePrefix = "bazel_gate: ";
  return check.exit_code == 1 && absl::StripLeadingAsciiWhitespace(check.output)
                                     .starts_with(kGatePrefix);
}

absl::StatusOr<HistoryCheck> RunCheck(CommandRunner &runner,
                                      std::string_view name,
                                      std::string_view dir,
                                      const std::vector<std::string> &argv) {
  ASSIGN_OR_RETURN(CommandResult result, runner.Run(InDirectory(dir, argv)));
  if (result.exit_code == kNotFound || result.exit_code == kNotExecutable) {
    return InternalErrorBuilder()
           << "history check could not run " << absl::StrJoin(argv, " ") << ": "
           << absl::StripAsciiWhitespace(result.output);
  }
  return HistoryCheck{.name = std::string(name),
                      .command = absl::StrJoin(argv, " "),
                      .exit_code = result.exit_code,
                      .ok = result.exit_code == 0,
                      .output = std::move(result.output)};
}

std::string Verdict(const HistoryCheck &check) {
  if (check.command.empty()) {
    return absl::StrCat(check.name, ": ", check.output);
  }
  if (check.ok) return absl::StrCat(check.name, " ok");
  return absl::StrCat(check.name, " FAILED (exit ", check.exit_code, ")");
}

}  // namespace

absl::StatusOr<HistoryOutcome> RunHistoryChecks(
    test_first::CommandRunner &runner, const HistoryOptions &options) {
  HistoryOutcome outcome;
  ASSIGN_OR_RETURN(
      CommandResult listed,
      Git(runner, options.lane,
          {"rev-list", "--reverse", absl::StrCat(options.base, "..HEAD")}));
  if (listed.exit_code != 0) {
    return InternalErrorBuilder()
           << "history check could not run git rev-list (code "
           << listed.exit_code
           << "): " << absl::StripAsciiWhitespace(listed.output);
  }
  outcome.commits =
      absl::StrSplit(listed.output, absl::ByAnyChar(" \n"), absl::SkipEmpty());
  if (outcome.commits.empty() || options.list_only) return outcome;

  ASSIGN_OR_RETURN(bool plan_only,
                   PlanOnly(runner, options.lane, outcome.commits));
  ASSIGN_OR_RETURN(std::string gate, PrepareGate(runner, options));
  ASSIGN_OR_RETURN(
      HistoryCheck subjects,
      RunCheck(runner, "commit subjects", options.lane,
               {options.bash, absl::StrCat(gate, "/", kSubjectsScript),
                absl::StrCat(options.base, "..HEAD")}));
  outcome.checks.push_back(std::move(subjects));
  if (plan_only) {
    outcome.checks.push_back(
        {.name = "test first", .output = "not applicable, plan-only slice"});
    outcome.checks.push_back(
        {.name = "weakens", .output = "not applicable, plan-only slice"});
    return outcome;
  }
  std::vector<std::string> test_first_argv = GatedBazel(options);
  test_first_argv.insert(
      test_first_argv.end(),
      {"run", std::string(kTestFirstTarget), "--",
       absl::StrCat("--workspace=", options.lane),
       absl::StrCat("--first=", outcome.commits.front()), "--last=HEAD"});
  ASSIGN_OR_RETURN(HistoryCheck test_first,
                   RunCheck(runner, "test first", gate, test_first_argv));
  if (GateFailed(test_first)) {
    return InternalErrorBuilder()
           << "history check: the gate could not run test first: "
           << absl::StripAsciiWhitespace(test_first.output);
  }
  outcome.checks.push_back(std::move(test_first));
  std::vector<std::string> weakens_argv = GatedBazel(options);
  weakens_argv.insert(
      weakens_argv.end(),
      {"run", std::string(kWeakensTarget), "--",
       absl::StrCat("--workspace=", options.lane),
       absl::StrCat("--first=", outcome.commits.front()), "--last=HEAD"});
  ASSIGN_OR_RETURN(HistoryCheck weakens,
                   RunCheck(runner, "weakens", gate, weakens_argv));
  if (GateFailed(weakens)) {
    return InternalErrorBuilder()
           << "history check: the gate could not run weakens: "
           << absl::StripAsciiWhitespace(weakens.output);
  }
  outcome.checks.push_back(std::move(weakens));
  return outcome;
}

// The gate checkout of a lane (RunHistoryChecks makes it). A trailing slash
// on the lane's name is stripped, as os.path.abspath does in
// prepare_gate_checkout (foreman.py), so a lane and the same lane with a
// slash name one gate; a lone "/" is kept, as abspath keeps it.
std::string GatePath(std::string_view lane) {
  size_t end = lane.size();
  while (end > 1 && lane[end - 1] == '/') --end;
  return absl::StrCat(lane.substr(0, end), ".gate");
}

std::string DescribeHistory(const HistoryOutcome &outcome) {
  std::vector<std::string> verdicts;
  verdicts.reserve(outcome.checks.size());
  for (const HistoryCheck &check : outcome.checks) {
    verdicts.push_back(Verdict(check));
  }
  return absl::StrJoin(verdicts, "; ");
}

std::string HistoryReport(const HistoryOutcome &outcome) {
  std::string report;
  for (const HistoryCheck &check : outcome.checks) {
    if (check.command.empty()) {
      absl::StrAppend(&report, Verdict(check), "\n");
      continue;
    }
    absl::StrAppend(&report, "$ ", check.command, "   (exit ", check.exit_code,
                    ")\n", check.output,
                    absl::EndsWith(check.output, "\n") ? "" : "\n");
  }
  return report;
}

}  // namespace dcfs::foreman
