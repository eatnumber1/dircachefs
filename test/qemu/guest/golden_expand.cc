// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
// Prints a golden file (test/qemu/guest/golden.h) as the running kernel
// expects it, for guest/strace_lib.sh's strace_golden:
//
//     golden_expand /tests/sync_point.golden
//
// Exit status 0, or 1 with the reason on standard error.
#include <sys/utsname.h>

#include <string>

#include "absl/status/status.h"
#include "absl/status/status_macros.h"
#include "absl/strings/str_format.h"
#include "dcfs/syscalls.h"
#include "dcfs/testonly/files.h"
#include "test/qemu/guest/golden.h"

namespace {

absl::Status Expand(const std::string &path) {
  ASSIGN_OR_RETURN(std::string golden, dcfs::testonly::ReadFileToString(path));
  ASSIGN_OR_RETURN(struct utsname kernel, dcfs::syscalls::uname());
  ASSIGN_OR_RETURN(std::string expanded,
                   dcfs::ExpandGolden(golden, kernel.release));
  absl::PrintF("%s", expanded);
  return absl::OkStatus();
}

}  // namespace

// Only std::bad_alloc can escape (style 1.2).
// NOLINTNEXTLINE(bugprone-exception-escape): see above.
int main(int argc, char **argv) {
  if (argc != 2) {
    absl::FPrintF(stderr, "usage: golden_expand GOLDEN_FILE\n");
    return 1;
  }
  absl::Status status = Expand(argv[1]);
  if (!status.ok()) {
    absl::FPrintF(stderr, "golden_expand: %s: %s\n", argv[1],
                  status.ToString());
    return 1;
  }
  return 0;
}
