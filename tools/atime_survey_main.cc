// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
// Writes formal/atime_results.bzl, on standard output, from the logs of a
// survey of the access-time matrix (formal/atime_matrix.bzl says how to run
// one):
//
//   bazel run //tools:atime_results -- "$PWD"/LOG... > \
//       formal/atime_results.bzl
//
// The paths are absolute: `bazel run` starts the tool in its runfiles. The
// exit code is 0 for a written file and 2 for none, the reason on standard
// error.
#include <fcntl.h>

#include <span>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

#include "absl/flags/parse.h"
#include "absl/status/status.h"
#include "absl/status/status_macros.h"
#include "absl/status/statusor.h"
#include "absl/strings/str_format.h"
#include "dcfs/fd.h"
#include "dcfs/status.h"
#include "dcfs/subprocess.h"
#include "dcfs/syscalls.h"
#include "tools/atime_survey.h"

namespace {

// The file at the absolute `path`.
absl::StatusOr<std::string> ReadLog(std::string_view path) {
  if (!path.starts_with('/')) {
    return dcfs::InvalidArgumentErrorBuilder()
           << path << ": not an absolute path (bazel run starts the tool in "
           << "its runfiles)";
  }
  ASSIGN_OR_RETURN(dcfs::FileDescriptor fd,
                   dcfs::syscalls::open(path, O_RDONLY));
  return dcfs::ReadAll(fd);
}

// The file's text for the logs at `paths`.
absl::StatusOr<std::string> Generate(std::span<const std::string> paths) {
  std::vector<std::string> logs;
  for (const std::string &path : paths) {
    ASSIGN_OR_RETURN(std::string log, ReadLog(path));
    logs.push_back(std::move(log));
  }
  ASSIGN_OR_RETURN(dcfs::atime_survey::Results results,
                   dcfs::atime_survey::ParseRuns(logs));
  return dcfs::atime_survey::FormatResults(results);
}

}  // namespace

// The standard library throws only on allocation failure, which this tool does
// not handle (no catch: style 1.2).
// NOLINTNEXTLINE(bugprone-exception-escape): only std::bad_alloc can escape.
int main(int argc, char **argv) {
  std::vector<std::string> arguments;
  for (std::string_view argument : absl::ParseCommandLine(argc, argv)) {
    arguments.emplace_back(argument);
  }
  absl::StatusOr<std::string> text =
      Generate(std::span<const std::string>(arguments).subspan(1));
  if (!text.ok()) {
    absl::FPrintF(stderr, "atime_results: %s\n", text.status().ToString());
    return 2;
  }
  absl::PrintF("%s", *text);
  return 0;
}
