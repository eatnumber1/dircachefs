// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
// The xfstests image's /usr/local/bin/umount (guest/xfstests_mount_commands.h).
#include <cstddef>
#include <cstdio>
#include <cstdlib>
#include <span>
#include <string>
#include <vector>

#include "absl/base/nullability.h"
#include "absl/status/status.h"
#include "absl/status/status_macros.h"
#include "absl/strings/str_format.h"
#include "bedrock/span_of.h"
#include "bedrock/syscalls_process.h"
#include "bedrock/testonly/files.h"
#include "test/qemu/guest/xfstests_mount_commands.h"

namespace {

// Returns only on failure.
absl::Status Run(std::span<const std::string> args) {
  ASSIGN_OR_RETURN(std::string mountinfo,
                   dcfs::ReadFileToString("/proc/self/mountinfo"));
  std::vector<std::string> argv = dcfs::XfstestsUmountCommand(args, mountinfo);
  return dcfs::syscalls::execv(argv.front(), argv);
}

}  // namespace

// The standard library throws only on allocation failure, which this program
// does not handle (no catch: style 1.2).
// NOLINTNEXTLINE(bugprone-exception-escape): only std::bad_alloc can escape.
int main(int argc, char *absl_nonnull *absl_nonnull argv) {
  std::span<char *absl_nonnull> words =
      dcfs::SpanOf(argv, static_cast<size_t>(argc));
  std::vector<std::string> args(words.begin() + 1, words.end());
  absl::Status failed = Run(args);
  absl::FPrintF(stderr, "umount (xfstests image): %s\n", failed.ToString());
  return EXIT_FAILURE;
}
