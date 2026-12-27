// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
// The programs the self-check of the presubmit puts in place of its tools
// (tools/presubmit_test.cc), by the name it is run as:

//   weakens_tool, gated_files_tool, grows_tool, commit_subjects: log their
//     name to $FIXTURE_LOG, then run
//     $FIXTURE_DIR/NAME, unless
//     $FIXTURE_CRASH names it (exit 5, no verdict) or $FIXTURE_HANG does (it
//     writes its pid to the fifo $FIXTURE_FIFO and never ends);
//   check (the diff-coverage check): logs its arguments to $TREE_LOG.diffcov
//     and exits $DIFF_COVERAGE_EXIT, after a line of a refusal's message;
//   presubmit: the presubmit of BASE the started presubmit hands over to: it
//   logs its
//     arguments and $PRESUBMIT_JUDGE to $FIXTURE_LOG and refuses (exit 1),
//     unless the BASE of its range is $FIXTURE_PASS;
//   term PRESUBMIT ARGS...: runs the presubmit, sends it SIGTERM
//   ($FIXTURE_SIGNAL: INT
//     or HUP) once the hanging tool has written its pid, and prints how the
//     presubmit ended and whether the tool is still there;
//   presubmit_run PRESUBMIT ARGS...: runs the presubmit and prints how it
//   ended; busctl: appends `ppid=PID ARGUMENTS` to $FIXTURE_BUSCTL_LOG (and the
//   bus
//     it was told of to $FIXTURE_BUSCTL_LOG.env); on its first call it hangs
//     like a tool if $FIXTURE_HANG is busctl, and kills the process whose pid
//     is in the file $FIXTURE_BUSCTL_KILL; says $FIXTURE_BUSCTL_FAIL on
//     standard error and exits 1 if that is set.
// `term` and `presubmit_run` first start the "servers" $FIXTURE_SERVERS
// names, `DIR|FILE` each, separated by `;`: a process (presubmit_serve)
// that waits in DIR, its pid written to FILE; they are killed when the
// presubmit has ended.

#include <fcntl.h>
// WEXITSTATUS and WIFSIGNALED: misc-include-cleaner attributes the POSIX
// macros to this C header (docs/style.md, "A POSIX macro").
// NOLINTNEXTLINE(modernize-deprecated-headers): the macros are defined here.
#include <stdlib.h>
#include <sys/poll.h>

#include <span>
// SIGTERM, SIGINT, SIGHUP and SIGKILL: misc-include-cleaner attributes them to
// this C header.
// NOLINTNEXTLINE(modernize-deprecated-headers): the names are defined here.
#include <signal.h>

#include <algorithm>
#include <cstddef>
#include <string>
#include <string_view>
#include <vector>

#include "absl/algorithm/container.h"
#include "absl/container/flat_hash_map.h"
#include "absl/status/status.h"
#include "absl/status/status_macros.h"
#include "absl/status/statusor.h"
#include "absl/strings/ascii.h"
#include "absl/strings/numbers.h"
#include "absl/strings/str_cat.h"
#include "absl/strings/str_format.h"
#include "absl/strings/str_join.h"
#include "absl/strings/str_split.h"
#include "absl/strings/strip.h"
#include "bedrock/backing_syscalls.h"
#include "bedrock/environment.h"
#include "bedrock/fd.h"
#include "bedrock/span_of.h"
#include "bedrock/subprocess.h"
#include "bedrock/syscalls.h"
#include "bedrock/syscalls_process.h"
#include "bedrock/testonly/files.h"

