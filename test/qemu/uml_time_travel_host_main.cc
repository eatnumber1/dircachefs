// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
// uml_time_travel_host (uml_time_travel_host.h), started by uml_runner: flags
// as kUsage. Socket paths are relative to the working directory (sun_path
// holds 108 bytes). Standard input and output are one socket whose other end
// the runner holds: "READY" is written once both sockets listen, and its end
// of file ends a wait for a guest that never came. Exits 0 when the guest ends
// cleanly, else 1 with the status on standard error; 2 for a bad command line;
// kUmlHostCutExitStatus when the schedule's power cut ended the run.
// On SIGTERM it reports the last messages on standard error, exits 1; that is
// acted on only at the two polls (AcceptGuest, CombinedLink::Receive): a host
// blocked elsewhere, as in a send to a full guest socket, ends at SIGKILL.

// include-cleaner: sigset_t is this header's, SIGTERM the next one's.
#include <bits/types/sigset_t.h>
// NOLINTNEXTLINE(modernize-deprecated-headers): the macros are defined here.
#include <signal.h>

#include <cstdint>
#include <cstdio>
#include <string>
#include <utility>
#include <vector>

#include "absl/flags/flag.h"
#include "absl/flags/parse.h"
#include "absl/flags/usage.h"
#include "absl/status/status.h"
#include "absl/status/statusor.h"
#include "absl/strings/str_format.h"
#include "bedrock/fd.h"
#include "bedrock/syscalls.h"
#include "bedrock/testonly/syscalls_extra.h"
#include "test/qemu/uml_time_travel_host.h"
#include "test/qemu/uml_verdict.h"

// NOLINTBEGIN(misc-use-internal-linkage): the flag objects ABSL_FLAG defines
// are looked up by name from other translation units.
ABSL_FLAG(std::string, tt, "", "The time-travel socket to listen on.");
ABSL_FLAG(std::vector<std::string>, vu, {},
          "The vhost-user sockets to listen on, comma-separated: one per "
          "disk, in the order of --image.");
ABSL_FLAG(std::vector<std::string>, image, {},
          "The disk images, comma-separated, opened read-write: the image "
          "of the socket in the same place of --vu.");
ABSL_FLAG(std::uint64_t, latency_read_ns, 0, "Latency of a read request.");
ABSL_FLAG(std::uint64_t, latency_write_ns, 0, "Latency of a write request.");
ABSL_FLAG(std::uint64_t, latency_flush_ns, 0, "Latency of a flush request.");
ABSL_FLAG(std::string, schedule, "",
          "Rules for the completion order of the guest's requests, `order N "
          "before M`, and at most one power cut, `cut at N keep {...}`, "
          "separated by ';' or newlines (request_schedule.h).");
ABSL_FLAG(bool, request_log, false,
          "Print one TT-REQ line per disk request to standard error "
          "(uml_time_travel_host.h).");
ABSL_FLAG(std::uint64_t, request_log_boot, 1,
          "The number of this boot (from 1), which the request log's lines "
          "carry as boot=N.");
ABSL_FLAG(std::uint64_t, unscheduled_disks, 0,
          "How many of the last disks are outside the schedule and the "
          "request log (uml_time_travel_host.h).");
ABSL_FLAG(std::string, progress, "",
          "A file to keep the virtual time and the message count in "
          "(uml_time_travel_host.h).");
ABSL_FLAG(std::uint64_t, epoch, 0,
          "What the guest's GET_TOD answers, in ns since 1970.");
// NOLINTEND(misc-use-internal-linkage)

namespace {

constexpr char kUsage[] =
    "usage: uml_time_travel_host --tt=SOCKET --vu=SOCKET[,SOCKET...] "
    "--image=FILE[,FILE...] --latency_read_ns=N --latency_write_ns=N "
    "--latency_flush_ns=N --epoch=N [--schedule=RULES] "
    "[--request_log]\n"
    "(as many images as sockets; the paths hold no comma)\n";
constexpr int kBadCommandLine = 2;
// shutdown(2)'s `how` for SHUT_WR (bits/socket.h: SHUT_RD, SHUT_WR, SHUT_RDWR
// are 0, 1, 2), spelled so that the file needs no socket header for it.
constexpr int kShutWrite = 1;
// Standard input, where the runner leaves its socket.
constexpr int kRunnerDescriptor = 0;
// Standard error, where the report of a host told to stop goes.
constexpr int kReportDescriptor = 2;

}  // namespace

