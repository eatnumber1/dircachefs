// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
#include "third_party/linux/need_fragment.h"

#include <algorithm>
#include <cstddef>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

#include "absl/container/btree_map.h"
#include "absl/status/status.h"
#include "absl/status/status_macros.h"
#include "absl/status/statusor.h"
#include "absl/strings/ascii.h"
#include "absl/strings/str_cat.h"
#include "absl/strings/str_split.h"
#include "absl/strings/strip.h"
#include "bedrock/status.h"

namespace dcfs {
namespace {

constexpr std::string_view kPrefix = "CONFIG_";
constexpr std::string_view kNotAnOption = "not a kernel option";
constexpr std::string_view kBaseline = "baseline";
// A row of the table has `need | options | source`.
constexpr size_t kRowFields = 3;

bool IsOptionName(std::string_view name) {
  if (!name.starts_with(kPrefix) || name.size() == kPrefix.size()) {
    return false;
  }
  return std::ranges::all_of(name.substr(kPrefix.size()), [](char c) {
    auto byte = static_cast<unsigned char>(c);
    return absl::ascii_isupper(byte) || absl::ascii_isdigit(byte) || c == '_';
  });
}

// `CONFIG_X=y` or `CONFIG_X=m`; `where` names the row or file in an error.
absl::StatusOr<NeedFragmentSetting> ParseSetting(std::string_view token,
                                                 std::string_view where) {
  size_t equals = token.find('=');
  if (equals == std::string_view::npos || equals + 2 != token.size() ||
      (token.back() != 'y' && token.back() != 'm') ||
      !IsOptionName(token.substr(0, equals))) {
    return InvalidArgumentErrorBuilder()
           << where << ": \"" << token << "\" is not CONFIG_[A-Z0-9_]+=y or =m";
  }
  return NeedFragmentSetting{.name = std::string(token.substr(0, equals)),
                             .value = token.back()};
}

// The lines of `text` that are neither empty nor comments, stripped.
std::vector<std::string_view> DataLines(std::string_view text) {
  std::vector<std::string_view> lines;
  for (std::string_view line : absl::StrSplit(text, '\n')) {
    line = absl::StripAsciiWhitespace(line);
    if (!line.empty() && !line.starts_with('#')) lines.push_back(line);
  }
  return lines;
}

// The value each option of `config` has at its last line: `# CONFIG_X is not
// set` is "n" and overrides an earlier `CONFIG_X=y`, as merge_config.sh has it.
absl::btree_map<std::string, std::string> ConfigValues(
    std::string_view config) {
  absl::btree_map<std::string, std::string> have;
  for (std::string_view line : absl::StrSplit(config, '\n')) {
    std::string_view unset = line;
    if (absl::ConsumePrefix(&unset, "# ") &&
        absl::ConsumeSuffix(&unset, " is not set") &&
        unset.starts_with(kPrefix)) {
      have[std::string(unset)] = "n";
      continue;
    }
    size_t equals = line.find('=');
    if (line.starts_with(kPrefix) && equals != std::string_view::npos) {
      have[std::string(line.substr(0, equals))] =
          std::string(line.substr(equals + 1));
    }
  }
  return have;
}

// The sources' options sorted by name, each once; an option two sources give
// different values is an error.
absl::StatusOr<std::vector<NeedFragmentSetting>> Merge(
    const std::vector<const std::vector<NeedFragmentSetting> *> &sources) {
  absl::btree_map<std::string, char> merged;
  for (const std::vector<NeedFragmentSetting> *settings : sources) {
    for (const NeedFragmentSetting &setting : *settings) {
      auto [at, added] = merged.emplace(setting.name, setting.value);
      if (added || at->second == setting.value) continue;
      return InvalidArgumentErrorBuilder()
             << setting.name << " is =" << at->second << " in one source"
             << " and =" << setting.value << " in another";
    }
  }
  std::vector<NeedFragmentSetting> out;
  for (const auto &[name, value] : merged) {
    out.push_back({.name = name, .value = value});
  }
  return out;
}

// The settings of the options field of `need`'s row: either `not a kernel
// option: <reason>`, which has none, or single-space separated tokens, sorted
// and each option once.
absl::StatusOr<std::vector<NeedFragmentSetting>> ParseOptions(
    const std::string &need, std::string_view options) {
  std::vector<NeedFragmentSetting> settings;
  if (options.starts_with(kNotAnOption)) {
    options.remove_prefix(kNotAnOption.size());
    if (!absl::ConsumePrefix(&options, ":") ||
        absl::StripAsciiWhitespace(options).empty()) {
      return InvalidArgumentErrorBuilder()
             << "need " << need
             << " is not a kernel option and gives no reason: write `not a "
                "kernel option: <reason>`";
    }
    return settings;
  }
  std::string_view last;
  for (std::string_view token : absl::StrSplit(options, ' ')) {
    ASSIGN_OR_RETURN(NeedFragmentSetting setting,
                     ParseSetting(token, absl::StrCat("need ", need)));
    if (token < last) {
      return InvalidArgumentErrorBuilder()
             << "need " << need << ": " << token
             << " is out of order: sort the options";
    }
    last = token;
    if (std::ranges::any_of(settings, [&](const NeedFragmentSetting &have) {
          return have.name == setting.name;
        })) {
      return InvalidArgumentErrorBuilder()
             << "need " << need << " lists " << setting.name << " twice";
    }
    settings.push_back(std::move(setting));
  }
  return settings;
}

// An error unless the table has a baseline row and no other row lists an
// option the baseline has.
absl::Status CheckAgainstBaseline(const NeedFragmentTable &table) {
  auto baseline = table.find(kBaseline);
  if (baseline == table.end()) {
    return InvalidArgumentErrorBuilder() << "the table has no baseline row";
  }
  for (const auto &[need, settings] : table) {
    if (need == kBaseline) continue;
    for (const NeedFragmentSetting &setting : settings) {
      if (std::ranges::any_of(baseline->second,
                              [&](const NeedFragmentSetting &base) {
                                return base.name == setting.name;
                              })) {
        return InvalidArgumentErrorBuilder()
               << "need " << need << " lists " << setting.name
               << ", which baseline has";
      }
    }
  }
  return absl::OkStatus();
}

}  // namespace

absl::StatusOr<NeedFragmentTable> ParseNeedFragmentTable(
    std::string_view text) {
  NeedFragmentTable table;
  std::string_view previous;
  for (std::string_view line : DataLines(text)) {
    std::vector<std::string_view> fields = absl::StrSplit(line, '|');
    if (fields.size() != kRowFields) {
      return InvalidArgumentErrorBuilder()
             << "row \"" << line << "\" does not have three fields";
    }
    std::string need(absl::StripAsciiWhitespace(fields[0]));
    std::string_view options = absl::StripAsciiWhitespace(fields[1]);
    if (need.empty()) {
      return InvalidArgumentErrorBuilder()
             << "row \"" << line << "\" has no need";
    }
    if (options.empty() || absl::StripAsciiWhitespace(fields[2]).empty()) {
      return InvalidArgumentErrorBuilder()
             << "need " << need << " has no options or no source";
    }
    if (line < previous) {
      return InvalidArgumentErrorBuilder()
             << "need " << need << " is out of order: sort the rows";
    }
    previous = line;
    ASSIGN_OR_RETURN(std::vector<NeedFragmentSetting> settings,
                     ParseOptions(need, options));
    if (!table.emplace(need, std::move(settings)).second) {
      return InvalidArgumentErrorBuilder()
             << "need " << need << " has two rows";
    }
  }
  RETURN_IF_ERROR(CheckAgainstBaseline(table));
  return table;
}

absl::StatusOr<std::vector<std::string>> ParseNeedList(std::string_view text) {
  std::vector<std::string> needs;
  for (std::string_view line : DataLines(text)) {
    needs.emplace_back(
        absl::StripAsciiWhitespace(line.substr(0, line.find('|'))));
  }
  return needs;
}

absl::StatusOr<std::vector<NeedFragmentSetting>> ParseNeedRunner(
    std::string_view text) {
  std::vector<NeedFragmentSetting> settings;
  for (std::string_view line : DataLines(text)) {
    ASSIGN_OR_RETURN(NeedFragmentSetting setting, ParseSetting(line, "runner"));
    settings.push_back(std::move(setting));
  }
  return settings;
}

absl::StatusOr<std::vector<NeedFragmentSetting>> NeedFragmentExpected(
    const NeedFragmentTable &table, const std::vector<std::string> &provides,
    const std::vector<NeedFragmentSetting> &runner,
    const std::vector<std::string> &gone) {
  auto baseline = table.find(kBaseline);
  if (baseline == table.end()) {
    return NotFoundErrorBuilder() << "the table has no baseline row";
  }
  std::vector<const std::vector<NeedFragmentSetting> *> sources = {
      &baseline->second, &runner};
  for (const std::string &need : provides) {
    if (need == kBaseline) {
      return InvalidArgumentErrorBuilder()
             << "baseline is part of every kernel, not a need to provide";
    }
    auto row = table.find(need);
    if (row == table.end()) {
      return NotFoundErrorBuilder()
             << "need " << need << " has no row in the table";
    }
    sources.push_back(&row->second);
  }
  ASSIGN_OR_RETURN(std::vector<NeedFragmentSetting> merged, Merge(sources));
  for (const std::string &name : gone) {
    size_t before = merged.size();
    std::erase_if(merged, [&](const NeedFragmentSetting &setting) {
      return setting.name == name;
    });
    if (merged.size() == before) {
      return InvalidArgumentErrorBuilder()
             << name << " is listed as gone, and no source lists it";
    }
  }
  return merged;
}

std::string NeedFragment(const std::vector<NeedFragmentSetting> &settings) {
  std::string out =
      "# Generated by third_party/linux:need_fragment from the baseline and "
      "the\n# needs of test/qemu/need_kernel_config.txt, and the runner.\n";
  for (const NeedFragmentSetting &setting : settings) {
    absl::StrAppend(&out, setting.name, "=", std::string(1, setting.value),
                    "\n");
  }
  return out;
}

std::vector<std::string> CheckNeedFragment(
    const std::vector<NeedFragmentSetting> &settings, std::string_view config) {
  absl::btree_map<std::string, std::string> have = ConfigValues(config);
  std::vector<std::string> findings;
  for (const NeedFragmentSetting &setting : settings) {
    auto found = have.find(setting.name);
    std::string value = found == have.end() ? "" : found->second;
    bool good = value == "y" || (setting.value == 'm' && value == "m");
    if (good) continue;
    findings.push_back(absl::StrCat(
        setting.name, ": wanted =", std::string(1, setting.value), ", ",
        found == have.end() ? "not in the config (missing, or not set)"
                            : absl::StrCat("the config has =", value)));
  }
  return findings;
}

}  // namespace dcfs
