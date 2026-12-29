// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
#include "tools/shipped_binaries.h"

#include <span>
#include <string>
#include <string_view>
#include <vector>

#include "absl/base/no_destructor.h"
#include "absl/container/btree_set.h"
#include "absl/strings/str_cat.h"
#include "re2/re2.h"

namespace dcfs {

std::vector<std::string> ShippedBinaries(std::string_view path,
                                         std::string_view text) {
  static const absl::NoDestructor<RE2> kBinary(
      R"re((?ms)^cc_binary\(\n(.*?)^\)$)re");
  static const absl::NoDestructor<RE2> kName(
      R"re((?m)^\s+name = "([^"]+)",\s*$)re");
  static const absl::NoDestructor<RE2> kTestOnly(
      R"re((?m)^\s+testonly = (?:1|True),\s*$)re");
  std::string_view package = path.substr(0, path.rfind('/'));
  if (package.size() == path.size()) package = "";
  std::vector<std::string> binaries;
  std::string_view body;
  while (RE2::FindAndConsume(&text, *kBinary, &body)) {
    if (RE2::PartialMatch(body, *kTestOnly)) continue;
    std::string_view name;
    RE2::PartialMatch(body, *kName, &name);
    binaries.push_back(absl::StrCat("//", package, ":", name));
  }
  return binaries;
}

std::vector<std::string> ShippedListProblems(
    std::span<const std::string> listed, std::span<const std::string> shipped) {
  absl::btree_set<std::string> in_list(listed.begin(), listed.end());
  std::vector<std::string> problems;
  for (const std::string &label : shipped) {
    if (in_list.erase(label) > 0) continue;
    problems.push_back(absl::StrCat(
        label,
        ": a shipped binary that SHIPPED_BINARIES lacks; fix: add it to the "
        "list in tools/BUILD.bazel"));
  }
  for (std::string_view label : in_list) {
    problems.push_back(absl::StrCat(
        label,
        ": in SHIPPED_BINARIES and no cc_binary that is not testonly; fix: "
        "remove it from the list in tools/BUILD.bazel"));
  }
  return problems;
}

}  // namespace dcfs