namespace {

// The exit codes of the stand-in tools: a tool that gives no verdict, and a
// program that could not be run (127, as a shell reports it, and 128+N for
// a death by signal N: bash(1), "Exit Status").
constexpr int kNoVerdict = 5;
// The mode of the pid files of the servers: rw-r--r--.
constexpr mode_t kFileMode = 0644;
constexpr int kNotExecuted = 127;
constexpr int kSignalStatusBase = 128;
// Where `term` finds the presubmit in its arguments.
constexpr size_t kPresubmitArgument = 2;

namespace syscalls = dcfs::syscalls;
using Environment = absl::flat_hash_map<std::string, std::string>;

std::string Get(const Environment &environment, const std::string &name,
                const std::string &fallback = "") {
  auto found = environment.find(name);
  return found == environment.end() ? fallback : found->second;
}

absl::Status Append(const std::string &path, std::string_view text) {
  ASSIGN_OR_RETURN(dcfs::FileDescriptor fd,
                   syscalls::open(path, O_WRONLY | O_CREAT | O_APPEND, 0644));
  return dcfs::BackingWrite(fd, text.data(), text.size()).status();
}

int Tool(std::string_view name, const Environment &environment,
         const std::vector<std::string> &argv) {
  std::string log = Get(environment, "FIXTURE_LOG");
  if (!log.empty()) {
    Append(log, absl::StrCat(name, "\n")).IgnoreError();
  }
  if (Get(environment, "FIXTURE_CRASH") == name) return kNoVerdict;
  if (Get(environment, "FIXTURE_HANG") == name) {
    Append(Get(environment, "FIXTURE_FIFO"),
           absl::StrCat(syscalls::getpid(), "\n"))
        .IgnoreError();
    while (true) syscalls::pause().IgnoreError();
  }
  std::vector<std::string> real = argv;
  syscalls::execv(absl::StrCat(Get(environment, "FIXTURE_DIR"), "/", name),
                  real)
      .IgnoreError();
  return kNotExecuted;
}

// The diff-coverage check: logs its arguments to $TREE_LOG.diffcov and the
// variable of its target's own to $TREE_LOG.diffenv, and exits
// $DIFF_COVERAGE_EXIT after a line of the message of a refusal, which names
// $DIFF_COVERAGE_OPEN, or a file of tools/ without it.
int DiffCoverageCheck(const Environment &environment,
                      const std::vector<std::string> &argv) {
  Append(Get(environment, "TREE_LOG") + ".diffcov",
         absl::StrCat(absl::StrJoin(argv.begin() + 1, argv.end(), " "), "\n"))
      .IgnoreError();
  Append(Get(environment, "TREE_LOG") + ".diffenv",
         Get(environment, "FAKE_TARGET_ENV"))
      .IgnoreError();
  // The report it is given, after the ones before it.
  for (const std::string &arg : argv) {
    std::string_view path = arg;
    if (!absl::ConsumePrefix(&path, "--lcov=")) continue;
    absl::StatusOr<std::string> report = dcfs::ReadFileToString(path);
    Append(Get(environment, "TREE_LOG") + ".lcov",
           absl::StrCat(report.value_or("no report\n"), "--\n"))
        .IgnoreError();
  }
  // "1,0": the exits of the first run and of the ones after it.
  std::vector<std::string> exits =
      absl::StrSplit(Get(environment, "DIFF_COVERAGE_EXIT", "0"), ',');
  absl::StatusOr<std::string> runs =
      dcfs::ReadFileToString(Get(environment, "TREE_LOG") + ".diffcov");
  size_t run = static_cast<size_t>(absl::c_count(runs.value_or(""), '\n'));
  // One digit each.
  int code =
      exits[std::min(std::max<size_t>(run, 1), exits.size()) - 1][0] - '0';
  if (code == 0) return 0;
  // The files by run, as the exits.
  std::vector<std::string> open = absl::StrSplit(
      Get(environment, "DIFF_COVERAGE_OPEN", "tools/widget.cc"), ',');
  absl::FPrintF(stdout, "%s:3: branch 0.1 was never taken\n",
                open[std::min(std::max<size_t>(run, 1), open.size()) - 1]);
  return code;
}

// Kills `pid` and returns once it has exited, so that the presubmit's next look
// finds it gone.
void KillAndWait(pid_t pid) {
  dcfs::FileDescriptor gone = syscalls::pidfd_open(pid).value();
  syscalls::kill(pid, SIGKILL).IgnoreError();
  syscalls::poll(gone, POLLIN, -1).IgnoreError();
}

// The call of the fake busctl: logs it, hangs, fails or kills a "server" as
// the environment says.
int Busctl(const Environment &environment,
           const std::vector<std::string> &argv) {
  std::string log = Get(environment, "FIXTURE_BUSCTL_LOG");
  bool first = !dcfs::ReadFileToString(log).ok();
  Append(log,
         absl::StrCat("ppid=", syscalls::getppid(), " ",
                      absl::StrJoin(argv.begin() + 1, argv.end(), " "), "\n"))
      .IgnoreError();
  Append(log + ".env",
         absl::StrCat("xdg=", Get(environment, "XDG_RUNTIME_DIR"), " bus=",
                      Get(environment, "DBUS_SESSION_BUS_ADDRESS"), "\n"))
      .IgnoreError();
  // A first call that never answers: the presubmit ends it with the signal.
  bool hang = first && Get(environment, "FIXTURE_HANG") == "busctl";
  if (hang) return Tool("busctl", environment, argv);
  std::string failure = Get(environment, "FIXTURE_BUSCTL_FAIL");
  if (!failure.empty()) {
    absl::FPrintF(stderr, "%s\n", failure);
    return 1;
  }
  int pid = 0;
  static_cast<void>(absl::SimpleAtoi(
      absl::StripAsciiWhitespace(
          dcfs::ReadFileToString(Get(environment, "FIXTURE_BUSCTL_KILL"))
              .value_or("")),
      &pid));
  if (first && pid > 0) KillAndWait(pid);
  return 0;
}

// Starts the servers $FIXTURE_SERVERS names and returns their pids.
std::vector<pid_t> StartServers(const Environment &environment) {
  std::vector<pid_t> pids;
  std::string self = syscalls::readlink("/proc/self/exe").value();
  std::vector<std::string> serve = {"presubmit_serve"};
  std::vector<std::string> envp;
  for (const auto &[name, value] : environment) {
    envp.push_back(absl::StrCat(name, "=", value));
  }
  for (std::string_view entry : absl::StrSplit(
           Get(environment, "FIXTURE_SERVERS"), ';', absl::SkipEmpty())) {
    std::vector<std::string> parts = absl::StrSplit(entry, '|');
    std::vector<syscalls::SpawnAction> actions = {
        syscalls::SpawnAction::Chdir(parts[0])};
    pid_t pid = syscalls::posix_spawn(self, actions, serve, envp).value();
    pids.push_back(pid);
    dcfs::FileDescriptor file =
        syscalls::open(parts[1], O_WRONLY | O_CREAT | O_TRUNC, kFileMode)
            .value();
    std::string text = absl::StrCat(pid, "\n");
    dcfs::BackingWrite(file, text.data(), text.size()).IgnoreError();
  }
  return pids;
}

void EndServers(const std::vector<pid_t> &pids) {
  for (pid_t pid : pids) {
    syscalls::kill(pid, SIGKILL).IgnoreError();
    int status = 0;
    syscalls::waitpid(pid, &status, 0).IgnoreError();
  }
}

int Handover(const Environment &environment,
             const std::vector<std::string> &argv) {
  std::string log = Get(environment, "FIXTURE_LOG");
  Append(log, absl::StrCat(
                  "presubmit judge=", Get(environment, "PRESUBMIT_JUDGE"), " ",
                  absl::StrJoin(argv.begin() + 1, argv.end(), " "), "\n"))
      .IgnoreError();
  // The arguments end with BASE and TIP.
  if (argv.size() > 2 &&
      argv[argv.size() - 2] == Get(environment, "FIXTURE_PASS")) {
    return 0;
  }
  absl::FPrintF(stderr, "presubmit: REFUSED: judged by the presubmit of %s\n",
                Get(environment, "PRESUBMIT_JUDGE"));
  return 1;
}

// Runs the presubmit (argv[2] and the arguments after it), sends it SIGTERM
// once the hanging tool has written its pid, and says how the presubmit ended
// and whether the tool is still there.
absl::Status Term(const Environment &environment,
                  const std::vector<std::string> &argv) {
  std::string fifo = Get(environment, "FIXTURE_FIFO");
  std::vector<pid_t> servers = StartServers(environment);
  ASSIGN_OR_RETURN(pid_t presubmit, syscalls::fork());
  if (presubmit == 0) {
    std::vector<std::string> args(argv.begin() + kPresubmitArgument,
                                  argv.end());
    syscalls::execv(argv[kPresubmitArgument], args).IgnoreError();
    syscalls::_exit(kNotExecuted);
  }
  ASSIGN_OR_RETURN(dcfs::FileDescriptor in, syscalls::open(fifo, O_RDONLY));
  ASSIGN_OR_RETURN(std::string text, dcfs::ReadAll(in));
  int tool = 0;
  if (!absl::SimpleAtoi(absl::StripAsciiWhitespace(text), &tool)) {
    return absl::InternalError(absl::StrCat("no pid in ", text));
  }
  int number = SIGTERM;
  std::string named = Get(environment, "FIXTURE_SIGNAL");
  if (named == "INT") number = SIGINT;
  if (named == "HUP") number = SIGHUP;
  syscalls::kill(presubmit, number).IgnoreError();
  int status = 0;
  RETURN_IF_ERROR(syscalls::waitpid(presubmit, &status, 0).status());
  bool alive = syscalls::kill(tool, 0).ok();
  if (alive) RETURN_IF_ERROR(syscalls::kill(tool, SIGKILL));
  EndServers(servers);
  absl::FPrintF(stdout, "presubmit_exit=%d tool_alive=%d\n",
                WIFSIGNALED(status) ? kSignalStatusBase + WTERMSIG(status)
                                    : WEXITSTATUS(status),
                alive ? 1 : 0);
  return absl::OkStatus();
}

// Runs the presubmit (argv[1] and the arguments after it) and says how it
// ended.
int RunPresubmit(const Environment &environment,
                 const std::vector<std::string> &argv) {
  std::vector<pid_t> servers = StartServers(environment);
  std::vector<std::string> args(argv.begin() + 1, argv.end());
  std::vector<std::string> envp;
  for (const auto &[name, value] : environment) {
    envp.push_back(absl::StrCat(name, "=", value));
  }
  pid_t presubmit = syscalls::posix_spawn(args[0], {}, args, envp).value();
  int status = 0;
  syscalls::waitpid(presubmit, &status, 0).IgnoreError();
  EndServers(servers);
  absl::FPrintF(stdout, "presubmit_exit=%d presubmit_signal=%d\n",
                WEXITSTATUS(status), WTERMSIG(status));
  return 0;
}

}  // namespace

