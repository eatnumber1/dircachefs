// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
// uml_time_travel_host (uml_time_travel_host.h), started by uml_runner: flags
// as kUsage. Socket paths are relative to the working directory (sun_path
// holds 108 bytes). Standard input and output are one socket whose other end
// the runner holds: "READY" is written once both sockets listen, and its end
// of file ends a wait for a guest that never came. Exits 0 when the guest ends
// cleanly, else 1 with the status on standard error; 2 for a bad command
// line.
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
#include "dcfs/fd.h"
#include "dcfs/testonly/syscalls_extra.h"
#include "test/qemu/uml_time_travel_host.h"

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
ABSL_FLAG(std::uint64_t, epoch, 0,
          "What the guest's GET_TOD answers, in ns since 1970.");
// NOLINTEND(misc-use-internal-linkage)

namespace {

constexpr char kUsage[] =
    "usage: uml_time_travel_host --tt=SOCKET --vu=SOCKET[,SOCKET...] "
    "--image=FILE[,FILE...] --latency_read_ns=N --latency_write_ns=N "
    "--latency_flush_ns=N --epoch=N\n"
    "(as many images as sockets; the paths hold no comma)\n";
constexpr int kBadCommandLine = 2;
// shutdown(2)'s `how` for SHUT_WR (bits/socket.h: SHUT_RD, SHUT_WR, SHUT_RDWR
// are 0, 1, 2), spelled so that the file needs no socket header for it.
constexpr int kShutWrite = 1;
// Standard input, where the runner leaves its socket.
constexpr int kRunnerDescriptor = 0;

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
      .epoch_ns = absl::GetFlag(FLAGS_epoch)};
  options.disks = *std::move(disks);
  // The runner's end of the socket is standard input and output.
  absl::StatusOr<dcfs::FileDescriptor> runner =
      dcfs::AdoptInheritedDescriptor(kRunnerDescriptor);
  if (!runner.ok()) {
    absl::FPrintF(stderr, "uml_time_travel_host: %s\n",
                  runner.status().ToString());
    return 1;
  }
  // The ready line, then the end of this side's output: the runner reads to
  // that end, and a host that died first has no line to read.
  absl::Status ended = dcfs::RunUmlTimeTravelHost(options, *runner, [&runner] {
    absl::FPrintF(stdout, "READY\n");
    if (std::fflush(stdout) != 0) {
      return absl::UnknownError("cannot write the ready line");
    }
    return dcfs::Shutdown(*runner, kShutWrite);
  });
  if (!ended.ok()) {
    absl::FPrintF(stderr, "uml_time_travel_host: %s\n", ended.ToString());
    return 1;
  }
  return 0;
}
