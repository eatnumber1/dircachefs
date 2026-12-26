// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
// A stand-in for uml_time_travel_host in the tests of uml_runner: it writes
// the arguments it was started with, one to a line, to the file that
// FAKE_UML_HOST_ARGS names, says READY as the real host does, and ends when
// the runner closes its end of the socket (the runner's standard input and
// output). It serves nothing, so a guest that connects finds no one. The
// file that FAKE_UML_HOST_REQUESTS names, if any, is what it prints to its
// standard error: the request log of a host that served a guest. On SIGTERM,
// as the real host does at the runner's limit, it reports on standard error
// ("fake_uml_host: report") and ends with status 1; with
// FAKE_UML_HOST_IGNORE_SIGTERM it never answers.
#include <bits/types/sigset_t.h>
#include <poll.h>
#include <sys/poll.h>
// NOLINTNEXTLINE(modernize-deprecated-headers): the macros are defined here.
#include <signal.h>

#include <cstddef>
#include <cstdio>
#include <span>
#include <string>
#include <vector>

#include "absl/status/status.h"
#include "absl/status/statusor.h"
#include "absl/strings/str_cat.h"
#include "absl/strings/str_format.h"
#include "absl/strings/str_join.h"
#include "absl/time/time.h"
#include "bedrock/fd.h"
#include "bedrock/span_of.h"
#include "bedrock/subprocess.h"
#include "bedrock/syscalls.h"
#include "bedrock/testonly/files.h"
#include "bedrock/testonly/syscalls_extra.h"
#include "test/qemu/environment.h"
#include "test/qemu/environment_of_this_process.h"

namespace {

// Standard input, where the runner leaves its socket, and SHUT_WR (the same
// numbers as uml_time_travel_host_main.cc).
constexpr int kRunnerDescriptor = 0;
constexpr int kShutWrite = 1;

// Blocks SIGTERM and returns a descriptor that polls readable when it comes.
absl::StatusOr<dcfs::FileDescriptor> BlockTerminate() {
  sigset_t terminate_signals;
  sigemptyset(&terminate_signals);
  sigaddset(&terminate_signals, SIGTERM);
  absl::Status blocked =
      dcfs::syscalls::pthread_sigmask(SIG_BLOCK, terminate_signals);
  if (!blocked.ok()) return blocked;
  return dcfs::syscalls::signalfd(terminate_signals);
}

// Waits for the runner to close its end (0), or for SIGTERM, which it reports
// (1); `ignore_terminate`: a host stuck outside its poll, which never sees the
// signal (SIGTERM stays blocked).
int Serve(const dcfs::FileDescriptor &runner,
          const dcfs::FileDescriptor &terminate, bool ignore_terminate) {
  if (!ignore_terminate) {
    std::vector<dcfs::syscalls::PollEntry> entries = {
        {.fd = runner, .events = POLLIN}, {.fd = terminate, .events = POLLIN}};
    if (!dcfs::syscalls::poll(entries, absl::InfiniteDuration()).ok()) return 1;
    if (entries[1].revents != 0) {
      absl::FPrintF(stderr, "fake_uml_host: report\n");
      return 1;
    }
  }
  return dcfs::ReadAll(runner).ok() ? 0 : 1;
}

}  // namespace

int main(int argc, char **argv) {
  absl::StatusOr<dcfs::Environment> environment =
      dcfs::EnvironmentOfThisProcess();
  absl::StatusOr<dcfs::FileDescriptor> runner =
      dcfs::AdoptInheritedDescriptor(kRunnerDescriptor);
  if (!environment.ok() || !runner.ok()) return 1;
  std::span<char *> argv_span = dcfs::SpanOf(argv, static_cast<size_t>(argc));
  std::span<char *> rest = argv_span.subspan(1);
  std::vector<std::string> arguments(rest.begin(), rest.end());
  std::string text = absl::StrCat(absl::StrJoin(arguments, "\n"), "\n");
  std::string path = environment->Get("FAKE_UML_HOST_ARGS").value_or("");
  if (path.empty() || !dcfs::WriteStringToFile(path, text).ok()) return 1;
  std::string requests_path =
      environment->Get("FAKE_UML_HOST_REQUESTS").value_or("");
  if (!requests_path.empty()) {
    absl::StatusOr<std::string> requests =
        dcfs::ReadFileToString(requests_path);
    if (!requests.ok()) {
      absl::FPrintF(stderr, "%s\n", requests.status().ToString());
      return 1;
    }
    absl::FPrintF(stderr, "%s", *requests);
  }
  absl::StatusOr<dcfs::FileDescriptor> terminate = BlockTerminate();
  if (!terminate.ok()) {
    absl::FPrintF(stderr, "fake_uml_host: %s\n", terminate.status().ToString());
    return 1;
  }
  absl::FPrintF(stdout, "READY\n");
  if (std::fflush(stdout) != 0 || !dcfs::Shutdown(*runner, kShutWrite).ok()) {
    return 1;
  }
  return Serve(*runner, *terminate,
               environment->Get("FAKE_UML_HOST_IGNORE_SIGTERM").has_value());
}
