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
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <fstream>
#include <string>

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

// The environment the fake was started with, searched by name. main hands
// it down from its envp, so no function reads the process-wide environment
// (getenv is not thread safe).
class Environment {
 public:
  explicit Environment(char **envp) : envp_(envp) {}

  // The value of `name`, or nullptr when it is unset.
  char *Get(const char *name) const {
    const size_t length = strlen(name);
    for (char **entry = envp_; *entry != nullptr; ++entry) {
      if (strncmp(*entry, name, length) == 0 && (*entry)[length] == '=') {
        return *entry + length + 1;
      }
    }
    return nullptr;
  }

 private:
  char **envp_;
};

void Append(const Environment &environment, const std::string &file,
            const std::string &line) {
  std::string path = std::string(environment.Get("WORK")) + "/" + file;
  FILE *out = fopen(path.c_str(), "a");
  if (out == nullptr) _exit(EX_SOFTWARE);
  static_cast<void>(fprintf(out, "%s\n", line.c_str()));
  static_cast<void>(fclose(out));
}

// Blocks until a line is written to the fifo (the test holds it open).
void WaitForLine(const Environment &environment, const char *variable) {
  int fd = open(environment.Get(variable), O_RDWR);
  char c = 0;
  while (read(fd, &c, 1) == 1 && c != '\n') {
  }
  close(fd);
}

char g_terminated_file[kTerminatedPathCapacity];

// What a strace that is told to stop leaves behind.
void OnTerm(int) {
  close(open(g_terminated_file, O_CREAT | O_WRONLY, kCreatedFileMode));
  _exit(0);
}

// A strace that attaches when the test says so, then runs until terminated,
// or refuses as one does without the privilege.
int Strace(const Environment &environment, int argc, char **argv) {
  for (int i = 1; i + 1 < argc; ++i) {
    if (strcmp(argv[i], "-o") == 0) {
      close(open(argv[i + 1], O_CREAT | O_WRONLY, kCreatedFileMode));
    }
  }
  static_cast<void>(snprintf(g_terminated_file, sizeof(g_terminated_file),
                             "%s/terminated", environment.Get("WORK")));
  static_cast<void>(signal(SIGTERM, OnTerm));
  const char *mode = environment.Get("FAKE_MODE");
  if (mode != nullptr && strcmp(mode, "refuse") == 0) {
    static_cast<void>(fputs(
        "strace: attach: ptrace(PTRACE_SEIZE, 7): Operation not permitted\n",
        stderr));
    return 1;
  }
  int started = open(environment.Get("STARTED_FIFO"), O_RDWR);
  if (write(started, kStartedLine, sizeof(kStartedLine) - 1) !=
      static_cast<ssize_t>(sizeof(kStartedLine) - 1)) {
    return EX_SOFTWARE;
  }
  WaitForLine(environment, "ATTACH_FIFO");
  static_cast<void>(fprintf(stderr,
                            "strace: Process %s attached with 3 threads\n",
                            environment.Get("DAEMON_PID")));
  static_cast<void>(fflush(stderr));
  WaitForLine(environment, "HOLD_FIFO");
  return 0;
}

// Runs `program` with the arguments this fake was given; only returns when
// it could not.
int HandOver(char *program, char **argv) {
  argv[0] = program;
  execv(argv[0], argv);
  return kCommandNotRunnable;
}

// The one instrumented process is the pid in $WORK/pid, while it lives.
int Pidof(const Environment &environment) {
  std::ifstream in(std::string(environment.Get("WORK")) + "/pid");
  int pid = 0;
  if (!(in >> pid) || kill(pid, 0) != 0) return 1;
  static_cast<void>(printf("%d\n", pid));
  return 0;
}

// What the instrumented process left in /cov when it exited.
int Tar(const Environment &environment) {
  std::string profile = std::string(environment.Get("WORK")) + "/profile";
  static_cast<void>(
      puts(access(profile.c_str(), F_OK) == 0 ? "complete" : "incomplete"));
  return 0;
}

int Testutil(const Environment &environment, char **argv) {
  Append(environment, "waiting.log", std::string("waiting ") + argv[1]);
  if (environment.Get("FAKE_TESTUTIL_FAIL") != nullptr) {
    WaitForLine(environment, "FAKE_TESTUTIL_FAIL");  // the test says when
    return 2;
  }
  return HandOver(environment.Get("TESTUTIL"), argv);
}

}  // namespace

int main(int argc, char **argv, char **envp) {
  const Environment environment(envp);
  const char *slash = strrchr(argv[0], '/');
  const std::string name = slash == nullptr ? argv[0] : slash + 1;
  std::string args;
  for (int i = 1; i < argc; ++i) {
    args += (i > 1 ? " " : "") + std::string(argv[i]);
  }
  if (name == "sleep" || name == "sync") return 0;
  if (name == "strace") return Strace(environment, argc, argv);
  if (name == "flight_recorder" && argc > 1 &&
      strcmp(argv[1], "waitexit") == 0) {
    Append(environment, "waiting.log", "waiting waitexit");
    return HandOver(environment.Get("FLIGHT_RECORDER"), argv);
  }
  if (name == "flight_recorder" || name == "reboot") {
    Append(environment, "calls.log", name + " " + args);
    return 0;
  }
  if (name == "killall") {
    Append(environment, "calls.log", name + " " + argv[1]);
    return 0;
  }
  if (name == "pidof") return Pidof(environment);
  if (name == "tar") return Tar(environment);
  if (name == "testutil") return Testutil(environment, argv);
  static_cast<void>(
      fprintf(stderr, "fake_tools: no fake for %s\n", name.c_str()));
  return kCommandNotRunnable;
}