// The standard library throws only on allocation failure, which this tool does
// not handle (no catch: style 1.2).
// NOLINTNEXTLINE(bugprone-exception-escape): only std::bad_alloc can escape.
int main(int argc, char **argv) {
  absl::SetProgramUsageMessage(kUsage);
  bool stray_arguments = absl::ParseCommandLine(argc, argv).size() > 1;
  std::vector<std::string> sockets = absl::GetFlag(FLAGS_vu);
  std::vector<std::string> images = absl::GetFlag(FLAGS_image);
  absl::StatusOr<std::vector<dcfs::UmlTimeTravelHostDisk>> disks =
      dcfs::PairUmlTimeTravelHostDisks(sockets, images);
  if (stray_arguments || absl::GetFlag(FLAGS_tt).empty() || !disks.ok()) {
    if (!disks.ok()) {
      absl::FPrintF(stderr, "uml_time_travel_host: %s\n",
                    disks.status().ToString());
    }
    absl::FPrintF(stderr, "%s", kUsage);
    return kBadCommandLine;
  }
  dcfs::UmlTimeTravelHostOptions options = {
      .time_travel_socket = absl::GetFlag(FLAGS_tt),
      .latencies = {.read_ns = absl::GetFlag(FLAGS_latency_read_ns),
                    .write_ns = absl::GetFlag(FLAGS_latency_write_ns),
                    .flush_ns = absl::GetFlag(FLAGS_latency_flush_ns)},
      .schedule = absl::GetFlag(FLAGS_schedule),
      .epoch_ns = absl::GetFlag(FLAGS_epoch),
      .progress_file = absl::GetFlag(FLAGS_progress),
      .unscheduled_disks = absl::GetFlag(FLAGS_unscheduled_disks)};
  options.disks = *std::move(disks);
  // The runner's end of the socket is standard input and output.
  absl::StatusOr<dcfs::FileDescriptor> runner =
      dcfs::AdoptInheritedDescriptor(kRunnerDescriptor);
  if (!runner.ok()) {
    absl::FPrintF(stderr, "uml_time_travel_host: %s\n",
                  runner.status().ToString());
    return 1;
  }
  // SIGTERM (what Bazel sends a test that times out) is read from a
  // descriptor, so that no work is done in a signal handler and the loop's
  // poll ends when it comes; the report goes to standard error. A remote
  // executor sends it at a timeout only for a test with a termination grace
  // period (GUEST_TEST_EXEC_PROPERTIES in qemu_test.bzl); with none it
  // SIGKILLs and nothing is reported.
  sigset_t terminate_signals;
  sigemptyset(&terminate_signals);
  sigaddset(&terminate_signals, SIGTERM);
  absl::Status blocked =
      dcfs::syscalls::pthread_sigmask(SIG_BLOCK, terminate_signals);
  absl::StatusOr<dcfs::FileDescriptor> terminate =
      blocked.ok() ? dcfs::syscalls::signalfd(terminate_signals)
                   : absl::StatusOr<dcfs::FileDescriptor>(blocked);
  absl::StatusOr<dcfs::FileDescriptor> report =
      dcfs::AdoptInheritedDescriptor(kReportDescriptor);
  if (!terminate.ok() || !report.ok()) {
    absl::FPrintF(
        stderr, "uml_time_travel_host: %s\n",
        (terminate.ok() ? report.status() : terminate.status()).ToString());
    return 1;
  }
  options.terminate = &*terminate;
  options.report = &*report;
  options.request_log =
      dcfs::UmlRequestLogFor(absl::GetFlag(FLAGS_request_log), *report);
  options.request_log_boot = absl::GetFlag(FLAGS_request_log_boot);
  // The ready line, then the end of this side's output: the runner reads to
  // that end, and a host that died first has no line to read.
  absl::StatusOr<dcfs::UmlTimeTravelHostEnd> ended =
      dcfs::RunUmlTimeTravelHost(options, *runner, [&runner] {
        absl::FPrintF(stdout, "READY\n");
        if (std::fflush(stdout) != 0) {
          return absl::UnknownError("cannot write the ready line");
        }
        return dcfs::Shutdown(*runner, kShutWrite);
      });
  // Told to stop: the report said so on standard error already.
  if (absl::IsCancelled(ended.status())) return 1;
  if (!ended.ok()) {
    absl::FPrintF(stderr, "uml_time_travel_host: %s\n",
                  ended.status().ToString());
    return 1;
  }
  if (*ended == dcfs::UmlTimeTravelHostEnd::kCut) {
    return dcfs::kUmlHostCutExitStatus;
  }
  return 0;
}
