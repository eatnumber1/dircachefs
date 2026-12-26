// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
//
// Makes the modules of a proof with a setup (snapshot_text.h), for
// snapshot_proof.bzl:
//   prepare_module native MODULE OUTPUT
//   prepare_module proof MODULE OUTPUT SETUP DUMP... [OLD=NEW...]
// MODULE is llvm-dis's text, and SETUP the one that `native` had.
#include <cstddef>
#include <cstdio>
#include <span>
#include <string>
#include <string_view>
#include <vector>

#include "absl/base/nullability.h"
#include "absl/status/status.h"
#include "absl/status/status_macros.h"
#include "absl/strings/match.h"
#include "absl/strings/str_format.h"
#include "bedrock/span_of.h"
#include "bedrock/status.h"
#include "bedrock/testonly/files.h"
#include "tools/sqlite_proof/module_text.h"
#include "tools/sqlite_proof/snapshot_text.h"

namespace dcfs {
namespace {

// The arguments, after the program.
constexpr size_t kMode = 1;
constexpr size_t kModule = 2;
constexpr size_t kOutput = 3;
constexpr size_t kFirstText = 4;

absl::Status Prepare(std::span<const std::string> args) {
  if (args.size() < kFirstText) {
    return InvalidArgumentErrorBuilder()
           << "usage: prepare_module native|proof MODULE OUTPUT "
              "[SETUP DUMP... OLD=NEW...]";
  }
  std::vector<std::string> texts;
  std::vector<std::string_view> replacements;
  for (std::string_view arg : args.subspan(kFirstText)) {
    if (absl::StrContains(arg, '=')) {
      replacements.push_back(arg);
      continue;
    }
    ASSIGN_OR_RETURN(texts.emplace_back(), ReadFileToString(arg));
  }
  ASSIGN_OR_RETURN(std::string module, ReadFileToString(args[kModule]));
  ASSIGN_OR_RETURN(std::string text, TextForCrux(module));
  if (args[kMode] == "native") {
    ASSIGN_OR_RETURN(std::string native, NativeHalf(text));
    return WriteStringToFile(args[kOutput], native);
  }
  if (texts.empty()) return InvalidArgumentErrorBuilder() << "no SETUP";
  ASSIGN_OR_RETURN(std::string setup, TextForCrux(texts[0]));
  ASSIGN_OR_RETURN(
      std::string proof,
      ProofHalf(text, setup, std::span(texts).subspan(1), replacements));
  return WriteStringToFile(args[kOutput], proof);
}

}  // namespace
}  // namespace dcfs

int main(int argc, char *absl_nonnull *absl_nonnull argv) {
  std::span<char *absl_nonnull> args =
      dcfs::SpanOf(argv, static_cast<size_t>(argc));
  absl::Status prepared =
      dcfs::Prepare(std::vector<std::string>(args.begin(), args.end()));
  if (prepared.ok()) return 0;
  absl::FPrintF(stderr, "%s\n", prepared.ToString());
  return 1;
}
