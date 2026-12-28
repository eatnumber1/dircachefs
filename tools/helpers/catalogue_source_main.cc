// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
// Writes to OUT the C++ source of catalogue.h for the helpers in the FILEs that
// declared_helpers wrote. A header that two targets have is in the catalogue
// with the first of them:
//
//   catalogue_source OUT FILE...
#include <algorithm>
#include <cstddef>
#include <cstdio>
#include <span>
#include <string>
#include <string_view>
#include <tuple>
#include <vector>

#include "absl/algorithm/container.h"
#include "absl/base/nullability.h"
#include "absl/status/status.h"
#include "absl/status/status_macros.h"
#include "absl/strings/escaping.h"
#include "absl/strings/str_cat.h"
#include "absl/strings/str_format.h"
#include "absl/strings/str_split.h"
#include "bedrock/span_of.h"
#include "bedrock/status.h"
#include "bedrock/testonly/files.h"
#include "tools/helpers/helper.h"

namespace {

using dcfs::Helper;

absl::Status Run(std::span<const std::string> args) {
  if (args.size() < 2) {
    return dcfs::InvalidArgumentErrorBuilder()
           << "usage: catalogue_source OUT FILE...";
  }
  std::vector<Helper> helpers;
  for (const std::string &file : args.subspan(1)) {
    ASSIGN_OR_RETURN(std::string text, dcfs::ReadFileToString(file), _ << file);
    for (std::string_view line :
         absl::StrSplit(text, '\n', absl::SkipEmpty())) {
      ASSIGN_OR_RETURN(helpers.emplace_back(), dcfs::ParseHelper(line));
    }
  }
  absl::c_sort(helpers, [](const Helper &a, const Helper &b) {
    return std::tie(a.header, a.line, a.name, a.signature, a.target) <
           std::tie(b.header, b.line, b.name, b.signature, b.target);
  });
  auto repeated =
      std::ranges::unique(helpers, [](const Helper &a, const Helper &b) {
        return std::tie(a.header, a.line, a.name) ==
               std::tie(b.header, b.line, b.name);
      });
  helpers.erase(repeated.begin(), repeated.end());

  std::string source =
      "#include \"tools/helpers/catalogue.h\"\n\n"
      "#include <span>\n#include <string_view>\n\n"
      "namespace dcfs {\nnamespace {\n\n"
      "using std::string_view_literals::operator\"\"sv;\n\n"
      "constexpr std::string_view kLines[] = {\n";
  std::string text = dcfs::FormatHelpers(helpers);
  for (std::string_view line : absl::StrSplit(text, '\n', absl::SkipEmpty())) {
    absl::StrAppend(&source, "    \"", absl::CEscape(line), "\"sv,\n");
  }
  absl::StrAppend(&source,
                  "};\n\n}  // namespace\n\n"
                  "std::span<const std::string_view> CatalogueLines() "
                  "{ return kLines; }\n\n"
                  "}  // namespace dcfs\n");
  return dcfs::WriteStringToFile(args[0], source);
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
    absl::FPrintF(stderr, "catalogue_source: %s\n", status.ToString());
    return 1;
  }
  return 0;
}
