// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
// A pressure_probe for tests of scripts/run-qemu.sh whose clock moves only
// when it is read: --now and --epoch answer the next line of the file
// FAKE_CLOCK_FILE names (the last line again once it is the only one left),
// as seconds with nine zeros after a point or as whole seconds. Every other
// mode is the real probe's, the program FAKE_CLOCK_PROBE names. So a test
// says what each reading of the clock is, and no real time decides it.
#include <unistd.h>

#include <cstddef>
#include <cstdio>
#include <fstream>
#include <optional>
#include <span>
#include <string>
#include <string_view>
#include <vector>

#include "absl/status/statusor.h"
#include "absl/strings/str_format.h"
#include "bedrock/span_of.h"
#include "test/qemu/environment.h"
#include "test/qemu/environment_of_this_process.h"

int main(int argc, char **argv) {
  absl::StatusOr<dcfs::Environment> environment =
      dcfs::EnvironmentOfThisProcess();
  if (!environment.ok()) return 1;
  std::optional<std::string> real = environment->Get("FAKE_CLOCK_PROBE");
  std::optional<std::string> path = environment->Get("FAKE_CLOCK_FILE");
  if (!real.has_value() || !path.has_value()) return 1;
  std::span<char *> args = dcfs::SpanOf(argv, static_cast<size_t>(argc));
  std::string_view mode = args.size() == 2 ? args[1] : "";
  if (mode != "--now" && mode != "--epoch") {
    args[0] = real->data();
    execv(real->c_str(), argv);
    return 1;
  }
  std::vector<std::string> readings;
  std::ifstream in(*path);
  for (std::string line; std::getline(in, line);) readings.push_back(line);
  if (readings.empty()) return 1;
  absl::PrintF("%s%s\n", readings.front(), mode == "--now" ? ".000000000" : "");
  if (readings.size() > 1) {
    std::ofstream out(*path);
    for (size_t i = 1; i < readings.size(); ++i) out << readings[i] << "\n";
  }
  return 0;
}
