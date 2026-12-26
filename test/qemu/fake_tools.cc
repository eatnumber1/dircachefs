// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
// One program for the fakes of harness_waits_test, chosen by the name it is
// run as (the test links it under each name): the commands guest/init and
// strace_op call, each doing as little as the test needs. $WORK is the test's
// directory. testutil is the real one, after a line that says it was started.
#include <fcntl.h>
// SIGTERM and kill: misc-include-cleaner attributes them to this C header
// (docs/style.md, "A POSIX macro").
// NOLINTNEXTLINE(modernize-deprecated-headers): the macros are defined here.
#include <signal.h>
#include <sys/stat.h>
#include <sysexits.h>
#include <unistd.h>

#include <csignal>
#include <cstddef>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <fstream>
#include <optional>
#include <span>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

#include "absl/status/status.h"
#include "absl/strings/str_format.h"
#include "dcfs/span_of.h"
#include "dcfs/syscalls_process.h"
#include "test/qemu/null_terminated_span.h"

namespace {

// The exit status of a shell that could not run the command it was told to
// (POSIX sh, "Exit Status for Commands": 127, command not found or not
// executable), which is what a fake that cannot hand over to the real
// program reports.
constexpr int kCommandNotRunnable = 127;

// The mode of the files the fakes create: read and write for the owner,
// read for everyone else (what 0644 spells; open(2), "mode").
constexpr mode_t kCreatedFileMode = S_IRUSR | S_IWUSR | S_IRGRP | S_IROTH;

// The room for the path of the "terminated" file in a signal handler, which
// cannot allocate. The test's directory is a short path under TEST_TMPDIR;
// 512 bytes is far above its length and below PATH_MAX (4096), and snprintf
// truncates rather than overruns.
constexpr size_t kTerminatedPathCapacity = 512;

// What strace writes to the fifo once it has attached to the test's
// process; the test reads a line.
constexpr char kStartedLine[] = "started\n";

// The environment the fake was started with, searched by name. main copies
// it from its envp at once, so no function reads the process-wide environment
// (getenv is not thread safe).
class Environment {
 public:
  explicit Environment(std::vector<std::string> entries)
      : entries_(std::move(entries)) {}

  // The value of `name`, or nullopt when it is unset.
  std::optional<std::string_view> Get(std::string_view name) const {
    for (const std::string &entry : entries_) {
      std::string_view text = entry;
      if (text.starts_with(name) && text.size() > name.size() &&
          text[name.size()] == '=') {
        return text.substr(name.size() + 1);
      }
    }
    return std::nullopt;
  }

