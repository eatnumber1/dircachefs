// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
// Writes the pages made from the rule files (tools/rules_gen.h):
//
//   bazel run //tools:rules_gen -- --write | --check [--root=DIR]
//
// DIR is the checkout, by default the one `bazel run` was called in. The BUILD
// file adds the paths of the shared rule files. --check
// changes nothing. The exit code is 1 if a rule file is wrong or --check finds
// a page that is not current, and 2 if the tool could not do its work.
#include <cstddef>
#include <cstdio>
#include <span>
#include <string>
#include <string_view>
#include <vector>

#include "absl/base/nullability.h"
#include "absl/status/status_macros.h"
#include "absl/status/statusor.h"
#include "absl/strings/str_format.h"
#include "bedrock/span_of.h"
#include "tools/rule_tree.h"
#include "tools/rules_gen.h"
#include "tools/write_or_check.h"

namespace {

constexpr int kRefused = 1;
constexpr int kNoVerdict = 2;

absl::StatusOr<int> Run(const std::vector<std::string_view> &args) {
  ASSIGN_OR_RETURN(dcfs::WriteOrCheck mode, dcfs::ParseWriteOrCheck(args));
  ASSIGN_OR_RETURN(dcfs::FileTexts files, dcfs::ReadRuleTree(mode.root));
  RETURN_IF_ERROR(dcfs::AddSharedRules(mode.arguments, files));
  dcfs::RulesRead read = dcfs::ReadRules(files);
  for (const std::string &problem : read.problems) {
    absl::PrintF("%s\n", problem);
  }
  if (!read.problems.empty()) return kRefused;
  if (mode.write) {
    RETURN_IF_ERROR(dcfs::WriteStaleRulePages(mode.root, files));
    return 0;
  }
  std::vector<dcfs::StalePage> stale = dcfs::StaleRulePages(files);
  for (const dcfs::StalePage &page : stale) {
    absl::PrintF(
        "%s: %s; fix: move any text of its own to the rule file, then run "
        "`tools/bazel run //tools:rules_gen -- --write`; see "
        "docs/rules/style/markdown-style.md\n",
        page.path, page.reason);
  }
  return stale.empty() ? 0 : kRefused;
}

}  // namespace

// The standard library throws only on allocation failure, which this tool does
// not handle (no catch: style 1.2).
// NOLINTNEXTLINE(bugprone-exception-escape): only std::bad_alloc can escape.
int main(int argc, char *absl_nonnull *absl_nonnull argv) {
  std::span<char *absl_nonnull> arguments =
      dcfs::SpanOf(argv, static_cast<size_t>(argc));
  absl::StatusOr<int> exit_code = Run({arguments.begin() + 1, arguments.end()});
  if (!exit_code.ok()) {
    absl::FPrintF(stderr, "rules_gen: %s\n", exit_code.status().ToString());
    return kNoVerdict;
  }
  return *exit_code;
}
