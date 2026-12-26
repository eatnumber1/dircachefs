// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
// The loopback file system's program (examples/loopback/mount_request.h has
// its command lines).

#include <cstddef>
#include <cstdio>
#include <cstdlib>
#include <span>
#include <string_view>
#include <vector>

#include "absl/status/status.h"
#include "absl/status/status_macros.h"
#include "absl/strings/str_format.h"
#include "bedrock/span_of.h"
#include "examples/loopback/loopback.h"
#include "examples/loopback/mount_request.h"

namespace {

absl::Status Run(std::span<const std::string_view> args) {
  ASSIGN_OR_RETURN(loopback::MountRequest request,
                   loopback::ParseCommandLine(args));
  return loopback::Serve(request);
}

}  // namespace

int main(int argc, char *argv[]) {
  std::span<char *> words = bedrock::SpanOf(argv, static_cast<size_t>(argc));
  std::vector<std::string_view> args(words.begin(), words.end());
  if (absl::Status served = Run(args); !served.ok()) {
    absl::FPrintF(stderr, "loopback: %v\n", served);
    return EXIT_FAILURE;
  }
  return EXIT_SUCCESS;
}
