// SPDX-License-Identifier: MIT
#include "tools/agents/foreman_history.h"

#include <fcntl.h>
#include <linux/limits.h>
#include <sys/types.h>

#include <array>
#include <cstddef>
#include <cstdint>
#include <optional>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

#include "absl/algorithm/container.h"
#include "absl/base/nullability.h"
#include "absl/status/status.h"
#include "absl/status/status_macros.h"
#include "absl/status/statusor.h"
#include "absl/strings/ascii.h"
#include "absl/strings/match.h"
#include "absl/strings/numbers.h"
#include "absl/strings/str_cat.h"
#include "absl/strings/str_join.h"
#include "absl/strings/str_split.h"
#include "dcfs/backing_syscalls.h"
#include "dcfs/fd.h"
#include "dcfs/status.h"
#include "dcfs/subprocess.h"
#include "dcfs/syscalls.h"
#include "tools/test_first.h"

namespace dcfs::foreman {
namespace {

// The history checks of a step branch (foreman.py SUBJECTS_SCRIPT,
// TEST_FIRST_TARGET and PLAN_DIR). A slice whose commits touch only
// docs/plan/ is a plan revision: it changes no code, so it has no test to run
// first, and test_first_tool would reject its first commit as "not a test
// file" (tools/test_first.cc, AddChange).
constexpr std::string_view kSubjectsScript = ".github/ci/commit_subjects.sh";
constexpr std::string_view kTestFirstTarget = "//tools:test_first_tool";
// Every Bazel the checks and the release run goes through the gate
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

// The size of the buffer a directory is listed with: 64 KiB, as ReadDirNames
// in dcfs/backing.cc (kDirentBufferBytes) reads a directory, so a typical one
// takes one or two getdents64(2) calls; the listing reads to the end, so any
// size lists the same names.
constexpr size_t kDirentBytes = size_t{64} * 1024;

// The fields of /proc/PID/stat after the command name start with the state
// (field 3, proc_pid_stat(5)), so the parent's pid, field 4, is the second.
constexpr size_t kParentAfterComm = 1;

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

// Checks out main's tip beside the lane and returns its path (foreman.py
// prepare_gate_checkout). The checkout is a detached worktree of the lane's
// own repository (https://git-scm.com/docs/git-worktree) at `<lane>.gate`,
// moved to main's current tip on every call; Bazel's disk cache is shared by
// every checkout, so the gate's builds are mostly cache hits. The tip is read
// from main's repository and fetched without writing the lane's FETCH_HEAD,
// which the lane's own work uses
// (https://git-scm.com/docs/git-fetch#Documentation/git-fetch.txt---no-write-fetch-head).
absl::StatusOr<std::string> PrepareGate(CommandRunner &runner,
                                        const HistoryOptions &options,
                                        bool &gate_placed) {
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
  absl::StatusOr<struct stat> present =
      backing::Fstatat(DirFd::Cwd(), gate + "/.git");
  if (!present.ok() && !absl::IsNotFound(present.status())) {
    return present.status();
  }
  // Past the prune and the stat, the checkout is created or moved next: from
  // here it is this run's, whatever the result.
  gate_placed = true;
  CommandResult placed;
  if (present.ok()) {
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

// The names under `proc_root` that are process ids.
absl::StatusOr<std::vector<std::string>> ProcessIds(
    std::string_view proc_root) {
  ASSIGN_OR_RETURN(FileDescriptor dir, backing::Openat(DirFd::Cwd(), proc_root,
                                                       O_RDONLY | O_DIRECTORY));
  std::vector<std::string> ids;
  // uint64_t elements keep the buffer 8-byte aligned, which the kernel's
  // linux_dirent64 records (and so the cast below) rely on, as in backing.cc.
  std::array<uint64_t, kDirentBytes / sizeof(uint64_t)> buf{};
  while (true) {
    ASSIGN_OR_RETURN(ssize_t n,
                     backing::Getdents64(dir, buf.data(), sizeof(buf)));
    if (n == 0) break;
    for (ssize_t pos = 0; pos < n;) {
      const auto *entry = reinterpret_cast<const syscalls::linux_dirent64 *>(
          reinterpret_cast<const char *>(buf.data()) + pos);
      pos += entry->d_reclen;
      std::string_view name(entry->d_name);
      if (absl::c_all_of(name, absl::ascii_isdigit)) ids.emplace_back(name);
    }
  }
  return ids;
}

// The target of the symbolic link `path` (readlinkat(2) through the door, as
// the other calls on /proc): a buffer of PATH_MAX, which procfs never fills,
// as it returns at most PATH_MAX-1 bytes (do_proc_readlink, fs/proc/base.c:
// 1824-1828; dcfs/backing.cc, ReadLinkAt), so a result is never truncated.
absl::StatusOr<std::string> ReadLink(const std::string &path) {
  std::array<char, PATH_MAX> buf{};
  ASSIGN_OR_RETURN(size_t length, backing::Readlinkat(DirFd::Cwd(), path,
                                                      buf.data(), buf.size()));
  return std::string(buf.data(), length);
}

struct ProcessFacts {
  std::string cwd;
  pid_t parent = 0;
  std::string argv0;
};

// What GateUsers needs of the process `id`, nothing when it is gone or not
// this user's to inspect.
std::optional<ProcessFacts> Inspect(std::string_view proc_root,
                                    const std::string &id) {
  std::string dir = absl::StrCat(proc_root, "/", id);
  absl::StatusOr<std::string> cwd = ReadLink(dir + "/cwd");
  absl::StatusOr<FileDescriptor> stat_file =
      backing::Openat(DirFd::Cwd(), dir + "/stat", O_RDONLY);
  absl::StatusOr<FileDescriptor> cmdline_file =
      backing::Openat(DirFd::Cwd(), dir + "/cmdline", O_RDONLY);
  if (!cwd.ok() || !stat_file.ok() || !cmdline_file.ok()) return std::nullopt;
  absl::StatusOr<std::string> stat = ReadAll(*stat_file);
  absl::StatusOr<std::string> cmdline = ReadAll(*cmdline_file);
  if (!stat.ok() || !cmdline.ok()) return std::nullopt;
  // The command name may hold spaces and parentheses, so the fields count from
  // the last ')' (proc_pid_stat(5) says the same of comm).
  size_t close = stat->rfind(')');
  if (close == std::string::npos) return std::nullopt;
  std::vector<std::string_view> fields = absl::StrSplit(
      std::string_view(*stat).substr(close + 1), ' ', absl::SkipEmpty());
  pid_t parent = 0;
  if (kParentAfterComm >= fields.size() ||
      !absl::SimpleAtoi(fields[kParentAfterComm], &parent)) {
    return std::nullopt;
  }
  // proc_pid_cmdline(5): the arguments are NUL-terminated.
  std::string argv0 = cmdline->substr(0, cmdline->find('\0'));
  return ProcessFacts{
      .cwd = *std::move(cwd), .parent = parent, .argv0 = std::move(argv0)};
}

// Why `command` did not succeed, "" when it did: its exit code and the last
// line of its output.
std::string Failure(std::string_view command,
                    const absl::StatusOr<CommandResult> &result) {
  if (!result.ok()) return absl::StrCat(command, ": ", result.status());
  if (result->exit_code == 0) return "";
  std::string_view output = absl::StripAsciiWhitespace(result->output);
  output.remove_prefix(output.rfind('\n') + 1);
  return absl::StrCat(command, " failed (exit ", result->exit_code,
                      "): ", output);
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
    test_first::CommandRunner &runner, const HistoryOptions &options,
    bool *absl_nullable gate_placed) {
  bool unused = false;
  bool &placed = gate_placed != nullptr ? *gate_placed : unused;
  placed = false;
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
  ASSIGN_OR_RETURN(std::string gate, PrepareGate(runner, options, placed));
  ASSIGN_OR_RETURN(
      HistoryCheck subjects,
      RunCheck(runner, "commit subjects", options.lane,
               {options.bash, absl::StrCat(gate, "/", kSubjectsScript),
                absl::StrCat(options.base, "..HEAD")}));
  outcome.checks.push_back(std::move(subjects));
  if (plan_only) {
    outcome.checks.push_back(
        {.name = "test first", .output = "not applicable, plan-only slice"});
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
  return outcome;
}

std::string GatePath(std::string_view lane) {
  return absl::StrCat(lane, ".gate");
}

absl::StatusOr<std::vector<pid_t>> GateUsers(std::string_view gate,
                                             std::string_view proc_root,
                                             pid_t self) {
  ASSIGN_OR_RETURN(std::string real, syscalls::realpath(gate));
  std::string below = absl::StrCat(real, "/");
  std::string server =
      absl::StrCat("bazel(", real.substr(real.rfind('/') + 1), ")");
  ASSIGN_OR_RETURN(std::vector<std::string> ids, ProcessIds(proc_root));
  std::vector<pid_t> users;
  for (const std::string &id : ids) {
    std::optional<ProcessFacts> process = Inspect(proc_root, id);
    if (!process.has_value()) continue;
    if (process->cwd != real && !process->cwd.starts_with(below)) continue;
    pid_t pid = 0;
    if (!absl::SimpleAtoi(id, &pid) || pid == self || process->parent == self ||
        process->argv0.starts_with(server)) {
      continue;
    }
    users.push_back(pid);
  }
  // A directory lists in no order; the note names the lowest pid.
  absl::c_sort(users);
  return users;
}

std::string ReleaseGate(CommandRunner &runner, const HistoryOptions &options) {
  std::string gate = GatePath(options.lane);
  if (backing::Fstatat(DirFd::Cwd(), gate).ok()) {
    absl::StatusOr<std::vector<pid_t>> users =
        GateUsers(gate, options.proc_root, syscalls::getpid());
    if (!users.ok()) return users.status().ToString();
    if (!users->empty()) {
      return absl::StrCat("pid ", users->front(), " works in it");
    }
    for (const std::vector<std::string> &bazel_args :
         {std::vector<std::string>{"shutdown"},
          std::vector<std::string>{"clean", "--expunge"}}) {
      std::vector<std::string> argv = GatedBazel(options);
      argv.insert(argv.end(), bazel_args.begin(), bazel_args.end());
      std::string failure = Failure(absl::StrJoin(argv, " "),
                                    runner.Run(InDirectory(gate, argv)));
      if (!failure.empty()) return failure;
    }
    std::string failure = Failure(
        "git worktree remove --force",
        Git(runner, options.lane, {"worktree", "remove", "--force", gate}));
    if (!failure.empty()) return failure;
  }
  return Failure("git worktree prune",
                 Git(runner, options.lane, {"worktree", "prune"}));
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
