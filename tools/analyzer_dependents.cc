// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
#include "tools/analyzer_dependents.h"

#include <cstddef>
#include <span>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

#include "absl/status/statusor.h"
#include "absl/strings/ascii.h"
#include "absl/strings/match.h"
#include "absl/strings/str_cat.h"
#include "absl/strings/str_join.h"
#include "absl/strings/str_split.h"

namespace dcfs {
namespace {

// Adds the targets one round printed, as --output=label_kind does
// (`cc_library rule //x:y`, `generated file //x:y.txt`): each to `followed`,
// and each but a generated file to `named`.
void AddDependents(std::string_view printed, std::vector<std::string> *followed,
                   std::vector<std::string> *named) {
  for (std::string_view line :
       absl::StrSplit(printed, '\n', absl::SkipWhitespace())) {
    line = absl::StripAsciiWhitespace(line);
    std::string label(line.substr(line.rfind(' ') + 1));
    if (!absl::StartsWith(line, "generated file ")) named->push_back(label);
    followed->push_back(std::move(label));
  }
}

}  // namespace

std::string UntaggedDependentsQuery(std::span<const std::string> found) {
  std::string tagged = absl::StrCat("attr(tags, '", kAnalyzerTag, "', //...)");
  std::string set = found.empty()
                        ? tagged
                        : absl::StrCat("(", tagged, " + set(",
                                       absl::StrJoin(found, " "), "))");
  return absl::StrCat("rdeps(//..., ", set, ", 1) except ", set,
                      " except kind('genquery|style_findings', //...)"
                      " except attr(tags, 'manual', "
                      "kind('test_suite', //...))");
}

absl::StatusOr<std::vector<std::string>> FindUntaggedDependents(
    BazelQuery query) {
  std::vector<std::string> followed;
  std::vector<std::string> named;
  size_t before = 0;
  do {
    before = followed.size();
    std::vector<std::string> arguments = {
        "query", UntaggedDependentsQuery(followed), "--output=label_kind"};
    absl::StatusOr<std::string> printed = query(arguments);
    if (!printed.ok()) return printed.status();
    AddDependents(*printed, &followed, &named);
  } while (followed.size() != before);
  return named;
}

std::string UntaggedDependentsProblem(std::span<const std::string> named) {
  return absl::StrCat("untagged targets depend on a ", kAnalyzerTag,
                      " target (//third_party/llvm:static_analyzer): ",
                      absl::StrJoin(named, " "));
}

std::string_view UntaggedDependentsFix() {
  return "tag them llvm_static_analyzer (tools/ci_test_driver.cc "
         "kStaticAnalyzerTag), or drop their dependency on "
         "//third_party/llvm:static_analyzer";
}

}  // namespace dcfs
