// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
// weakens_input_keys_gen TABLE: prints the C++ source of the table of test
// inputs a cmdline may change (weakens_input_keys_gen.h) from TABLE
// (tools/weakens_input_keys.txt), which the build writes to a file. Exit 0
// when it printed the source, 1 when the table is refused or cannot be read
// (the reason on standard error: the build fails with it), 2 for a wrong
// usage.
#include <fcntl.h>

#include <string>

#include "absl/status/status.h"
#include "absl/status/status_macros.h"
#include "absl/status/statusor.h"
#include "absl/strings/str_format.h"
#include "dcfs/fd.h"
#include "dcfs/subprocess.h"
#include "dcfs/syscalls.h"
#include "tools/weakens_input_keys_gen.h"

namespace {

// The source of the table in the file `path`.
absl::StatusOr<std::string> SourceOf(const std::string &path) {
  ASSIGN_OR_RETURN(dcfs::FileDescriptor fd,
                   dcfs::syscalls::open(path, O_RDONLY));
  ASSIGN_OR_RETURN(std::string text, dcfs::ReadAll(fd));
  return dcfs::GenerateInputKeys(text);
}

}  // namespace

// The standard library throws only on allocation failure, which this tool does
// not handle (no catch: style 1.2).
// NOLINTNEXTLINE(bugprone-exception-escape): only std::bad_alloc can escape.
int main(int argc, char **argv) {
  constexpr int kArguments = 2;  // the program and the table
  if (argc != kArguments) {
    absl::FPrintF(stderr, "usage: weakens_input_keys_gen TABLE\n");
    return 2;
  }
  absl::StatusOr<std::string> source = SourceOf(argv[1]);
  if (!source.ok()) {
    absl::FPrintF(stderr, "weakens_input_keys_gen: %s\n",
                  source.status().ToString());
    return 1;
  }
  absl::PrintF("%s", *source);
  return 0;
}
