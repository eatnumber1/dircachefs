// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
#include "test/qemu/kernel_warning.h"

#include <cstddef>
#include <string_view>

#include "absl/algorithm/container.h"
#include "absl/strings/ascii.h"
#include "absl/strings/match.h"
#include "absl/strings/strip.h"

namespace dcfs {
namespace {

// "FILE:LINE": something, a colon and digits.
bool IsFileAndLine(std::string_view token) {
  std::size_t colon = token.rfind(':');
  if (colon == std::string_view::npos || colon == 0) return false;
  std::string_view line = token.substr(colon + 1);
  return !line.empty() && absl::c_all_of(line, absl::ascii_isdigit);
}

}  // namespace

bool StartsWithKernelWarning(std::string_view text) {
  if (!absl::ConsumePrefix(&text, "WARNING: ")) return false;
  if (absl::StartsWith(text, "CPU: ")) return true;
  std::size_t space = text.find(' ');
  if (space != std::string_view::npos && IsFileAndLine(text.substr(0, space))) {
    text.remove_prefix(space + 1);
  }
  if (!absl::ConsumePrefix(&text, "at ")) return false;
  constexpr std::string_view kCpu = ", CPU#";
  std::size_t cpu = text.find(kCpu);
  if (cpu == std::string_view::npos) return false;
  text.remove_prefix(cpu + kCpu.size());
  std::size_t digits = 0;
  while (digits < text.size() &&
         absl::ascii_isdigit(static_cast<unsigned char>(text[digits]))) {
    ++digits;
  }
  return digits != 0 && text.substr(digits).starts_with(": ");
}

}  // namespace dcfs
