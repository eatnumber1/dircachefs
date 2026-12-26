// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
// The flight recorder (docs/plan/notes/kernel-tracing-2026-10-31.md): sets up a
// tracefs instance, streams its per-CPU trace_pipe_raw pages through hvc0 to
// the host, and at SIGTERM sends the last pages, the counters and drains the
// port; at SIGUSR1 (`flush`) it sends the pages it holds, drains the port and
// answers the sender with SIGUSR2, so that a killed run's file ends at a known
// event. It waits on events only (poll(2) on the pipes and a signalfd): no
// timeout, retry or thread. guest/init calls `start`, `stop`, `drain` and
// `waitexit`. A recorder that fails changes no verdict (it only says so on the
// console); one that hangs at its stop is caught by the test's watchdog, as any
// hang is.
#include "test/qemu/guest/flight_recorder.h"

// include-cleaner attributes sigset_t to this header, not <signal.h>.
#include <bits/types/sigset_t.h>
#include <fcntl.h>
#include <poll.h>
// include-cleaner looks for sigset_t and the SIG* macros in <signal.h>, not
// <csignal>.
// NOLINTNEXTLINE(modernize-deprecated-headers): the macros' header
#include <signal.h>
#include <sys/poll.h>
#include <sys/signalfd.h>
#include <sys/socket.h>
#include <sys/types.h>
#include <sys/utsname.h>
#include <unistd.h>

#include <cerrno>
#include <cstddef>
#include <optional>
#include <span>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

#include "absl/status/status.h"
#include "absl/status/status_macros.h"
#include "absl/status/statusor.h"
#include "absl/strings/str_cat.h"
#include "absl/strings/str_format.h"
#include "absl/strings/str_split.h"
#include "absl/strings/strip.h"
#include "absl/time/time.h"
#include "bedrock/backing_syscalls.h"
#include "bedrock/fd.h"
#include "bedrock/span_of.h"
#include "bedrock/status.h"
#include "bedrock/syscalls.h"
#include "bedrock/syscalls_process.h"
#include "bedrock/testonly/files.h"
#include "test/qemu/guest/flight_channel_sender.h"
#include "test/qemu/guest/flight_reader.h"
#include "test/qemu/guest/mem_sampler.h"
#include "test/qemu/guest/tracefs.h"
#include "tools/base/testutil.h"

