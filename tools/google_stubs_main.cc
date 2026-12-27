// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
// Writes the stubs of the pinned Google style guides (tools/google_stubs.h),
// and the pages made from all the rule files:
//
//   bazel run //tools:google_stubs -- --write | --check [--root=DIR]
//
// DIR is the checkout, by default the one `bazel run` was called in. The BUILD
// file adds the paths of the guides and of the shared rule files. --check
// changes nothing. The exit code is 1 if the table is wrong or --check finds a
// stub that is not current, and 2 if the tool could not do its work.
#include <cstddef>
#include <cstdio>
#include <span>
#include <string>
#include <string_view>
#include <vector>

#include "absl/base/nullability.h"
#include "absl/status/status.h"
#include "absl/status/status_macros.h"
#include "absl/status/statusor.h"
#include "absl/strings/match.h"
#include "absl/strings/str_cat.h"
#include "absl/strings/str_format.h"
#include "bedrock/span_of.h"
#include "bedrock/syscalls.h"
#include "tools/google_stubs.h"
#include "tools/rule_tree.h"
#include "tools/rules_gen.h"
#include "tools/write_or_check.h"

namespace {

constexpr int kRefused = 1;
constexpr int kNoVerdict = 2;

// Makes the stubs of `root` and its pages current. `files` is its tree.
absl::Status Write(const std::string &root, const dcfs::FileTexts &stubs,
                   dcfs::FileTexts files) {
  for (const dcfs::StalePage &stub : dcfs::StaleGoogleStubs(stubs, files)) {
    std::string path = absl::StrCat(root, "/", stub.path);
    if (stub.orphan) {
      RETURN_IF_ERROR(dcfs::syscalls::unlink(path));
      files.erase(stub.path);
      continue;
    }
    files[stub.path] = stubs.at(stub.path);
    RETURN_IF_ERROR(dcfs::WriteTextFile(path, files[stub.path]));
  }
  // A rule file that is wrong is for rules_gen to report.
  if (!dcfs::ReadRules(files).problems.empty()) return absl::OkStatus();
  return dcfs::WriteStaleRulePages(root, files);
}

absl::StatusOr<int> Run(const std::vector<std::string_view> &args) {
  ASSIGN_OR_RETURN(dcfs::WriteOrCheck mode, dcfs::ParseWriteOrCheck(args));
  dcfs::FileTexts guides;
  std::vector<std::string> shared_rules;
  for (const std::string &path : mode.arguments) {
    if (absl::StrContains(path, "docs/rules/")) {
      shared_rules.push_back(path);
      continue;
    }
    ASSIGN_OR_RETURN(guides[path.substr(path.rfind('/') + 1)],
                     dcfs::ReadTextFile(path));
  }
  ASSIGN_OR_RETURN(std::string table, dcfs::ReadTextFile(absl::StrCat(
                                          mode.root, "/", dcfs::kStubTable)));
  dcfs::GoogleStubs made = dcfs::MakeGoogleStubs(guides, table);
  for (const std::string &problem : made.problems) {
    absl::PrintF("%s\n", problem);
  }
  if (!made.problems.empty()) return kRefused;

  ASSIGN_OR_RETURN(dcfs::FileTexts files, dcfs::ReadRuleTree(mode.root));
  RETURN_IF_ERROR(dcfs::AddSharedRules(shared_rules, files));
  if (mode.write) {
    RETURN_IF_ERROR(Write(mode.root, made.stubs, files));
    return 0;
  }
  std::vector<dcfs::StalePage> stale =
      dcfs::StaleGoogleStubs(made.stubs, files);
  for (const dcfs::StalePage &stub : stale) {
    absl::PrintF(
        "%s: %s; fix: tools/bazel run //tools:google_stubs -- --write\n",
        stub.path, stub.reason);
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
    absl::FPrintF(stderr, "google_stubs: %s\n", exit_code.status().ToString());
    return kNoVerdict;
  }
  return *exit_code;
}
