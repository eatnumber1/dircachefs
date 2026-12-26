// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
// Prints the configuration clang-tidy runs the matchers with
// (tools/style/query_files.h), of .clang-tidy, tools/raw_syscalls_names.txt
// and the matcher files:
//
//   tidy_config_maker CLANG_TIDY LIBC_NAMES QUERY...
//
// No testonly: every C++ target depends on it through the lint.
#include <fcntl.h>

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
#include "absl/strings/str_format.h"
#include "absl/strings/strip.h"
#include "bedrock/fd.h"
#include "bedrock/span_of.h"
#include "bedrock/status.h"
#include "bedrock/subprocess.h"
#include "bedrock/syscalls.h"
#include "tools/style/query_files.h"

namespace {

// The arguments before the matcher files.
constexpr size_t kBeforeQueries = 2;

absl::StatusOr<std::string> ReadFile(std::string_view path) {
  ASSIGN_OR_RETURN(dcfs::FileDescriptor fd,
                   dcfs::syscalls::open(path, O_RDONLY));
  return dcfs::ReadAll(fd);
}

absl::Status Run(std::span<const std::string> args) {
  if (args.size() <= kBeforeQueries) {
    return dcfs::InvalidArgumentErrorBuilder()
           << "usage: tidy_config_maker CLANG_TIDY LIBC_NAMES QUERY...";
  }
  ASSIGN_OR_RETURN(std::string tidy, ReadFile(args[0]));
  ASSIGN_OR_RETURN(std::string libc_names, ReadFile(args[1]));
  dcfs::QueryFiles queries;
  for (const std::string &path : args.subspan(kBeforeQueries)) {
    std::string_view name = path;
    name.remove_prefix(name.rfind('/') + 1);
    ASSIGN_OR_RETURN(queries[std::string(absl::StripSuffix(name, ".query"))],
                     ReadFile(path));
  }
  ASSIGN_OR_RETURN(std::string config,
                   dcfs::TidyConfig(tidy, queries, libc_names));
  absl::PrintF("%s", config);
  return absl::OkStatus();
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
