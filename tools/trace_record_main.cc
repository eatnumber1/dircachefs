// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
// The recording half of a trace test, as the build action TlaTraceRecord of
// //formal:trace.bzl (formal/README.md, "Trace validation"):
//   trace_record qemu|uml SERIAL_LOG TRACES LAUNCHER [ARG...]
// runs the guest and writes its serial log, and the recorder's lines of it
// (tools/trace_lines.h), which are all that the checking half reads. A guest
// that fails fails the action, with the end of its output: Bazel then says
// that the test failed to build, and keeps nothing of the run, so the next
// build runs the guest again. The exit code is 0 for a recording, 1 for a
// guest that failed and 2 when there was none.
#include <cstddef>
#include <cstdio>
#include <string>
#include <string_view>
#include <vector>

#include "absl/base/nullability.h"
#include "absl/status/status.h"
#include "absl/status/status_macros.h"
#include "absl/status/statusor.h"
#include "absl/strings/str_format.h"
#include "bedrock/span_of.h"
#include "bedrock/status.h"
#include "bedrock/syscalls.h"
#include "bedrock/testonly/files.h"
#include "tools/trace_lines.h"
#include "tools/trace_record.h"

namespace {

constexpr int kNoRecording = 2;

absl::StatusOr<int> Record(const std::vector<std::string> &args) {
  // chosen: the kind of guest, the two outputs and the guest's program.
  constexpr size_t kLauncher = 3;
  if (args.size() <= kLauncher || (args[0] != "qemu" && args[0] != "uml")) {
    return dcfs::InvalidArgumentErrorBuilder()
           << "usage: trace_record qemu|uml SERIAL_LOG TRACES LAUNCHER "
              "[ARG...]";
  }
  ASSIGN_OR_RETURN(std::string cwd, dcfs::syscalls::getcwd());
  std::vector<std::string> argv(args.begin() + kLauncher, args.end());
  // In the action's own directory, and with a short name: the guest's sockets
  // are there, and a socket's path has room for 107 bytes (unix(7)).
  ASSIGN_OR_RETURN(std::string work, dcfs::MakeTempDirectory(cwd, "_rec."));
  absl::StatusOr<dcfs::GuestRun> run =
      dcfs::RunGuest(argv, args[0] == "uml", work, work);
  dcfs::RemoveAll(work);
  RETURN_IF_ERROR(run.status());
  if (!run->failure.empty()) {
    absl::FPrintF(stderr, "%s", run->failure);
    return 1;
  }
  RETURN_IF_ERROR(dcfs::WriteStringToFile(args[1], run->serial));
  RETURN_IF_ERROR(
      dcfs::WriteStringToFile(args[2], dcfs::RecordedLines(run->serial)));
  return 0;
}

}  // namespace

int main(int argc, char *absl_nonnull *absl_nonnull argv) {
  std::vector<std::string> args;
  for (std::string_view arg :
       dcfs::SpanOf(argv, static_cast<size_t>(argc)).subspan(1)) {
    args.emplace_back(arg);
  }
  absl::StatusOr<int> code = Record(args);
  if (!code.ok()) {
    absl::FPrintF(stderr, "trace_record: %s\n", code.status().ToString());
    return kNoRecording;
  }
  return *code;
}
