// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
// weakens_input_keys_gen TABLE: prints the C++ source of the table of test
// inputs a cmdline may change (weakens_input_keys_gen.h) from TABLE
// (tools/weakens_input_keys.txt), which the build writes to a file. Exit 0
// when it printed the source, 1 when the table is refused or cannot be read
// (the reason on standard error: the build fails with it), 2 for a wrong
// usage.
#include <fcntl.h>

#include <cstddef>
#include <span>
#include <string>
#include <string_view>
#include <vector>

#include "absl/status/status.h"
#include "absl/status/status_macros.h"
#include "absl/status/statusor.h"
#include "absl/strings/str_format.h"
#include "bedrock/fd.h"
#include "bedrock/span_of.h"
#include "bedrock/subprocess.h"
#include "bedrock/syscalls.h"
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
  // The one place argv gets a length (bedrock/span_of.h).
  std::span<char *> argv_span = dcfs::SpanOf(argv, static_cast<size_t>(argc));
  std::vector<std::string_view> args(argv_span.begin(), argv_span.end());
  constexpr size_t kArguments = 2;  // the program and the table
  if (args.size() != kArguments) {
    absl::FPrintF(stderr, "usage: weakens_input_keys_gen TABLE\n");
    return 2;
  }
  absl::StatusOr<std::string> source = SourceOf(std::string(args[1]));
  if (!source.ok()) {
    absl::FPrintF(stderr, "weakens_input_keys_gen: %s\n",
                  source.status().ToString());
    return 1;
  }
  absl::PrintF("%s", *source);
  return 0;
}
