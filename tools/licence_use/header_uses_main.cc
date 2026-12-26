// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
// The rows of one source (header_uses.h), compiled as the build does:
//   header_uses OUTPUT COMPILER SOURCE FLAG...
// COMPILER is the build's own, by which Clang finds its built-in headers and
// its configuration file beside it. A source that includes no header under the
// LGPL is only preprocessed.
#include <cstddef>
#include <memory>
#include <span>
#include <string>
#include <string_view>
#include <system_error>
#include <utility>
#include <vector>

#include "absl/algorithm/container.h"
#include "absl/base/nullability.h"
#include "absl/strings/match.h"
#include "clang/Basic/FileManager.h"
#include "clang/Basic/FileSystemOptions.h"
#include "clang/Frontend/FrontendAction.h"
#include "clang/Tooling/Tooling.h"
#include "dcfs/span_of.h"
#include "llvm/ADT/IntrusiveRefCntPtr.h"
#include "llvm/Support/raw_ostream.h"
#include "tools/licence_use/header_uses.h"

namespace {

// Whether the source at the end of `command` was read.
bool Run(const std::vector<std::string> &command,
         absl_nonnull std::unique_ptr<clang::FrontendAction> action) {
  llvm::IntrusiveRefCntPtr<clang::FileManager> files(
      new clang::FileManager(clang::FileSystemOptions()));
  return clang::tooling::ToolInvocation(command, std::move(action), files.get())
      .run();
}

}  // namespace

// The standard library throws only on allocation failure, which this tool does
// not handle (no catch: style 1.2).
// NOLINTNEXTLINE(bugprone-exception-escape): only std::bad_alloc can escape.
int main(int argc, char *absl_nonnull *absl_nonnull argv) {
  // The one place argv gets a length (dcfs/span_of.h).
  std::span<char *> argv_span = dcfs::SpanOf(argv, static_cast<size_t>(argc));
  std::vector<std::string> arguments(argv_span.begin() + 1, argv_span.end());
  constexpr size_t kBeforeFlags = 3;
  if (arguments.size() < kBeforeFlags) {
    llvm::errs() << "usage: header_uses OUTPUT COMPILER SOURCE FLAG...\n";
    return 2;
  }
  const std::string &output_path = arguments[0];
  const std::string &source = arguments[2];
  std::vector<std::string> command = {arguments[1], "--driver-mode=g++"};
  command.insert(command.end(), arguments.begin() + kBeforeFlags,
                 arguments.end());
  // The warnings are the build's business; what does not parse is an error.
  command.insert(command.end(), {"-w", "-fsyntax-only", source});

  dcfs::HeaderUseRows rows;
  bool read = Run(command, dcfs::NoticedHeadersAction(rows));
  if (read && absl::c_any_of(rows, [](std::string_view row) {
        return absl::StartsWith(row, "includes | lgpl | ");
      })) {
    read = Run(command, dcfs::HeaderUsesAction(rows));
  }
  if (!read) {
    llvm::errs() << "header_uses: cannot read " << source << "\n";
    return 1;
  }
  std::error_code error;
  llvm::raw_fd_ostream output(output_path, error);
  if (!error) {
    for (const std::string &row : rows) output << row << "\n";
    output.close();
    error = output.error();
  }
  if (error) {
    llvm::errs() << "header_uses: " << output_path << ": " << error.message()
                 << "\n";
    return 1;
  }
  return 0;
}
