// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
// Writes the endpoint JSON of the README's coverage badge
// (tools/badges/badge_json.h):
//
//   badge_json coverage --input GATE_OUTPUT --baseline COVERAGE_BASELINE
//
// and --out FILE, or standard output without it. On any error the exit code is
// 2 and nothing is written.
#include <cstddef>
#include <cstdio>
#include <optional>
#include <span>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

#include "absl/base/nullability.h"
#include "absl/status/status.h"
#include "absl/status/status_macros.h"
#include "absl/status/statusor.h"
#include "absl/strings/str_format.h"
#include "bedrock/span_of.h"
#include "bedrock/status.h"
#include "bedrock/testonly/files.h"
#include "tools/badges/badge_json.h"

namespace {

constexpr int kError = 2;

struct Arguments {
  std::string_view kind;
  // What the files named hold.
  std::optional<std::string> input;
  std::optional<std::string> baseline;
  std::string_view out;
};

absl::StatusOr<Arguments> ParseArguments(
    std::span<const std::string_view> args) {
  if (args.size() % 2 == 0) {
    return dcfs::InvalidArgumentErrorBuilder()
           << "usage: badge_json KIND --input FILE --baseline FILE "
              "[--out FILE]";
  }
  Arguments arguments = {.kind = args.front(),
                         .input = std::nullopt,
                         .baseline = std::nullopt,
                         .out = {}};
  for (size_t i = 1; i < args.size(); i += 2) {
    std::string_view flag = args[i];
    std::string_view path = args[i + 1];
    if (flag == "--out") {
      arguments.out = path;
      continue;
    }
    ASSIGN_OR_RETURN(std::string text, dcfs::ReadFileToString(path));
    if (flag == "--input") {
      arguments.input = std::move(text);
    } else if (flag == "--baseline") {
      arguments.baseline = std::move(text);
    } else {
      return dcfs::InvalidArgumentErrorBuilder() << "no such flag: " << flag;
    }
  }
  return arguments;
}

absl::StatusOr<dcfs::Badge> BadgeOf(const Arguments &arguments) {
  if (arguments.kind != "coverage") {
    return dcfs::InvalidArgumentErrorBuilder()
           << "no such badge: " << arguments.kind;
  }
  if (!arguments.input.has_value() || !arguments.baseline.has_value()) {
    return dcfs::InvalidArgumentErrorBuilder()
           << "coverage needs --input and --baseline";
  }
  return dcfs::CoverageBadge(*arguments.input, *arguments.baseline);
}

absl::Status Run(std::span<const std::string_view> args) {
  ASSIGN_OR_RETURN(Arguments arguments, ParseArguments(args));
  ASSIGN_OR_RETURN(dcfs::Badge badge, BadgeOf(arguments));
  std::string json = dcfs::EndpointJson(arguments.kind, badge);
  if (!arguments.out.empty()) {
    return dcfs::WriteStringToFile(arguments.out, json);
  }
  if (absl::PrintF("%s", json) < 0 || std::fflush(stdout) != 0) {
    return dcfs::InternalErrorBuilder() << "writing the badge failed";
  }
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
  std::vector<std::string_view> args(argv_span.begin() + 1, argv_span.end());
  absl::Status status = Run(args);
  if (!status.ok()) {
    absl::FPrintF(stderr, "badge_json: %s\n", status.ToString());
    return kError;
  }
  return 0;
}
