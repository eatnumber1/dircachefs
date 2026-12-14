// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
// One program for the fakes of harness_waits_test, chosen by the name it is
// run as (the test links it under each name): the commands guest/init and
// strace_op call, each doing as little as the test needs. $WORK is the test's
// directory. testutil is the real one, after a line that says it was started.
#include <fcntl.h>
#include <signal.h>
#include <unistd.h>

#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <string>

namespace {

void Append(const std::string &file, const std::string &line) {
  std::string path = std::string(getenv("WORK")) + "/" + file;
  FILE *out = fopen(path.c_str(), "a");
  if (out == nullptr) _exit(70);
  fprintf(out, "%s\n", line.c_str());
  fclose(out);
}

// Blocks until a line is written to the fifo (the test holds it open).
void WaitForLine(const char *variable) {
  int fd = open(getenv(variable), O_RDWR);
  char c = 0;
  while (read(fd, &c, 1) == 1 && c != '\n') {
  }
  close(fd);
}

char g_terminated_file[512];

// What a strace that is told to stop leaves behind.
void OnTerm(int) {
  close(open(g_terminated_file, O_CREAT | O_WRONLY, 0644));
  _exit(0);
}

// A strace that attaches when the test says so, then runs until terminated,
// or refuses as one does without the privilege.
int Strace(int argc, char **argv) {
  for (int i = 1; i + 1 < argc; ++i) {
    if (strcmp(argv[i], "-o") == 0)
      close(open(argv[i + 1], O_CREAT | O_WRONLY, 0644));
  }
  snprintf(g_terminated_file, sizeof(g_terminated_file), "%s/terminated",
           getenv("WORK"));
  signal(SIGTERM, OnTerm);
  const char *mode = getenv("FAKE_MODE");
  if (mode != nullptr && strcmp(mode, "refuse") == 0) {
    fputs("strace: attach: ptrace(PTRACE_SEIZE, 7): Operation not permitted\n",
          stderr);
    return 1;
  }
  int started = open(getenv("STARTED_FIFO"), O_RDWR);
  if (write(started, "started\n", 8) != 8) return 70;
  WaitForLine("ATTACH_FIFO");
  fprintf(stderr, "strace: Process %s attached with 3 threads\n",
          getenv("DAEMON_PID"));
  fflush(stderr);
  WaitForLine("HOLD_FIFO");
  return 0;
}

}  // namespace

int main(int argc, char **argv) {
  const char *slash = strrchr(argv[0], '/');
  const std::string name = slash == nullptr ? argv[0] : slash + 1;
  std::string args;
  for (int i = 1; i < argc; ++i)
    args += (i > 1 ? " " : "") + std::string(argv[i]);
  if (name == "sleep" || name == "sync") return 0;
  if (name == "strace") return Strace(argc, argv);
  if (name == "flight_recorder" && argc > 1 &&
      strcmp(argv[1], "waitexit") == 0) {
    Append("waiting.log", "waiting waitexit");
    argv[0] = getenv("FLIGHT_RECORDER");
    execv(argv[0], argv);
    return 127;
  }
  if (name == "flight_recorder" || name == "reboot") {
    Append("calls.log", name + " " + args);
    return 0;
  }
  if (name == "killall") {
    Append("calls.log", name + " " + argv[1]);
    return 0;
  }
  if (name == "pidof") {
    // The one instrumented process is the pid in $WORK/pid, while it lives.
    std::string path = std::string(getenv("WORK")) + "/pid";
    FILE *in = fopen(path.c_str(), "r");
    int pid = 0;
    if (in == nullptr || fscanf(in, "%d", &pid) != 1 || kill(pid, 0) != 0) {
      return 1;
    }
    printf("%d\n", pid);
    return 0;
  }
  if (name == "tar") {
    // What the instrumented process left in /cov when it exited.
    std::string profile = std::string(getenv("WORK")) + "/profile";
    puts(access(profile.c_str(), F_OK) == 0 ? "complete" : "incomplete");
    return 0;
  }
  if (name == "testutil") {
    Append("waiting.log", std::string("waiting ") + argv[1]);
    if (getenv("FAKE_TESTUTIL_FAIL") != nullptr) {
      WaitForLine("FAKE_TESTUTIL_FAIL");  // the test says when to fail
      return 2;
    }
    argv[0] = getenv("TESTUTIL");
    execv(argv[0], argv);
    return 127;
  }
  fprintf(stderr, "fake_tools: no fake for %s\n", name.c_str());
  return 127;
}
