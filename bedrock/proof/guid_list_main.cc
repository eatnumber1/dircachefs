// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
//
// Copies the module INPUT to OUTPUT with its GUID list hidden from crux-llvm
// (guid_list.h).
#include <cstddef>
#include <span>
#include <string>
#include <utility>

#include "absl/base/nullability.h"
#include "absl/status/status.h"
#include "absl/status/statusor.h"
#include "absl/strings/str_format.h"
#include "bedrock/proof/guid_list.h"
#include "bedrock/span_of.h"
#include "bedrock/testonly/files.h"

namespace {

constexpr size_t kArguments = 3;  // the program, INPUT, OUTPUT
constexpr size_t kInput = 1;
constexpr size_t kOutput = 2;
constexpr int kUsage = 2;

}  // namespace

int main(int argc, char *absl_nonnull *absl_nonnull argv) {
  std::span<char *absl_nonnull> args =
      bedrock::SpanOf(argv, static_cast<size_t>(argc));
  if (args.size() != kArguments) {
    absl::FPrintF(stderr, "usage: guid_list_main INPUT OUTPUT\n");
    return kUsage;
  }
  absl::StatusOr<std::string> module = bedrock::ReadFileToString(args[kInput]);
  if (module.ok()) module = bedrock::HideGuidList(*std::move(module));
  if (!module.ok()) {
    absl::FPrintF(stderr, "%s: %s\n", args[kInput], module.status().ToString());
    return 1;
  }
  absl::Status written = bedrock::WriteStringToFile(args[kOutput], *module);
  if (!written.ok()) {
    absl::FPrintF(stderr, "%s\n", written.ToString());
    return 1;
  }
  return 0;
}
