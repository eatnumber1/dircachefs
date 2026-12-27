// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
// The Bazel and the nice(1) of bazel_script_test: it prints the two variables
// of Bazelisk and its arguments, one a line. As `curl -o FILE` it writes the
// text "not Bazelisk" to FILE.
#include <cstddef>
#include <span>
#include <string_view>
#include <vector>

#include "absl/algorithm/container.h"
#include "absl/base/nullability.h"
#include "absl/status/status.h"
#include "absl/strings/match.h"
#include "absl/strings/str_format.h"
#include "bedrock/environment.h"
#include "bedrock/span_of.h"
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
