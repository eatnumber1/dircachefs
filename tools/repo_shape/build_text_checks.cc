// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
#include "tools/repo_shape/build_text_checks.h"

#include <string_view>
#include <vector>

#include "absl/base/no_destructor.h"
#include "absl/strings/str_cat.h"
#include "checks/source_tree.h"
#include "groundrules/refusal.h"
#include "re2/re2.h"

namespace dcfs {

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

}  // namespace dcfs
