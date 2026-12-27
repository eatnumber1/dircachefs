// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
// The Bazel and the nice(1) of bazel_script_test: it prints the two variables
// of Bazelisk and its arguments, one a line, and whether its descriptor 7 is
// open. It adds a line of its arguments to the file $LAUNCH_LOG. It ends with
// 8, as an interrupted Bazel does, if $LAUNCH_INTERRUPTED is not empty. As
// `curl -o FILE` it writes the text "not Bazelisk" to FILE.
#include <cstddef>
#include <span>
#include <string>
#include <string_view>
#include <vector>

#include "absl/algorithm/container.h"
#include "absl/base/nullability.h"
#include "absl/status/status.h"
#include "absl/status/status_macros.h"
#include "absl/strings/match.h"
#include "absl/strings/str_cat.h"
#include "absl/strings/str_format.h"
#include "absl/strings/str_join.h"
#include "bedrock/environment.h"
#include "bedrock/span_of.h"
#include "bedrock/status.h"
#include "bedrock/syscalls.h"
#include "bedrock/testonly/files.h"

namespace dcfs {
namespace {

absl::Status Run(std::string_view program,
                 const std::vector<std::string_view> &args) {
  if (absl::EndsWith(program, "curl")) {
    auto file = absl::c_find(args, "-o");
    return WriteStringToFile(*(file + 1), "not Bazelisk");
  }
  // An error ends the program with its message.
  auto environment = *ReadEnvironment();
  absl::PrintF("BAZEL_REAL=%s\n", environment["BAZEL_REAL"]);
  absl::PrintF("BAZELISK_SKIP_WRAPPER=%s\n",
               environment["BAZELISK_SKIP_WRAPPER"]);
  for (std::string_view arg : args) absl::PrintF("%s\n", arg);
  absl::PrintF("BAZEL has descriptor 7: %d\n",
               syscalls::readlink("/proc/self/fd/7").ok());
  if (const std::string &log = environment["LAUNCH_LOG"]; !log.empty()) {
    // The test makes the file.
    std::string before = *ReadFileToString(log);
    RETURN_IF_ERROR(WriteStringToFile(
        log, absl::StrCat(before, absl::StrJoin(args, " "), "\n")));
  }
  if (!environment["LAUNCH_INTERRUPTED"].empty()) {
    return ResourceExhaustedErrorBuilder() << "its code is 8";
  }
  return absl::OkStatus();
}

}  // namespace
}  // namespace dcfs

// The standard library throws only on allocation failure, which this tool does
// not handle (no catch: style 1.2).
// NOLINTNEXTLINE(bugprone-exception-escape): only std::bad_alloc can escape.
int main(int argc, char *absl_nonnull *absl_nonnull argv) {
  // The one place argv gets a length (bedrock/span_of.h).
  std::span<char *absl_nonnull> words =
      dcfs::SpanOf(argv, static_cast<size_t>(argc));
  // 0 for OK.
  return dcfs::Run(words[0], {words.begin() + 1, words.end()}).raw_code();
}
