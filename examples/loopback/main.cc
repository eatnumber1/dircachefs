// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
// loopback SOURCE MOUNTPOINT: serves SOURCE at MOUNTPOINT, in the foreground.

#include <cstddef>
#include <cstdio>
#include <cstdlib>
#include <span>

#include "absl/status/status.h"
#include "absl/strings/str_format.h"
#include "bedrock/span_of.h"
#include "examples/loopback/loopback.h"

int main(int argc, char *argv[]) {
  std::span<char *> args = dcfs::SpanOf(argv, static_cast<size_t>(argc));
  constexpr size_t kArgs = 3;
  if (args.size() != kArgs) {
    absl::FPrintF(stderr, "usage: loopback SOURCE MOUNTPOINT\n");
    return EXIT_FAILURE;
  }
  if (absl::Status served = loopback::Serve(args[1], args[2]); !served.ok()) {
    absl::FPrintF(stderr, "loopback: %v\n", served);
    return EXIT_FAILURE;
  }
  return EXIT_SUCCESS;
}
