// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
// Indexes the published Tips of the Week (tips_index.h):
//
//   make_index INDEX_TSV TIPS_MD POST...
//
// writes the first two files from the posts. The exit code is 2 on an error.
#include <cstddef>
#include <cstdio>
#include <span>
#include <string>
#include <utility>
#include <vector>

#include "absl/base/nullability.h"
#include "absl/status/status.h"
#include "absl/status/status_macros.h"
#include "absl/strings/str_format.h"
#include "bedrock/span_of.h"
#include "bedrock/status.h"
#include "bedrock/testonly/files.h"
#include "third_party/abseil_tips/tips_index.h"

namespace {

constexpr int kError = 2;
// The two files to write come before the posts.
constexpr size_t kOutputs = 2;

absl::Status Run(std::span<const std::string> args) {
  if (args.size() <= kOutputs) {
    return dcfs::InvalidArgumentErrorBuilder()
           << "usage: make_index INDEX_TSV TIPS_MD POST...";
  }
  std::vector<dcfs::TipPost> posts;
  for (const std::string &path : args.subspan(kOutputs)) {
    ASSIGN_OR_RETURN(std::string text, dcfs::ReadFileToString(path));
    posts.push_back(
        {.name = path.substr(path.rfind('/') + 1), .text = std::move(text)});
  }
  ASSIGN_OR_RETURN(dcfs::TipsIndex tips, dcfs::IndexTips(std::move(posts)));
  RETURN_IF_ERROR(dcfs::WriteStringToFile(args[0], tips.index));
  return dcfs::WriteStringToFile(args[1], tips.text);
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
    absl::FPrintF(stderr, "make_index: %s\n", status.ToString());
    return kError;
  }
  return 0;
}
