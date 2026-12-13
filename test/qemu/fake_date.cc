// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
// A stand-in for date(1) for tests of scripts/run-qemu.sh's time limit
// (run_qemu_limit_test): a clock that moves only when it is read. Each call
// prints the seconds in the file FAKE_DATE_FILE names (0 if there is none),
// as `+%s` or, asked for `+%s.%N`, with nine zeros after a point (it refuses
// any other form), and then
// puts the clock FAKE_DATE_STEP seconds on. So a test says how much time
// each reading of the clock costs, and no real time decides what it sees.
#include <cstdio>
#include <cstdlib>
#include <string_view>

int main(int argc, char **argv) {
  const char *path = std::getenv("FAKE_DATE_FILE");
  const char *step = std::getenv("FAKE_DATE_STEP");
  if (path == nullptr || step == nullptr) return 1;
  long long now = 0;
  if (FILE *in = std::fopen(path, "r")) {
    const bool read = std::fscanf(in, "%lld", &now) == 1;
    std::fclose(in);
    if (!read) return 1;  // not a clock this program wrote
  }
  // The two forms run-qemu.sh asks for; any other would get a wrong answer.
  const std::string_view format = argc == 2 ? argv[1] : "";
  if (format != "+%s" && format != "+%s.%N") return 1;
  const bool nanoseconds = format == "+%s.%N";
  std::printf(nanoseconds ? "%lld.000000000\n" : "%lld\n", now);
  FILE *out = std::fopen(path, "w");
  if (out == nullptr) return 1;
  std::fprintf(out, "%lld\n", now + std::atoll(step));
  std::fclose(out);
  return 0;
}
