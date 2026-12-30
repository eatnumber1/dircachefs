// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
#include "tools/repo_shape/build_text_checks.h"

#include <array>
#include <cstddef>
#include <string>
#include <string_view>
#include <vector>

#include "absl/base/no_destructor.h"
#include "absl/strings/ascii.h"
#include "absl/strings/str_cat.h"
#include "checks/source_tree.h"
#include "groundrules/refusal.h"
#include "re2/re2.h"

namespace dcfs {
namespace {

struct DirectLoadRule {
  std::string_view from_prefix;
  bool exact_from;
  std::string_view symbol;
  std::string_view macro_file;
  std::string_view macro_label;
};

constexpr std::array<DirectLoadRule, 4> kDirectLoadRules = {{
    {.from_prefix = "@rules_cc//",
     .exact_from = false,
     .symbol = "cc_test",
     .macro_file = "test/qemu/cc_test.bzl",
     .macro_label = "//test/qemu:cc_test.bzl"},
    {.from_prefix = "@bedrock//test/qemu:qemu_cc_test.bzl",
     .exact_from = true,
     .symbol = "qemu_cc_test",
     .macro_file = "test/qemu/qemu_cc_test.bzl",
     .macro_label = "//test/qemu:qemu_cc_test.bzl"},
    {.from_prefix = "@bedrock//test/qemu:wrapper_calls.bzl",
     .exact_from = true,
     .symbol = "wrapped_cc_test",
     .macro_file = "test/qemu/wrapper_calls.bzl",
     .macro_label = "//test/qemu:wrapper_calls.bzl"},
    {.from_prefix = "@bedrock//test/qemu:wrapper_calls.bzl",
     .exact_from = true,
     .symbol = "wrapped_qemu_cc_test",
     .macro_file = "test/qemu/wrapper_calls.bzl",
     .macro_label = "//test/qemu:wrapper_calls.bzl"},
}};

// Non-gtest binaries staying on plain @rules_cc cc_test:
// - test/non_root_module/BUILD.bazel: standalone non-gtest clang_libraries_test
//   in a separate Bazel module.
bool IsForbiddenLoad(const DirectLoadRule &rule, std::string_view path,
                     std::string_view from, std::string_view sym) {
  bool from_match = rule.exact_from ? from == rule.from_prefix
                                    : from.starts_with(rule.from_prefix);
  if (!from_match || sym != rule.symbol || path == rule.macro_file) {
    return false;
  }
  return !(rule.symbol == "cc_test" &&
           path == "test/non_root_module/BUILD.bazel");
}

void CheckLoad(std::string_view path, int line, std::string_view body,
               std::vector<Refusal> &refusals) {
  static const absl::NoDestructor<RE2> kQuoted(R"re([^"']*["']([^"']+)["'])re");
  std::string_view from;
  std::string_view sym;
  if (!RE2::Consume(&body, *kQuoted, &from)) return;
  while (RE2::Consume(&body, *kQuoted, &sym)) {
    for (const DirectLoadRule &rule : kDirectLoadRules) {
      if (!IsForbiddenLoad(rule, path, from, sym)) continue;
      refusals.emplace_back(
          Phrase::About(absl::StrCat(path, ":", line), "loads ", rule.symbol,
                        " directly from ", from),
          Phrase("load ", rule.symbol, " from ", rule.macro_label,
                 " so the descriptor-leak census is linked"),
          Rule("docs/rules/style/googletest.md"));
    }
  }
}

}  // namespace

std::vector<Refusal> NoAlpineLabels(const SourceTree &tree) {
  static const absl::NoDestructor<RE2> kAlpine(
      R"re(@alpine_|"alpine_|//third_party/alpine\b|\balpine_package\b)re"
      R"re(|alpinelinux\.org)re");
  std::vector<Refusal> refusals;
  for (const SourceFile &file : FilesOf(tree, [](std::string_view path) {
         return path == "MODULE.bazel" || path.ends_with(".bzl") ||
                BaseName(path) == "BUILD.bazel";
       })) {
    int number = 0;
    for (std::string_view line : TextLines(file.text)) {
      ++number;
      if (!RE2::PartialMatch(line, *kAlpine)) continue;
      refusals.emplace_back(
          Phrase::About(absl::StrCat(file.path, ":", number),
                        "names an Alpine repository or package"),
          Phrase("use the Debian tool (//test/env, //third_party/debian) or "
                 "our own kernel"),
          Rule("docs/plan/notes/F1338-guest-distro/plan-2026-12-15.md"));
    }
  }
  return refusals;
}

std::vector<Refusal> TestMacrosLinkCensus(const SourceTree &tree) {
  constexpr std::string_view kLoadPrefix = "load(";
  std::vector<Refusal> refusals;
  for (const SourceFile &file : FilesOf(tree, [](std::string_view path) {
         return path.ends_with(".bzl") || BaseName(path) == "BUILD.bazel";
       })) {
    int number = 0;
    int load_line = 0;
    bool in_load = false;
    std::string body;
    for (std::string_view line : TextLines(file.text)) {
      ++number;
      std::string_view code = line.substr(0, line.find('#'));
      if (!in_load) {
        std::string_view trimmed = absl::StripLeadingAsciiWhitespace(code);
        if (!trimmed.starts_with(kLoadPrefix)) continue;
        in_load = true;
        load_line = number;
        body.clear();
        code = trimmed.substr(kLoadPrefix.size());
      }
      size_t close = code.find(')');
      if (close == std::string_view::npos) {
        absl::StrAppend(&body, code, "\n");
        continue;
      }
      absl::StrAppend(&body, code.substr(0, close));
      CheckLoad(file.path, load_line, body, refusals);
      in_load = false;
    }
  }
  return refusals;
}

}  // namespace dcfs