 private:
  std::vector<std::string> entries_;
};

// The value of `name` as a string, empty when it is unset.
std::string ValueOf(const Environment &environment, std::string_view name) {
  return std::string(environment.Get(name).value_or(""));
}

void Append(const Environment &environment, const std::string &file,
            const std::string &line) {
  std::string path = ValueOf(environment, "WORK") + "/" + file;
  FILE *out = fopen(path.c_str(), "a");
  if (out == nullptr) _exit(EX_SOFTWARE);
  static_cast<void>(fprintf(out, "%s\n", line.c_str()));
  static_cast<void>(fclose(out));
}

// Blocks until a line is written to the fifo (the test holds it open).
void WaitForLine(const Environment &environment, std::string_view variable) {
  std::string fifo = ValueOf(environment, variable);
  int fd = open(fifo.c_str(), O_RDWR);
  char c = 0;
  while (read(fd, &c, 1) == 1 && c != '\n') {
  }
  close(fd);
}

char g_terminated_file[kTerminatedPathCapacity];

// What a strace that is told to stop leaves behind.
[[noreturn]] void OnTerm(int) {
  close(open(g_terminated_file, O_CREAT | O_WRONLY, kCreatedFileMode));
  _exit(0);
}

// A strace that attaches when the test says so, then runs until terminated,
// or refuses as one does without the privilege.
int Strace(const Environment &environment,
           const std::vector<std::string> &args) {
  for (std::size_t i = 1; i + 1 < args.size(); ++i) {
    if (args[i] == "-o") {
      close(open(args[i + 1].c_str(), O_CREAT | O_WRONLY, kCreatedFileMode));
    }
  }
  std::string work = ValueOf(environment, "WORK");
  static_cast<void>(snprintf(g_terminated_file, sizeof(g_terminated_file),
                             "%s/terminated", work.c_str()));
  static_cast<void>(signal(SIGTERM, OnTerm));
  std::optional<std::string_view> mode = environment.Get("FAKE_MODE");
  if (mode == std::string_view("refuse")) {
    absl::FPrintF(
        stderr,
        "strace: attach: ptrace(PTRACE_SEIZE, 7): Operation not permitted\n");
    return 1;
  }
  std::string started_fifo = ValueOf(environment, "STARTED_FIFO");
  int started = open(started_fifo.c_str(), O_RDWR);
  if (write(started, kStartedLine, sizeof(kStartedLine) - 1) !=
      static_cast<ssize_t>(sizeof(kStartedLine) - 1)) {
    return EX_SOFTWARE;
  }
  WaitForLine(environment, "ATTACH_FIFO");
  std::string daemon_pid = ValueOf(environment, "DAEMON_PID");
  static_cast<void>(fprintf(stderr,
                            "strace: Process %s attached with 3 threads\n",
                            daemon_pid.c_str()));
  static_cast<void>(fflush(stderr));
  WaitForLine(environment, "HOLD_FIFO");
  return 0;
}

// Runs `program` with the arguments this fake was given, its first being the
// program's name for itself; only returns when it could not.
int HandOver(const std::string &program, std::vector<std::string> args) {
  args[0] = program;
  absl::Status failed = dcfs::syscalls::execv(program, args);
  static_cast<void>(failed);  // execv returns only when it failed
  return kCommandNotRunnable;
}

// The one instrumented process is the pid in $WORK/pid, while it lives.
int Pidof(const Environment &environment) {
  std::ifstream in(ValueOf(environment, "WORK") + "/pid");
  int pid = 0;
  if (!(in >> pid) || kill(pid, 0) != 0) return 1;
  static_cast<void>(printf("%d\n", pid));
  return 0;
}

// What the instrumented process left in /cov when it exited.
int Tar(const Environment &environment) {
  std::string profile = ValueOf(environment, "WORK") + "/profile";
  absl::PrintF("%s\n",
               access(profile.c_str(), F_OK) == 0 ? "complete" : "incomplete");
  return 0;
}

int Testutil(const Environment &environment,
             const std::vector<std::string> &args) {
  // Reading the counters is not the wait under test: it is the real one.
  if (args[1] == "waithandles" || args[1] == "count") {
    return HandOver(ValueOf(environment, "TESTUTIL"), args);
  }
  Append(environment, "waiting.log", "waiting " + args[1]);
  if (environment.Get("FAKE_TESTUTIL_FAIL").has_value()) {
    WaitForLine(environment, "FAKE_TESTUTIL_FAIL");  // the test says when
    return 2;
  }
  return HandOver(ValueOf(environment, "TESTUTIL"), args);
}

// The arguments after the program's name, joined by single spaces.
std::string ArgumentsAfterTheName(const std::vector<std::string> &arguments) {
  std::string joined;
  for (std::size_t i = 1; i < arguments.size(); ++i) {
    if (i > 1) joined += " ";
    joined += arguments[i];
  }
  return joined;
}

}  // namespace

int main(int argc, char **argv, char **envp) {
  std::vector<std::string> entries;
  for (std::string_view entry : dcfs::NullTerminatedSpan(envp)) {
    entries.emplace_back(entry);
  }
  Environment environment(std::move(entries));
  std::span<char *> argv_span = dcfs::SpanOf(argv, static_cast<size_t>(argc));
  std::vector<std::string> arguments(argv_span.begin(), argv_span.end());
  // The name after the last slash; with no slash, npos + 1 is 0, the whole.
  size_t slash = arguments[0].rfind('/');
  std::string name = arguments[0].substr(slash + 1);
  std::string args = ArgumentsAfterTheName(arguments);
  if (name == "sleep" || name == "sync") return 0;
  if (name == "strace") return Strace(environment, arguments);
  if (name == "flight_recorder" && arguments.size() > 1 &&
      arguments[1] == "waitexit") {
    Append(environment, "waiting.log", "waiting waitexit");
    return HandOver(ValueOf(environment, "FLIGHT_RECORDER"), arguments);
  }
  if (name == "flight_recorder" || name == "reboot") {
    Append(environment, "calls.log", name + " " + args);
    return 0;
  }
  if (name == "killall") {
    Append(environment, "calls.log", name + " " + arguments[1]);
    return 0;
  }
  if (name == "pidof") return Pidof(environment);
  if (name == "tar") return Tar(environment);
  if (name == "testutil") return Testutil(environment, arguments);
  static_cast<void>(
      fprintf(stderr, "fake_tools: no fake for %s\n", name.c_str()));
  return kCommandNotRunnable;
}
