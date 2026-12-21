// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
#include "dcfs/testonly/trace_names.h"

#include <string>
#include <string_view>

#include "absl/strings/ascii.h"
#include "absl/strings/match.h"
#include "absl/strings/str_format.h"

namespace dcfs {

std::string SafeTraceName(std::string_view text, std::string_view keep) {
  std::string out;
  for (char c : text) {
    auto byte = static_cast<unsigned char>(c);
    if (absl::ascii_isalnum(byte) || c == '.' || c == '-' ||
        absl::StrContains(keep, c)) {
      out.push_back(c);
    } else {
      absl::StrAppendFormat(&out, "_%02x", byte);
    }
  }
  return out;
}

}  // namespace dcfs