namespace dcfs {
namespace {

// The ring buffer of each CPU, in KiB. Not measured: S6 of the design note
// settles it (docs/plan/notes/kernel-tracing-2026-10-31.md) against what a
// guest's memory budget allows and how many events a busy test makes between
// two drains. Until then 1024 KiB, under the 1408 KiB that a new instance
// allocates for each CPU (note, S1 "Where": trace.c:944-946) and above what
// the streaming test needs.
constexpr int kBufferSizeKb = 1024;

// The events the guest tests already use (flight_probe_test.cc: sched_switch
// and the two fuse events; the guest loads the fuse module before init gets
// here, so the fuse events exist, qemu_cc_test.bzl `modules`).
constexpr std::string_view kEvents[] = {
    "sched/sched_switch",
    "fuse/fuse_request_send",
    "fuse/fuse_request_end",
};

enum class Mode { kRecord, kOff, kFail };

absl::StatusOr<Mode> ReadMode() {
  ASSIGN_OR_RETURN(std::string cmdline, ReadFileToString("/proc/cmdline"));
  std::string prefix = absl::StrCat(kFlightRecorderWord, "=");
  Mode mode = Mode::kRecord;
  for (std::string_view word :
       absl::StrSplit(cmdline, absl::ByAsciiWhitespace(), absl::SkipEmpty())) {
    if (!absl::ConsumePrefix(&word, prefix)) continue;
    if (word == "off") {
      mode = Mode::kOff;
    } else if (word == "fail") {
      mode = Mode::kFail;
    } else {
      return absl::InvalidArgumentError(absl::StrCat(
          "the kernel command line has ", prefix, word, ", want off or fail"));
    }
  }
  return mode;
}

absl::Status WriteNewFile(std::string_view path, std::string_view text) {
  ASSIGN_OR_RETURN(FileDescriptor file,
                   BackingOpenat(DirFd::kCwd, path,
                                 O_WRONLY | O_CREAT | O_TRUNC, kFileMode));
  return BackingWrite(file, text.data(), text.size()).status();
}

// The instance the recorder drains, empty and ready: the counter clock (a
// count where a time would be, so no event waits on the guest's clock;
// ftrace.rst "trace_clock"), overwrite off (the reader consumes the ring and a
// full ring drops the newest event, which the counters show; the note's S1
// "When kept"), buffer_percent 0 (a poll wakes on any data, not at half a
// buffer; ftrace.rst "buffer_percent", trace.c trace_poll and
// ring_buffer_poll_wait; read in Linux v7.3-rc7, the pinned v6.18.59's source
// is not in the repository), the events, and then tracing.
absl::Status SetUpInstance(const Tracefs &tracefs) {
  RETURN_IF_ERROR(NewInstance());
  RETURN_IF_ERROR(Write(tracefs.Path("trace_clock"), "counter"));
  RETURN_IF_ERROR(Write(tracefs.Path("options/overwrite"), "0"));
  RETURN_IF_ERROR(
      Write(tracefs.Path("buffer_size_kb"), absl::StrCat(kBufferSizeKb)));
  RETURN_IF_ERROR(Write(tracefs.Path("buffer_percent"), "0"));
  RETURN_IF_ERROR(Write(tracefs.Path("events/sched/sched_switch/filter"),
                        FlightSchedSwitchFilter(syscalls::getpid())));
  for (std::string_view event : kEvents) {
    RETURN_IF_ERROR(
        Write(tracefs.Path(absl::StrCat("events/", event, "/enable")), "1"));
  }
  return Write(tracefs.Path("tracing_on"), "1");
}

// Streams the instance's pages to `port` until SIGTERM, then ends the stream.
// `ready` is the end of the starter's socket pair: closed when the setup is
// done (the starter waits for the close).
absl::Status RecordUntilStopped(Mode mode, FileDescriptor &ready) {
  // SIGTERM is blocked before anything else, so that it can only arrive at the
  // signalfd (signalfd(2): the signals are to be blocked).
  sigset_t term;
  sigemptyset(&term);
  sigaddset(&term, SIGTERM);
  sigaddset(&term, SIGUSR1);
  RETURN_IF_ERROR(syscalls::pthread_sigmask(SIG_BLOCK, term));
  ASSIGN_OR_RETURN(FileDescriptor stop, syscalls::signalfd(term));
  if (mode == Mode::kFail) {
    return absl::InternalError(
        absl::StrCat("failing on purpose (the command line says ",
                     kFlightRecorderWord, "=fail)"));
  }
  Tracefs tracefs;
  RETURN_IF_ERROR(SetUpInstance(tracefs));
  ASSIGN_OR_RETURN(FileDescriptor port, OpenFlightPort());
  ASSIGN_OR_RETURN(struct utsname names, syscalls::uname());
  RETURN_IF_ERROR(WriteFlightSetupRecord(tracefs, port, names.release));

  // One descriptor of each CPU's pipe for poll(2); DrainFlightPages opens its
  // own for the reads. trace_pipe_raw polls readable while the CPU's ring has
  // data (buffer_percent is 0).
  ASSIGN_OR_RETURN(std::vector<int> cpus, ListFlightCpus(tracefs));
  std::vector<FileDescriptor> pipes;
  for (int cpu : cpus) {
    ASSIGN_OR_RETURN(FileDescriptor pipe,
                     BackingOpenat(DirFd::kCwd,
                                   tracefs.Path(absl::StrCat(
                                       "per_cpu/cpu", cpu, "/trace_pipe_raw")),
                                   O_RDONLY | O_NONBLOCK));
    pipes.push_back(std::move(pipe));
  }

  // The pid and the start time: the deadlock detector knows the daemon by the
  // pair (guest/deadlock.h, HarnessTgids), as the file outlives it.
  RETURN_IF_ERROR(WriteNewFile(kFlightRecorderPidFile,
                               absl::StrCat(syscalls::getpid(), "\n",
                                            StartTime("/proc", "self"), "\n")));
  RETURN_IF_ERROR(ready.Close());

  FlightDrainStats stats;
  while (true) {
    std::vector<syscalls::PollEntry> entries;
    entries.reserve(pipes.size() + 1);
    for (const FileDescriptor &pipe : pipes) {
      entries.push_back({.fd = pipe, .events = POLLIN});
    }
    entries.push_back({.fd = stop, .events = POLLIN});
    RETURN_IF_ERROR(syscalls::poll(entries, absl::InfiniteDuration()).status());
    if (entries.back().revents != 0) {
      struct signalfd_siginfo info = {};
      RETURN_IF_ERROR(BackingRead(stop, &info, sizeof(info)).status());
      if (info.ssi_signo == SIGTERM) break;
      // SIGUSR1, a flush: what the rings hold now goes to the host, the port
      // is drained, and the sender is told. A sender that is gone is no error.
      RETURN_IF_ERROR(DrainFlightPages(tracefs, port, &stats));
      RETURN_IF_ERROR(DrainFlightPort(port));
      syscalls::kill(static_cast<pid_t>(info.ssi_pid), SIGUSR2).IgnoreError();
      continue;
    }
    RETURN_IF_ERROR(DrainFlightPages(tracefs, port, &stats));
  }

  // The normal end: tracing off first, so that no event comes after the
  // counters are read; then the last drain, to EAGAIN (a blocking read of
  // trace_pipe_raw never returns once tracing is off, the note's S1 "When
  // kept"; DrainFlightPages reads with O_NONBLOCK); the stats record; and the
  // port, which is empty when tcdrain returns.
  RETURN_IF_ERROR(Write(tracefs.Path("tracing_on"), "0"));
  RETURN_IF_ERROR(DrainFlightPages(tracefs, port, &stats));
  RETURN_IF_ERROR(WriteFlightStatsRecord(tracefs, port));
  return DrainFlightPort(port);
}

// The body of the recorder process: any failure is one line on the console
// (stderr), the same line in kFlightRecorderFailureFile, and a nonzero exit.
// `ready` is closed on the way out if the setup did not close it.
int RunRecorder(Mode mode, FileDescriptor ready) {
  absl::Status status = RecordUntilStopped(mode, ready);
  if (status.ok()) return 0;
  std::string line = absl::StrCat("flight_recorder: ", status.ToString());
  absl::FPrintF(stderr, "%s\n", line);
  WriteNewFile(kFlightRecorderFailureFile, absl::StrCat(line, "\n"))
      .IgnoreError();
  return 1;
}

// `flight_recorder start`.
int Start() {
  absl::StatusOr<struct utsname> names = syscalls::uname();
  absl::FPrintF(stderr, "boot: kernel %s\n",
                names.ok() ? names->release : "unknown");
  absl::StatusOr<Mode> mode = ReadMode();
  if (!mode.ok()) {
    absl::FPrintF(stderr, "flight_recorder: %s\n", mode.status().ToString());
    return 1;
  }
  absl::StatusOr<struct stat> port = BackingFstatat(DirFd::kCwd, kFlightPort);
  if (*mode == Mode::kOff || absl::IsNotFound(port.status())) return 0;
  absl::StatusOr<std::pair<FileDescriptor, FileDescriptor>> pair =
      syscalls::socketpair(AF_UNIX, SOCK_STREAM, 0);
  if (!pair.ok()) {
    absl::FPrintF(stderr, "flight_recorder: %s\n", pair.status().ToString());
    return 1;
  }
  absl::StatusOr<pid_t> child = syscalls::fork();
  if (!child.ok()) {
    absl::FPrintF(stderr, "flight_recorder: %s\n", child.status().ToString());
    return 1;
  }
  auto &[mine, theirs] = *pair;
  if (*child == 0) {
    mine.Close().IgnoreError();
    return RunRecorder(*mode, std::move(theirs));
  }
  theirs.Close().IgnoreError();
  // The recorder closes its end when its setup is done, and the kernel closes
  // it when the recorder dies: either way this poll returns.
  absl::Status waited = syscalls::poll(mine, POLLIN, -1).status();
  if (!waited.ok()) {
    absl::FPrintF(stderr, "flight_recorder: %s\n", waited.ToString());
    return 1;
  }
  return 0;
}

// What `flight_recorder stop` does before it syncs.
absl::Status StopRecorder() {
  absl::StatusOr<std::string> text = ReadFileToString(kFlightRecorderPidFile);
  // No file: no recorder was started (or its setup failed).
  if (!text.ok()) {
    return absl::IsNotFound(text.status()) ? absl::OkStatus() : text.status();
  }
  std::optional<int> recorded = RecordedPid(*text);
  if (!recorded.has_value()) {
    return absl::InvalidArgumentError(
        absl::StrCat(kFlightRecorderPidFile, " holds \"", *text, "\""));
  }
  // The pidfd polls readable once the process has exited (pidfd_open(2)), and
  // a process that is gone before the open (it failed after its setup) has
  // nothing to wait for.
  int pid = *recorded;
  absl::StatusOr<FileDescriptor> pidfd = syscalls::pidfd_open(pid);
  if (!pidfd.ok()) {
    return StatusToErrno(pidfd.status()) == ESRCH ? absl::OkStatus()
                                                  : pidfd.status();
  }
  RETURN_IF_ERROR(syscalls::pidfd_send_signal(*pidfd, SIGTERM));
  return syscalls::poll(*pidfd, POLLIN, -1).status();
}

// What `flight_recorder flush` does: asks the recorder (SIGUSR1) to send what
// it holds and waits for its answer (SIGUSR2). Returns at once when no
// recorder was started, and when the recorder dies before it answers.
absl::Status FlushRecorder() {
  absl::StatusOr<std::string> text = ReadFileToString(kFlightRecorderPidFile);
  if (!text.ok()) {
    return absl::IsNotFound(text.status()) ? absl::OkStatus() : text.status();
  }
  std::optional<int> recorded = RecordedPid(*text);
  if (!recorded.has_value()) {
    return absl::InvalidArgumentError(
        absl::StrCat(kFlightRecorderPidFile, " holds \"", *text, "\""));
  }
  // The answer is blocked before the request, so that it waits at the signalfd.
  sigset_t answer;
  sigemptyset(&answer);
  sigaddset(&answer, SIGUSR2);
  RETURN_IF_ERROR(syscalls::pthread_sigmask(SIG_BLOCK, answer));
  ASSIGN_OR_RETURN(FileDescriptor reply, syscalls::signalfd(answer));
  int pid = *recorded;
  absl::StatusOr<FileDescriptor> pidfd = syscalls::pidfd_open(pid);
  if (!pidfd.ok()) {
    return StatusToErrno(pidfd.status()) == ESRCH ? absl::OkStatus()
                                                  : pidfd.status();
  }
  RETURN_IF_ERROR(syscalls::pidfd_send_signal(*pidfd, SIGUSR1));
  std::vector<syscalls::PollEntry> entries = {{.fd = reply, .events = POLLIN},
                                              {.fd = *pidfd, .events = POLLIN}};
  RETURN_IF_ERROR(syscalls::poll(entries, absl::InfiniteDuration()).status());
  if (entries[0].revents == 0) return absl::OkStatus();  // it died
  struct signalfd_siginfo info = {};
  return BackingRead(reply, &info, sizeof(info)).status();
}

// `flight_recorder flush`.
int Flush() {
  absl::Status status = FlushRecorder();
  if (status.ok()) return 0;
  absl::FPrintF(stderr, "flight_recorder: %s\n", status.ToString());
  return 1;
}

// `flight_recorder drain`: waits until the console on standard output has sent
// what was written to it (tcdrain(3)), so that guest/init's reboot does not
// cut the verdict off.
int Drain() {
  BorrowedFd console(STDOUT_FILENO);
  absl::Status status = DrainFlightPort(console.get());
  if (status.ok()) return 0;
  absl::FPrintF(stderr, "flight_recorder: %s\n", status.ToString());
  return 1;
}

// `flight_recorder stop`.
int Stop() {
  absl::Status status = StopRecorder();
  syscalls::sync();
  if (status.ok()) return 0;
  absl::FPrintF(stderr, "flight_recorder: %s\n", status.ToString());
  return 1;
}

}  // namespace
}  // namespace dcfs

int main(int argc, char **argv) {
  std::span<char *> args = dcfs::SpanOf(argv, static_cast<size_t>(argc));
  std::string_view command = args.size() >= 2 ? args[1] : "";
  // testutil waitexit, on each pid's pidfd, for guest/init in the guests
  // that have no testutil.
  if (command == "waitexit") {
    std::span<char *> pids = args.subspan(2);
    return cmd_waitexit(pids.data(), static_cast<int>(pids.size()));
  }
  if (args.size() != 2) command = "";
  if (command == "start") return dcfs::Start();
  if (command == "stop") return dcfs::Stop();
  if (command == "flush") return dcfs::Flush();
  if (command == "drain") return dcfs::Drain();
  absl::FPrintF(stderr,
                "usage: flight_recorder start | stop | flush | drain | "
                "waitexit PID...\n");
  return 2;
}
