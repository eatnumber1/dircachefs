// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
// Prints where the time of each profile went (tools/ci_profile.h), one markdown
// table per profile, named after its file:
//
//   ci_profile PROFILE.json[.gz]...
//
// The exit code is 2 when an argument is missing or a profile cannot be read,
// which standard error names; the tables of the others are printed all the
// same.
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
#include "absl/strings/str_join.h"
#include "absl/strings/strip.h"
#include "bedrock/span_of.h"
#include "bedrock/testonly/files.h"
#include "test/qemu/gzip_unpacked_size.h"
#include "tools/ci_profile.h"

namespace {

constexpr int kError = 2;

absl::StatusOr<std::string> TableOf(std::string_view path) {
  ASSIGN_OR_RETURN(std::string profile, dcfs::ReadFileToString(path));
  std::string_view name = path.substr(path.rfind('/') + 1);
  if (absl::ConsumeSuffix(&name, ".gz")) {
    ASSIGN_OR_RETURN(profile, dcfs::MarginGunzip(profile));
  }
  ASSIGN_OR_RETURN(dcfs::ProfileSummary summary,
                   dcfs::SummarizeProfile(profile));
  return dcfs::ProfileTable(absl::StripSuffix(name, ".json"), summary);
}

}  // namespace

// The standard library throws only on allocation failure, which this tool does
// not handle (no catch: style 1.2).
// NOLINTNEXTLINE(bugprone-exception-escape): only std::bad_alloc can escape.
int main(int argc, char *absl_nonnull *absl_nonnull argv) {
  // The one place argv gets a length (bedrock/span_of.h).
  std::span<char *absl_nonnull> argv_span =
      dcfs::SpanOf(argv, static_cast<size_t>(argc));
  std::vector<std::string_view> paths(argv_span.begin() + 1, argv_span.end());
  if (paths.empty()) {
    absl::FPrintF(stderr, "usage: ci_profile PROFILE.json[.gz]...\n");
    return kError;
  }
  int exit_code = 0;
  std::vector<std::string> tables;
  for (std::string_view path : paths) {
    absl::StatusOr<std::string> table = TableOf(path);
    if (table.ok()) {
      tables.push_back(*table);
      continue;
    }
    absl::FPrintF(stderr, "ci_profile: %s: %s\n", path,
                  table.status().ToString());
    exit_code = kError;
  }
  if (absl::PrintF("%s", absl::StrJoin(tables, "\n")) < 0 ||
      std::fflush(stdout) != 0) {
    absl::FPrintF(stderr, "ci_profile: writing the tables failed\n");
    return kError;
  }
  return exit_code;
}
