// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
// The xfstests image's /usr/local/bin/mount (guest/xfstests_mount_commands.h).
#include <cstddef>
#include <cstdio>
#include <cstdlib>
#include <span>
#include <string>
#include <vector>

#include "absl/base/nullability.h"
#include "absl/status/status.h"
#include "absl/status/status_macros.h"
#include "absl/strings/str_cat.h"
#include "absl/strings/str_format.h"
#include "bedrock/span_of.h"
#include "bedrock/syscalls_process.h"
#include "test/qemu/environment.h"
#include "test/qemu/environment_of_this_process.h"
#include "test/qemu/guest/xfstests_mount_commands.h"

namespace {

// Returns only on failure.
absl::Status Run(std::span<const std::string> args) {
  dcfs::XfstestsMountCommand command = dcfs::XfstestsMountCommandFor(args);
  // Any other mount works without /proc, as `mount --move OLD /proc` must.
  if (command.times.empty()) {
    return dcfs::syscalls::execv(command.argv.front(), command.argv);
  }
  ASSIGN_OR_RETURN(dcfs::Environment environment,
                   dcfs::EnvironmentOfThisProcess());
  environment = environment.With("DCFS_XFSTESTS_TIMES", command.times);
  std::vector<std::string> variables;
  for (const auto &[name, value] : environment.Entries()) {
    variables.push_back(absl::StrCat(name, "=", value));
  }
  return dcfs::syscalls::execve(command.argv.front(), command.argv, variables);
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
  absl::FPrintF(stderr, "mount (xfstests image): %s\n", failed.ToString());
  return EXIT_FAILURE;
}
