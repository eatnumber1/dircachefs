// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
// The git of sbom_tool_test: `git ls-remote REPOSITORY REF PEELED` answers from
// $PINS that REF is at its pinned commit, or elsewhere if the repository's
// address ends in $MOVED.
#include <cstddef>
#include <span>
#include <string>
#include <string_view>
#include <vector>

#include "absl/base/nullability.h"
#include "absl/container/flat_hash_map.h"
#include "absl/status/status.h"
#include "absl/status/status_macros.h"
#include "absl/strings/str_cat.h"
#include "absl/strings/str_format.h"
#include "bedrock/environment.h"
#include "bedrock/span_of.h"
#include "bedrock/status.h"
#include "bedrock/testonly/files.h"
#include "tools/sbom/pins.h"

namespace {

absl::Status Answer(std::string_view repository, std::string_view ref) {
  absl::flat_hash_map<std::string, std::string> environment;
  ASSIGN_OR_RETURN(environment, dcfs::ReadEnvironment());
  ASSIGN_OR_RETURN(std::string json,
                   dcfs::ReadFileToString(environment["PINS"]));
  ASSIGN_OR_RETURN(dcfs::Pins pins, dcfs::ParsePins(json));
  std::string_view moved = environment["MOVED"];
  for (const auto *section : {&pins.shipped, &pins.toolchain_runtime}) {
    for (const auto &[name, pin] : *section) {
      if (pin.repo != repository) continue;
      if (ref != absl::StrCat("refs/tags/", pin.tag)) continue;
      bool is_moved = !moved.empty() && repository.ends_with(moved);
      absl::PrintF("%s\t%s\n", is_moved ? "0" : pin.commit, ref);
      return absl::OkStatus();
    }
  }
  return dcfs::NotFoundErrorBuilder() << repository << " " << ref;
}

}  // namespace

// The standard library throws only on allocation failure, which this tool does
// not handle (no catch: style 1.2).
// NOLINTNEXTLINE(bugprone-exception-escape): only std::bad_alloc can escape.
int main(int argc, char *absl_nonnull *absl_nonnull argv) {
  // The one place argv gets a length (bedrock/span_of.h).
  std::span<char *absl_nonnull> argv_span =
      dcfs::SpanOf(argv, static_cast<size_t>(argc));
  std::vector<std::string_view> args(argv_span.begin() + 1, argv_span.end());
  constexpr size_t kLsRemoteArguments = 4;
  absl::Status status =
      args.size() == kLsRemoteArguments && args[0] == "ls-remote"
          ? Answer(args[1], args[2])
          : dcfs::InvalidArgumentErrorBuilder() << "not ls-remote";
  if (!status.ok()) {
    absl::FPrintF(stderr, "fake git: %s\n", status.ToString());
    return 1;
  }
  return 0;
}