// NOLINTNEXTLINE(bugprone-exception-escape): only std::bad_alloc can escape.
int main(int argc, char **argv) {
  absl::StatusOr<Environment> environment = dcfs::ReadEnvironment();
  if (!environment.ok()) {
    absl::FPrintF(stderr, "%s\n", environment.status().ToString());
    return kNoVerdict;
  }
  // The one place argv gets a length (bedrock/span_of.h).
  std::span<char *> argv_span = dcfs::SpanOf(argv, static_cast<size_t>(argc));
  std::vector<std::string> args(argv_span.begin(), argv_span.end());
  std::string_view full = args.front();
  std::string_view name = full.substr(full.rfind('/') + 1);
  if (name == "check") return DiffCoverageCheck(*environment, args);
  if (name == "presubmit") return Handover(*environment, args);
  if (name == "busctl") return Busctl(*environment, args);
  if (name == "presubmit_run") return RunPresubmit(*environment, args);
  // A server: waits where it was started, for the wrapper to kill it.
  // NOLINTBEGIN(google-readability-braces-around-statements): the closing
  // brace of a loop that never ends is a line no profile can count.
  if (name == "presubmit_serve")
    while (true) syscalls::pause().IgnoreError();
  // NOLINTEND(google-readability-braces-around-statements)
  if (name == "presubmit_fixture") {
    if (args.size() <= kPresubmitArgument || args[1] != "term") {
      return kNoVerdict;
    }
    absl::Status ended = Term(*environment, args);
    if (!ended.ok()) {
      absl::FPrintF(stderr, "term: %s\n", ended.ToString());
    }
    return ended.ok() ? 0 : kNoVerdict;
  }
  return Tool(name, *environment, args);
}
