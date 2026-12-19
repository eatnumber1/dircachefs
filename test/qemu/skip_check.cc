// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
#include "test/qemu/skip_check.h"

#include <cstddef>
#include <cstdint>
#include <optional>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

#include "absl/algorithm/container.h"
#include "absl/strings/numbers.h"
#include "absl/strings/str_cat.h"
#include "absl/strings/str_split.h"
#include "absl/strings/strip.h"

namespace dcfs {

std::string PlainLine(std::string_view line) {
  std::string plain;
  for (size_t i = 0; i < line.size(); ++i) {
    if (line[i] == '\x1b' && i + 1 < line.size() && line[i + 1] == '[') {
      // A control sequence ends at its first byte from '@' to '~'.
      size_t end = i + 2;
      while (end < line.size() && (line[end] < '@' || line[end] > '~')) ++end;
      if (end < line.size()) {
        i = end;
        continue;
      }
    }
    if (line[i] != '\r') plain.push_back(line[i]);
  }
  return plain;
}

std::optional<SkippedName> SkippedCheck(std::string_view line) {
  constexpr std::string_view kGtest = "[  SKIPPED ] ";
  if (absl::ConsumePrefix(&line, kGtest)) {
    size_t space = line.find(' ');
    std::string_view name = line.substr(0, space);
    uint32_t count = 0;
    if (name.empty() || absl::SimpleAtoi(name, &count)) return std::nullopt;
    std::string reason = space == std::string_view::npos
                             ? ""
                             : std::string(line.substr(space + 1));
    return std::make_pair(std::string(name), reason);
  }
  if (!absl::ConsumePrefix(&line, "TEST ")) return std::nullopt;
  size_t space = line.find(' ');
  std::string_view after =
      space == std::string_view::npos ? "" : line.substr(space);
  if (!absl::ConsumePrefix(&after, " SKIP")) return std::nullopt;
  if (!after.empty() && after[0] != ' ') return std::nullopt;
  return std::make_pair(std::string(line.substr(0, space)),
                        std::string(absl::StripPrefix(after, " ")));
}

std::string_view RanCase(std::string_view line) {
  return absl::ConsumePrefix(&line, "[ RUN      ] ") ? line : "";
}

namespace {

// Whether `name` is this run's case: in a sharded run, one that started here.
bool IsOurs(bool sharded, const std::vector<std::string> &ran,
            const std::string &name) {
  return !sharded || absl::c_linear_search(ran, name);
}

// Adds a problem for each name `seen` skipped that neither list gives.
void AddUnlisted(const SkipReport &seen,
                 const std::vector<std::string> &expected,
                 const std::vector<std::string> &may_pass,
                 SkipComparison *result) {
  std::vector<std::string> reported;
  for (const auto &[name, reason] : seen) {
    if (absl::c_linear_search(expected, name) ||
        absl::c_linear_search(may_pass, name) ||
        absl::c_linear_search(reported, name)) {
      continue;
    }
    reported.push_back(name);
    result->problems.push_back(
        absl::StrCat("skipped but not in expected_skips: ", name, " ", reason));
  }
}

// Adds a problem for each expected name that did not skip here.
void AddMissing(const SkipReport &seen,
                const std::vector<std::string> &expected, bool sharded,
                const std::vector<std::string> &ran, SkipComparison *result) {
  for (const std::string &name : expected) {
    if (absl::c_any_of(seen, [&](const auto &s) { return s.first == name; }) ||
        !IsOurs(sharded, ran, name)) {
      continue;
    }
    result->problems.push_back(
        absl::StrCat("in expected_skips but not skipped: ", name));
  }
}

// Adds a note for each may-pass name of this run that was not skipped.
void AddMayPass(const SkipReport &seen,
                const std::vector<std::string> &may_pass, bool sharded,
                const std::vector<std::string> &ran, SkipComparison *result) {
  for (const std::string &name : may_pass) {
    if (IsOurs(sharded, ran, name) &&
        absl::c_none_of(seen, [&](const auto &s) { return s.first == name; })) {
      result->notes.push_back(
          absl::StrCat("listed as may pass, and did not skip: ", name));
    }
  }
}

}  // namespace

SkipComparison CompareSkips(bool sharded, std::string_view list,
                            const SkipReport &seen,
                            const std::vector<std::string> &ran) {
  std::vector<std::string> expected;
  std::vector<std::string> may_pass;  // "?NAME": may skip or pass
  for (std::string_view name : absl::StrSplit(list, ',', absl::SkipEmpty())) {
    if (absl::ConsumePrefix(&name, "?")) {
      may_pass.emplace_back(name);
    } else {
      expected.emplace_back(name);
    }
  }
  SkipComparison result;
  AddUnlisted(seen, expected, may_pass, &result);
  AddMissing(seen, expected, sharded, ran, &result);
  AddMayPass(seen, may_pass, sharded, ran, &result);
  return result;
}

}  // namespace dcfs
