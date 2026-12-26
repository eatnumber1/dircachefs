// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
// Prints AGENTS.md as its template and the rule files make it
// (tools/agents_md.h):
//
//   agents_md TEMPLATE FILE...
//   agents_md check PAGE TEMPLATE FILE...
//
// `check` prints nothing, and fails unless the file PAGE is that page.
#include <fcntl.h>

#include <span>
#include <string>
#include <string_view>
#include <vector>

#include "absl/base/nullability.h"
#include "absl/container/btree_map.h"
#include "absl/flags/parse.h"
#include "absl/status/status.h"
#include "absl/status/status_macros.h"
#include "absl/status/statusor.h"
#include "absl/strings/str_format.h"
#include "bedrock/fd.h"
#include "bedrock/status.h"
#include "bedrock/subprocess.h"
#include "bedrock/syscalls.h"
#include "tools/agents_md.h"

namespace {

absl::StatusOr<std::string> ReadFile(std::string_view path) {
  ASSIGN_OR_RETURN(dcfs::FileDescriptor fd,
                   dcfs::syscalls::open(path, O_RDONLY));
  return dcfs::ReadAll(fd);
}

absl::StatusOr<std::string> Page(std::span<const std::string> arguments) {
  if (arguments.empty()) {
    return dcfs::InvalidArgumentErrorBuilder()
           << "usage: agents_md [check PAGE] TEMPLATE FILE...";
  }
  ASSIGN_OR_RETURN(std::string template_text, ReadFile(arguments[0]));
  absl::btree_map<std::string, std::string> files;
  for (const std::string &path : arguments.subspan(1)) {
    ASSIGN_OR_RETURN(files[path], ReadFile(path));
  }
  return dcfs::AgentsPage(template_text, files);
}

// Whether the file at `path` holds `page`.
absl::Status CheckCurrent(const std::string &path, std::string_view page) {
  ASSIGN_OR_RETURN(std::string current, ReadFile(path));
  if (current == page) return absl::OkStatus();
  return dcfs::FailedPreconditionErrorBuilder()
         << path << " is not the page its template and the rule files make; "
         << "fix: change the rule file or docs/rules/_agents.md, then write "
         << "what `bazel-bin/tools/agents_md docs/rules/_agents.md "
         << "$(git ls-files ':(glob)docs/rules/*/[!_]*.md')` prints to "
         << path;
}

absl::Status Run(std::span<const std::string> arguments) {
  if (arguments.size() > 1 && arguments[0] == "check") {
    ASSIGN_OR_RETURN(std::string page, Page(arguments.subspan(2)));
    return CheckCurrent(arguments[1], page);
  }
  ASSIGN_OR_RETURN(std::string page, Page(arguments));
  absl::PrintF("%s", page);
  return absl::OkStatus();
}

}  // namespace

// The standard library throws only on allocation failure, which this tool does
// not handle (no catch: style 1.2).
// NOLINTNEXTLINE(bugprone-exception-escape): only std::bad_alloc can escape.
int main(int argc, char *absl_nonnull *absl_nonnull argv) {
  std::vector<std::string> arguments;
  for (std::string_view argument : absl::ParseCommandLine(argc, argv)) {
    arguments.emplace_back(argument);
  }
  absl::Status status = Run(std::span<const std::string>(arguments).subspan(1));
  if (!status.ok()) {
    absl::FPrintF(stderr, "agents_md: %s\n", status.ToString());
    return 1;
  }
  return 0;
}
