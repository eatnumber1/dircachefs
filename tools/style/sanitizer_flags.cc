// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
#include "tools/style/sanitizer_flags.h"

#include <initializer_list>
#include <optional>
#include <string>
#include <string_view>
#include <vector>

#include "absl/algorithm/container.h"
#include "absl/base/no_destructor.h"
#include "absl/strings/ascii.h"
#include "absl/strings/str_cat.h"
#include "absl/strings/str_join.h"
#include "absl/strings/str_split.h"
#include "absl/strings/strip.h"
#include "re2/re2.h"

namespace dcfs {
namespace {

using Flags = std::vector<std::string>;

std::string Shown(const Flags &flags) {
  return absl::StrCat("[", absl::StrJoin(flags, ", "), "]");
}

// The text between the brackets of `NAME = [` or `NAME = {` in `bzl`, if the
// file defines NAME. The end is a line with the closing bracket alone, as
// buildifier writes it.
std::optional<std::string> Definition(std::string_view bzl,
                                      std::string_view name) {
  RE2 definition(absl::StrCat("(?ms)^", name, R"( = [\[{]\n(.*?)^[\]}]$)"));
  std::string body;
  if (!RE2::PartialMatch(bzl, definition, &body)) {
    return std::nullopt;
  }
  return body;
}

// The strings of a list, one a line.
Flags ListOf(std::string_view body) {
  static const absl::NoDestructor<RE2> kItem(R"re((?m)^\s*"([^"]*)",$)re");
  Flags flags;
  std::string flag;
  while (RE2::FindAndConsume(&body, *kItem, &flag)) {
    flags.push_back(flag);
  }
  return flags;
}

// The list at the key `config` of the table `body`.
Flags EntryOf(std::string_view body, std::string_view config) {
  RE2 entry(absl::StrCat("(?ms)^    \"", config, R"re(": \[\n(.*?)^    \])re"));
  std::string list;
  RE2::PartialMatch(body, entry, &list);
  return ListOf(list);
}

// The `build:<config>` lines of `bazelrc`, less that start.
std::vector<std::string_view> BuildFlags(std::string_view bazelrc,
                                         std::string_view config) {
  std::string prefix = absl::StrCat("build:", config, " ");
  std::vector<std::string_view> flags;
  for (std::string_view line : absl::StrSplit(bazelrc, '\n')) {
    if (absl::ConsumePrefix(&line, prefix)) {
      flags.push_back(absl::StripAsciiWhitespace(line));
    }
  }
  return flags;
}

// The values of the `--<option> VALUE` lines of `config`.
Flags OptionValues(std::string_view bazelrc, std::string_view config,
                   std::string_view option) {
  std::string prefix = absl::StrCat("--", option, " ");
  Flags values;
  for (std::string_view flag : BuildFlags(bazelrc, config)) {
    if (absl::ConsumePrefix(&flag, prefix)) {
      values.emplace_back(absl::StripAsciiWhitespace(flag));
    }
  }
  return values;
}

// What is wrong when the list named `where` of `file` is `have`, not the
// `--<option>` lines of `config`.
void CompareFlags(std::string_view file, std::string_view where,
                  const Flags &have, const Flags &want, std::string_view config,
                  std::string_view option, std::vector<std::string> &problems) {
  if (have != want) {
    problems.push_back(absl::StrCat(file, "'s ", where, " is ", Shown(have),
                                    ", but .bazelrc's build:", config, " --",
                                    option, " lines are ", Shown(want),
                                    "; fix: make that list in ", file,
                                    " equal those lines, in order"));
  }
}

std::string Undefined(std::string_view file, std::string_view name) {
  return absl::StrCat(file, " has no ", name, "; fix: define ", name, " there");
}

// The lines of `config` that are neither a --copt or a --linkopt nor among
// `reproduced`, which the transition of `file` would silently leave out.
void AppendUnreproduced(std::string_view file, std::string_view config,
                        std::string_view bazelrc,
                        std::initializer_list<std::string_view> reproduced,
                        std::vector<std::string> &problems) {
  for (std::string_view flag : BuildFlags(bazelrc, config)) {
    if (!flag.starts_with("--copt ") && !flag.starts_with("--linkopt ") &&
        !absl::c_linear_search(reproduced, flag)) {
      problems.push_back(absl::StrCat(
          config, ": ", file,
          " does not reproduce this line (add it to the transition and to "
          "tools/style/sanitizer_flags.cc): build:",
          config, " ", flag));
    }
  }
}

// The lines of another command than build that give msan or tsan a flag which
// the transition of `file` takes away.
void AppendOtherCommands(std::string_view file, std::string_view bazelrc,
                         std::vector<std::string> &problems) {
  // The transition takes away the lists of build:msan and build:tsan alone,
  // and the same flags of another command reach the helper as well.
  static const absl::NoDestructor<RE2> kOtherCommand(
      R"(\s*(\w+):(msan|tsan)\s+--(?:copt|linkopt|custom_malloc)\b.*)");
  for (std::string_view line : absl::StrSplit(bazelrc, '\n')) {
    std::string command;
    std::string config;
    if (RE2::FullMatch(line, *kOtherCommand, &command, &config) &&
        command != "build") {
      problems.push_back(absl::StrCat(
          config, ": only build:", config,
          " may set copts, linkopts or custom_malloc (", file,
          " strips those lists); fix: move this line to build:", config,
          " and the transition: ", line));
    }
  }
}

}  // namespace

std::vector<std::string> StyleFlagProblems(std::string_view style_checks_bzl,
                                           std::string_view bazelrc) {
  constexpr std::string_view kFile = "tools/style_checks.bzl";
  constexpr std::string_view kName = "_SANITIZER_COPTS";
  std::optional<std::string> table = Definition(style_checks_bzl, kName);
  if (!table.has_value()) {
    return {Undefined(kFile, kName)};
  }
  std::vector<std::string> problems;
  for (std::string_view config : {"asan", "ubsan", "msan", "tsan"}) {
    CompareFlags(kFile, absl::StrCat(kName, "[", config, "]"),
                 EntryOf(*table, config), OptionValues(bazelrc, config, "copt"),
                 config, "copt", problems);
  }
  return problems;
}

std::vector<std::string> SanitizedTransitionProblems(
    std::string_view sanitized_bzl, std::string_view bazelrc) {
  constexpr std::string_view kFile = "test/qemu/sanitized.bzl";
  struct Table {
    std::string_view name;
    std::string_view option;
  };
  constexpr Table kTables[] = {
      {.name = "SANITIZER_COPTS", .option = "copt"},
      {.name = "SANITIZER_LINKOPTS", .option = "linkopt"},
  };
  std::vector<std::string> problems;
  for (std::string_view config : {"asan", "ubsan"}) {
    std::string sanitizer =
        absl::StrCat("--@bedrock//tools/build_settings:sanitizer=", config);
    AppendUnreproduced(kFile, config, bazelrc, {"--strip=never", sanitizer},
                       problems);
  }
  for (const Table &table : kTables) {
    std::optional<std::string> body = Definition(sanitized_bzl, table.name);
    if (!body.has_value()) {
      problems.push_back(Undefined(kFile, table.name));
      continue;
    }
    for (std::string_view config : {"asan", "ubsan"}) {
      CompareFlags(kFile, absl::StrCat(table.name, "[", config, "]"),
                   EntryOf(*body, config),
                   OptionValues(bazelrc, config, table.option), config,
                   table.option, problems);
    }
  }
  return problems;
}

std::vector<std::string> UnsanitizedTransitionProblems(
    std::string_view unsanitized_bzl, std::string_view bazelrc) {
  constexpr std::string_view kFile = "test/qemu/unsanitized.bzl";
  constexpr std::string_view kConfigs[] = {"msan", "tsan"};
  struct Table {
    std::string_view name;
    std::string_view option;
  };
  constexpr Table kTables[] = {
      {.name = "_COPTS", .option = "copt"},
      {.name = "_LINKOPTS", .option = "linkopt"},
  };
  static const absl::NoDestructor<RE2> kReproduced(
      R"(--(?:copt |linkopt |custom_malloc=).*|--strip=never)");
  std::vector<std::string> problems;
  AppendOtherCommands(kFile, bazelrc, problems);
  for (std::string_view config : kConfigs) {
    std::string sanitizer =
        absl::StrCat("--@bedrock//tools/build_settings:sanitizer=", config);
    for (std::string_view flag : BuildFlags(bazelrc, config)) {
      if (flag != sanitizer && !RE2::FullMatch(flag, *kReproduced)) {
        problems.push_back(absl::StrCat(
            config, ": ", kFile,
            " does not reproduce this line (add it to the transition and to "
            "tools/style/sanitizer_flags.cc): build:",
            config, " ", flag));
      }
    }
  }
  for (const Table &table : kTables) {
    std::optional<std::string> body = Definition(unsanitized_bzl, table.name);
    if (!body.has_value()) {
      problems.push_back(Undefined(kFile, table.name));
      continue;
    }
    for (std::string_view config : kConfigs) {
      CompareFlags(kFile, absl::StrCat(table.name, "[", config, "]"),
                   EntryOf(*body, config),
                   OptionValues(bazelrc, config, table.option), config,
                   table.option, problems);
    }
  }
  return problems;
}

}  // namespace dcfs
