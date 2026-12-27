// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
//
// Judges the output of one crux-llvm run, by verdict.h: the arguments are the
// mode, the file, and for `found` what the disproved check must name.
#include <cstddef>
#include <span>
#include <string>
#include <string_view>

#include "absl/base/nullability.h"
#include "absl/status/statusor.h"
#include "absl/strings/str_format.h"
#include "bedrock/proof/verdict.h"
#include "bedrock/span_of.h"
#include "bedrock/testonly/files.h"

namespace {

constexpr size_t kWithoutWhat = 3;  // the program, the mode, the file
constexpr size_t kWithWhat = 4;
constexpr size_t kMode = 1;
constexpr size_t kFile = 2;
constexpr size_t kWhat = 3;
constexpr int kUsage = 2;

}  // namespace

int main(int argc, char *absl_nonnull *absl_nonnull argv) {
  std::span<char *absl_nonnull> args =
      bedrock::SpanOf(argv, static_cast<size_t>(argc));
  if (args.size() != kWithoutWhat && args.size() != kWithWhat) {
    absl::PrintF(
        "usage: verdict_main valid|merged|empty|found|keep CRUX_OUTPUT "
        "[WHAT]\n");
    return kUsage;
  }
  absl::StatusOr<std::string> text = bedrock::ReadFileToString(args[kFile]);
  if (!text.ok()) {
    absl::PrintF("%s\n", text.status().ToString());
    return kUsage;
  }
  if (std::string_view(args[kMode]) == "keep") {
    // The lines the verdict reads, for crux_run's output of a canary that
    // prints its whole memory (crux.bzl).
    absl::PrintF("%s",
                 bedrock::KeepScanned(*text, args.size() == kWithWhat
                                                 ? std::string_view(args[kWhat])
                                                 : ""));
    return 0;
  }
  bedrock::Verdict verdict = bedrock::Judge(
      args[kMode], *text,
      args.size() == kWithWhat ? std::string_view(args[kWhat]) : "");
  absl::PrintF("%s\n", verdict.report);
  return verdict.green ? 0 : 1;
}
