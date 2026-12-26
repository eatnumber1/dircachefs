// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
// The filter of //tools:cc_toolchain_probe: ld.so's LD_DEBUG=libs output on
// standard input, the lines of every process but the probe's own shell
// commands on standard output, each library and program followed by its real
// path (toolchain_hermetic.h).
#include <iostream>
#include <iterator>
#include <string>
#include <string_view>

#include "absl/status/statusor.h"
#include "absl/strings/str_format.h"
#include "bedrock/syscalls.h"
#include "tools/toolchain_hermetic.h"

int main() {
  std::string text{std::istreambuf_iterator<char>(std::cin),
                   std::istreambuf_iterator<char>()};
  std::string filtered = dcfs::AddRealPaths(
      dcfs::FilterToolchainProcesses(text), [](std::string_view path) {
        absl::StatusOr<std::string> real = dcfs::syscalls::realpath(path);
        return real.ok() ? *real : std::string();
      });
  absl::PrintF("%s", filtered);
  return 0;
}
