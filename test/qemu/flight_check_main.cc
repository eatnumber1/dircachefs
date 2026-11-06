// SPDX-License-Identifier: MIT
#include "test/qemu/flight_check_main.h"

#include <cstdio>
#include <filesystem>
#include <fstream>
#include <iterator>
#include <optional>
#include <string>
#include <string_view>

#include "absl/status/statusor.h"
#include "absl/strings/str_cat.h"
#include "absl/strings/strip.h"

namespace dcfs::testonly {
namespace {

constexpr int kUsageError = 2;

// The file name of the boot named `log_name`, or nullopt for a name with no
// stem.
std::optional<std::string> BootFileName(std::string_view log_name) {
  if (log_name == "serial.log") {
    return "flight.raw";
  }
  absl::ConsumeSuffix(&log_name, ".log");
  std::string stem(log_name);
  for (char &c : stem) {
    bool safe = (c >= 'A' && c <= 'Z') || (c >= 'a' && c <= 'z') ||
                (c >= '0' && c <= '9') || c == '_' || c == '.' || c == '-';
    if (!safe) {
      c = '_';
    }
  }
  if (stem.empty() || stem == "." || stem == "..") {
    return std::nullopt;
  }
  return absl::StrCat("flight-", stem, ".raw");
}

}  // namespace

int RunFlightCheck(std::string_view program, int argc, char **argv,
                   FlightFileCheck check) {
  bool qemu_args = argc == 3 && std::string_view(argv[1]) == "--qemu-args";
  bool check_mode = argc == 3 && std::string_view(argv[1]) == "--check";
  std::filesystem::path log = argc == 3 ? argv[2] : "";
  std::optional<std::string> name = BootFileName(log.filename().string());
  if ((!qemu_args && !check_mode) || !name.has_value()) {
    std::fprintf(stderr, "usage: %s --qemu-args LOG | --check LOG\n",
                 std::string(program).c_str());
    return kUsageError;
  }
  std::string file = (log.parent_path() / *name).string();
  if (qemu_args) {
    std::printf(
        "-device virtio-serial-device -chardev file,id=flight,path=%s "
        "-device virtconsole,chardev=flight\n",
        file.c_str());
    return 0;
  }
  std::ifstream in(file, std::ios::binary);
  if (!in) {
    std::fprintf(stderr, "%s: cannot open %s\n", std::string(program).c_str(),
                 file.c_str());
    return 1;
  }
  const std::string got((std::istreambuf_iterator<char>(in)),
                        std::istreambuf_iterator<char>());
  absl::StatusOr<std::string> verdict = check(got);
  if (!verdict.ok()) {
    std::fprintf(stderr, "%s: %s\n", std::string(program).c_str(),
                 std::string(verdict.status().message()).c_str());
    return 1;
  }
  std::printf("%s: %s\n", std::string(program).c_str(), verdict->c_str());
  return 0;
}

}  // namespace dcfs::testonly
