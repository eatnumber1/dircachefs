// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
#include "tools/weakens_input_keys_gen.h"

#include <cstddef>
#include <string>
#include <string_view>
#include <vector>

#include "absl/container/flat_hash_set.h"
#include "absl/status/status.h"
#include "absl/status/statusor.h"
#include "absl/strings/ascii.h"
#include "absl/strings/str_cat.h"
#include "absl/strings/str_split.h"

namespace dcfs {
namespace {

constexpr std::string_view kTable = "tools/weakens_input_keys.txt";
constexpr std::string_view kRule = "docs/rules/process/test-weakening.md";
constexpr size_t kFields = 3;  // key, direction, why

// Whether `key` is only letters, digits and `_` (a stripped line has no
// empty key: it would start with ` | `).
bool IsKey(std::string_view key) {
  return key.find_first_not_of(
             "abcdefghijklmnopqrstuvwxyzABCDEFGHIJKLMNOPQRSTUVWXYZ0123456789"
             "_") == std::string_view::npos;
}

absl::Status Refusal(int number, std::string_view what, std::string_view fix) {
  return absl::InvalidArgumentError(absl::StrCat(
      kTable, " line ", number, " ", what, "; fix: ", fix, "; see ", kRule));
}

}  // namespace

absl::StatusOr<std::string> GenerateInputKeys(std::string_view text) {
  std::string rows;
  absl::flat_hash_set<std::string> seen;
  int number = 0;
  for (std::string_view line : absl::StrSplit(text, '\n')) {
    ++number;
    line = absl::StripAsciiWhitespace(line);
    if (line.empty() || line.starts_with('#')) continue;
    std::vector<std::string_view> fields =
        absl::StrSplit(line, absl::MaxSplits(" | ", kFields - 1));
    if (fields.size() != kFields || !IsKey(fields[0])) {
      return Refusal(number, "is not `key | direction | why`",
                     "write the line as a key of letters, digits and `_`, "
                     "` | `, the direction `grows` or `gains`, ` | ` and "
                     "the reason");
    }
    if (fields[1] != "grows" && fields[1] != "gains") {
      return Refusal(number,
                     absl::StrCat("has the direction `", fields[1],
                                  "`, which is neither `grows` nor `gains`"),
                     "use `grows` for a number that may become larger, "
                     "`gains` for a comma-separated list that may gain "
                     "elements");
    }
    if (!seen.emplace(fields[0]).second) {
      return Refusal(
          number, absl::StrCat("names the key `", fields[0], "` a second time"),
          "keep one line for it");
    }
    absl::StrAppend(&rows, "    {\"", fields[0], "\", InputDirection::k",
                    fields[1] == "grows" ? "Grows" : "Gains", "},\n");
  }
  if (rows.empty()) {
    return Refusal(number, "ends a table with no key",
                   "list at least one key, or drop the table's reader");
  }
  return absl::StrCat(
      "// Generated from ", kTable,
      " by weakens_input_keys_gen: do not edit.\n"
      "#include \"tools/weakens_input_keys.h\"\n\n"
      "#include <span>\n\n"
      "namespace dcfs {\n"
      "namespace {\n\n"
      "constexpr InputKey kTable[] = {\n",
      rows,
      "};\n\n"
      "}  // namespace\n\n"
      "std::span<const InputKey> WeakensInputKeyTable() { return kTable; }\n\n"
      "}  // namespace dcfs\n");
}

}  // namespace dcfs
