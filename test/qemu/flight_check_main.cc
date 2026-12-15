// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
#include "test/qemu/flight_check_main.h"

#include <filesystem>
#include <fstream>
#include <ios>
#include <iterator>
#include <optional>
#include <span>
#include <string>
#include <string_view>

#include "absl/status/status.h"
#include "absl/status/statusor.h"
#include "absl/strings/str_cat.h"
#include "absl/strings/str_format.h"
#include "absl/strings/strip.h"

namespace dcfs::testonly {
namespace {

// The text of a decode or check failure, which is itself what the verdict
// says (its code adds nothing to a line a person reads).
std::string_view StatusToString(const absl::Status &status) {
  return status.message();
}

constexpr int kUsageError = 2;

// The arguments of a well-formed call: the program, the mode and the log.
constexpr int kWellFormedArgc = 3;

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

int RunFlightCheck(std::string_view program,
                   std::span<const std::string_view> args,
                   FlightFileCheck check) {
  bool well_formed = args.size() == kWellFormedArgc;
  bool qemu_args = well_formed && args[1] == "--qemu-args";
  bool check_mode = well_formed && args[1] == "--check";
  std::filesystem::path log = well_formed ? args[2] : "";
  std::optional<std::string> name = BootFileName(log.filename().string());
  if ((!qemu_args && !check_mode) || !name.has_value()) {
    absl::FPrintF(stderr, "usage: %s --qemu-args LOG | --check LOG\n", program);
    return kUsageError;
  }
  std::string file = (log.parent_path() / *name).string();
  if (qemu_args) {
    absl::PrintF(
        "-device virtio-serial-device -chardev file,id=flight,path=%s "
        "-device virtconsole,chardev=flight\n",
        file);
    return 0;
  }
  std::ifstream in(file, std::ios::binary);
  if (!in) {
    absl::FPrintF(stderr, "%s: cannot open %s\n", program, file);
    return 1;
  }
  std::string got((std::istreambuf_iterator<char>(in)),
                  std::istreambuf_iterator<char>());
  absl::StatusOr<std::string> verdict = check(got);
  if (!verdict.ok()) {
    absl::FPrintF(
        stderr, "%s\n",
        absl::StrCat(program, ": ", StatusToString(verdict.status())));
    return 1;
  }
  absl::PrintF("%s: %s\n", program, *verdict);
  return 0;
}

}  // namespace dcfs::testonly
