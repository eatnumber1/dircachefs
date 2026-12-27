// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
// One program for the fakes of harness_waits_test, chosen by the name it is
// run as (the test links it under each name): the commands guest/init
// calls, each doing as little as the test needs. $WORK is the test's
// directory. testutil is the real one, after a line that says it was started.
// SIGTERM and kill: misc-include-cleaner attributes them to this C header
// (docs/style.md, "A POSIX macro").
// NOLINTNEXTLINE(modernize-deprecated-headers): the macros are defined here.
#include <signal.h>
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
#include "bedrock/span_of.h"
#include "bedrock/syscalls_process.h"
#include "test/qemu/null_terminated_span.h"

namespace {

// The exit status of a shell that could not run the command it was told to
// (POSIX sh, "Exit Status for Commands": 127, command not found or not
// executable), which is what a fake that cannot hand over to the real
// program reports.
constexpr int kCommandNotRunnable = 127;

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
  absl::FPrintF(out, "%s\n", line);
  static_cast<void>(fclose(out));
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
  absl::PrintF("%d\n", pid);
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
  Append(environment, "waiting.log", "waiting " + args[1]);
  return HandOver(ValueOf(environment, "TESTUTIL"), args);
}

// The arguments after the program's name, joined by single spaces.
std::string ArgumentsAfterTheName(const std::vector<std::string> &arguments) {
  std::string joined;
  for (std::size_t i = 1; i < arguments.size(); ++i) {
    if (i > 1) joined += ' ';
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
  absl::FPrintF(stderr, "fake_tools: no fake for %s\n", name);
  return kCommandNotRunnable;
}
