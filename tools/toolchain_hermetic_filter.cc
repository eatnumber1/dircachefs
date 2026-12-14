// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
// The filter of //tools:cc_toolchain_probe: ld.so's LD_DEBUG=libs output on
// standard input, the lines of every process but the probe's own shell
// commands on standard output (toolchain_hermetic.h).
#include <iostream>
#include <iterator>
#include <string>

#include "tools/toolchain_hermetic.h"

int main() {
  std::string text{std::istreambuf_iterator<char>(std::cin),
                   std::istreambuf_iterator<char>()};
  std::cout << dcfs::toolchain::FilterToolchainProcesses(text);
  return 0;
}
