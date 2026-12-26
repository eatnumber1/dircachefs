// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
#include "tools/osv_ignores.h"

#include <cstddef>
#include <string>
#include <string_view>
#include <vector>

#include "absl/base/no_destructor.h"
#include "absl/status/statusor.h"
#include "absl/strings/str_split.h"
#include "absl/time/civil_time.h"
#include "bedrock/status.h"
#include "re2/re2.h"

namespace dcfs {
namespace {

// Reads `line` into the last of `ignores`; false if it is none of the lines
// the header lists, or sets a key a second time, which TOML does not allow:
// the header line of another entry was forgotten.
bool ReadLine(std::string_view line, std::vector<OsvIgnore> &ignores) {
  static const absl::NoDestructor<RE2> kNothing(R"(\s*(#.*)?)");
  static const absl::NoDestructor<RE2> kEntry(
      R"(\s*\[\[IgnoredVulns\]\]\s*(#.*)?)");
  // A string with an escape in it does not match, and is refused.
  static const absl::NoDestructor<RE2> kText(
      R"re(\s*(id|reason)\s*=\s*"([^"\\]*)"\s*(?:#.*)?)re");
  static const absl::NoDestructor<RE2> kUntil(
      R"(\s*ignoreUntil\s*=\s*(\d{4}-\d{2}-\d{2})\s*(?:#.*)?)");
  if (RE2::FullMatch(line, *kNothing)) return true;
  if (RE2::FullMatch(line, *kEntry)) {
    ignores.emplace_back();
    return true;
  }
  if (ignores.empty()) return false;
  OsvIgnore &ignore = ignores.back();
  std::string key;
  std::string value;
  if (RE2::FullMatch(line, *kText, &key, &value)) {
    std::string &field = key == "id" ? ignore.id : ignore.reason;
    if (!field.empty()) return false;
    field = value;
    return true;
  }
  absl::CivilDay day;
  if (!RE2::FullMatch(line, *kUntil, &value) ||
      !absl::ParseCivilTime(value, &day)) {
    return false;
  }
  if (ignore.until.has_value()) return false;
  ignore.until = day;
  return true;
}

}  // namespace

absl::StatusOr<std::vector<OsvIgnore>> ParseOsvIgnores(
    std::string_view config) {
  std::vector<OsvIgnore> ignores;
  size_t number = 0;
  for (std::string_view line : absl::StrSplit(config, '\n')) {
    ++number;
    if (!ReadLine(line, ignores)) {
      return InvalidArgumentErrorBuilder()
             << "line " << number << " is not one this reads: " << line;
    }
  }
  return ignores;
}

}  // namespace dcfs
