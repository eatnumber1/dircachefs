// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
// Prints the markdown source of the dcfs(8) man page (tools/man_source.h):
//
//   man_source README.md version.h SECTION [SECTION...] > dcfs.8.md
//
// The exit code is 1 when a section or the version is missing, a file cannot be
// read or the page cannot be written, and 2 for a usage error.
#include <fcntl.h>

#include <cstddef>
#include <cstdio>
#include <span>
#include <string>
#include <vector>

#include "absl/base/nullability.h"
#include "absl/status/status_macros.h"
#include "absl/status/statusor.h"
#include "absl/strings/str_format.h"
#include "bedrock/fd.h"
#include "bedrock/span_of.h"
#include "bedrock/subprocess.h"
#include "bedrock/syscalls.h"
#include "tools/man_source.h"

namespace {

constexpr size_t kFirstTitle = 3;  // after the program and the two files

absl::StatusOr<std::string> ReadFile(const std::string &path) {
  ASSIGN_OR_RETURN(dcfs::FileDescriptor fd,
                   dcfs::syscalls::open(path, O_RDONLY));
  return dcfs::ReadAll(fd);
}

absl::StatusOr<std::string> Page(std::span<const std::string> args) {
  ASSIGN_OR_RETURN(std::string readme, ReadFile(args[1]));
  ASSIGN_OR_RETURN(std::string header, ReadFile(args[2]));
  return dcfs::ManSource(readme, header, args.subspan(kFirstTitle));
}

}  // namespace

// The standard library throws only on allocation failure, which this tool does
// not handle (no catch: style 1.2).
// NOLINTNEXTLINE(bugprone-exception-escape): only std::bad_alloc can escape.
int main(int argc, char *absl_nonnull *absl_nonnull argv) {
  // The one place argv gets a length (bedrock/span_of.h).
  std::span<char *absl_nonnull> argv_span =
      dcfs::SpanOf(argv, static_cast<size_t>(argc));
  std::vector<std::string> args(argv_span.begin(), argv_span.end());
  if (args.size() <= kFirstTitle) {
    absl::FPrintF(stderr, "usage: man_source README.md version.h SECTION...\n");
    return 2;
  }
  absl::StatusOr<std::string> page = Page(args);
  if (!page.ok()) {
    absl::FPrintF(stderr, "man_source: %s\n", page.status().ToString());
    return 1;
  }
  // A page cut short by a full disk must fail the build.
  if (absl::PrintF("%s", *page) < 0 || std::fflush(stdout) != 0) {
    absl::FPrintF(stderr, "man_source: writing the page failed\n");
    return 1;
  }
  return 0;
}
