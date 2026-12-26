// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
// Writes to OUT the configuration clang-tidy runs the matchers with
// (tools/style/query_files.h), of .clang-tidy, tools/raw_syscalls_names.txt
// and the matcher files:
//
//   tidy_config_maker OUT CLANG_TIDY LIBC_NAMES QUERY...
#include <cstddef>
#include <cstdio>
#include <span>
#include <string>
#include <string_view>
#include <vector>

#include "absl/base/nullability.h"
#include "absl/status/status.h"
#include "absl/status/status_macros.h"
#include "absl/strings/str_format.h"
#include "absl/strings/strip.h"
#include "bedrock/span_of.h"
#include "bedrock/status.h"
#include "bedrock/testonly/files.h"
#include "tools/style/query_files.h"

namespace {

// The arguments before the matcher files.
constexpr size_t kBeforeQueries = 3;

absl::Status Run(std::span<const std::string> args) {
  if (args.size() <= kBeforeQueries) {
    return dcfs::InvalidArgumentErrorBuilder()
           << "usage: tidy_config_maker OUT CLANG_TIDY LIBC_NAMES QUERY...";
  }
  ASSIGN_OR_RETURN(std::string tidy, dcfs::ReadFileToString(args[1]));
  ASSIGN_OR_RETURN(std::string libc_names, dcfs::ReadFileToString(args[2]));
  dcfs::QueryFiles queries;
  for (const std::string &path : args.subspan(kBeforeQueries)) {
    std::string_view name = path;
    name.remove_prefix(name.rfind('/') + 1);
    ASSIGN_OR_RETURN(queries[std::string(absl::StripSuffix(name, ".query"))],
                     dcfs::ReadFileToString(path));
  }
  ASSIGN_OR_RETURN(std::string config,
                   dcfs::TidyConfig(tidy, queries, libc_names));
  return dcfs::WriteStringToFile(args[0], config);
}

}  // namespace

// The standard library throws only on allocation failure, which this tool does
// not handle (no catch: style 1.2).
// NOLINTNEXTLINE(bugprone-exception-escape): only std::bad_alloc can escape.
int main(int argc, char *absl_nonnull *absl_nonnull argv) {
  // The one place argv gets a length (bedrock/span_of.h).
  std::span<char *absl_nonnull> argv_span =
      dcfs::SpanOf(argv, static_cast<size_t>(argc));
  std::vector<std::string> args(argv_span.begin() + 1, argv_span.end());
  if (absl::Status status = Run(args); !status.ok()) {
    absl::FPrintF(stderr, "tidy_config_maker: %s\n", status.ToString());
    return 1;
  }
  return 0;
}
