// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
// The account command that this program is run as (guest/sibylfs_accounts.h).
#include <cstddef>
#include <cstdio>
#include <span>
#include <string>
#include <string_view>
#include <vector>

#include "absl/status/status.h"
#include "absl/strings/str_format.h"
#include "bedrock/span_of.h"
#include "test/qemu/guest/sibylfs_accounts.h"

int main(int argc, char *argv[]) {
  std::span<char *> given = dcfs::SpanOf(argv, static_cast<size_t>(argc));
  std::vector<std::string> args(given.begin(), given.end());
  if (!args.empty()) {
    // The name without the directories of its path.
    std::string_view path = args[0];
    args[0] = std::string(path.substr(path.rfind('/') + 1));
  }
  absl::Status status = dcfs::RunAccountCommand(args);
  if (status.ok()) return 0;
  absl::FPrintF(stderr, "%s\n", status.ToString());
  return 1;
}
