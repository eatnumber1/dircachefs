// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
#include "test/qemu/gtest_filter_word.h"

#include <optional>
#include <string>
#include <string_view>

#include "absl/status/status.h"
#include "absl/status/statusor.h"
#include "absl/strings/ascii.h"
#include "absl/strings/escaping.h"
#include "absl/strings/match.h"
#include "absl/strings/str_cat.h"

namespace dcfs {
namespace {

// The characters of a gtest filter that the kernel command line carries
// as they are: a test name's (letters, digits, _ and the / of an instance
// name), the . between suite and case, and the : - * ? of the pattern.
bool CarriedByTheKernelLine(char c) {
  return absl::ascii_isalnum(static_cast<unsigned char>(c)) ||
         absl::StrContains("_./:-*?", c);
}

}  // namespace

absl::StatusOr<std::string> GuestFilterWord(
    std::optional<std::string_view> filter, bool script_guest) {
  if (!filter.has_value() || filter->empty()) return std::string();
  if (script_guest) {
    return absl::FailedPreconditionError(
        absl::StrCat("--test_filter=", *filter,
                     " is set, and a script guest has no test cases to "
                     "filter: run the target without --test_filter"));
  }
  for (char c : *filter) {
    if (!CarriedByTheKernelLine(c)) {
      return absl::InvalidArgumentError(absl::StrCat(
          "--test_filter=", *filter, " has the character '",
          absl::CHexEscape(std::string(1, c)),
          "', which the guest's kernel command line cannot carry: a filter "
          "may hold letters, digits and _ . / : - * ? only"));
    }
  }
  return absl::StrCat("GTEST_FILTER=", *filter);
}

}  // namespace dcfs
