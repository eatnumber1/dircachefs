// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
//
// Writes row_shapes.h from the table (tools/fuse_extract/table.txt), by
// row_shapes_text.h and reply_rules_text.h, natively: the proofs include the
// shapes of the requests and the rules of an answer, type none by
// hand and never run the parser (crux-llvm cannot: it refuses its read of
// uninitialised padding). Exits nonzero if a derived row cannot be read.
// Arguments: `shapes` or `rules`, the table, the output file.
#include <cstddef>
#include <span>
#include <string>
#include <string_view>

#include "absl/base/nullability.h"
#include "absl/status/status.h"
#include "absl/status/statusor.h"
#include "absl/strings/str_format.h"
#include "bedrock/span_of.h"
#include "bedrock/testonly/files.h"
#include "tools/parser_proof/reply_rules_text.h"
#include "tools/parser_proof/row_shapes_text.h"

namespace {

constexpr size_t kArguments = 4;  // the program, KIND, the table, the output
constexpr size_t kKind = 1;
constexpr size_t kTable = 2;
constexpr size_t kOutput = 3;
constexpr int kBadRow = 1;
constexpr int kUsage = 2;

}  // namespace

int main(int argc, char *absl_nonnull *absl_nonnull argv) {
  std::span<char *absl_nonnull> args =
      dcfs::SpanOf(argv, static_cast<size_t>(argc));
  std::string_view kind = args.size() == kArguments ? args[kKind] : "";
  if (kind != "shapes" && kind != "rules") {
    absl::FPrintF(stderr,
                  "usage: table_header_gen shapes|rules TABLE OUTPUT\n");
    return kUsage;
  }
  absl::StatusOr<std::string> table = dcfs::ReadFileToString(args[kTable]);
  if (!table.ok()) {
    absl::FPrintF(stderr, "%s\n", table.status().ToString());
    return kUsage;
  }
  absl::StatusOr<std::string> header = kind == "shapes"
                                           ? dcfs::RowShapesHeader(*table)
                                           : dcfs::ReplyRulesHeader(*table);
  if (!header.ok()) {
    absl::FPrintF(stderr, "%s\n", header.status().ToString());
    return kBadRow;
  }
  absl::Status written = dcfs::WriteStringToFile(args[kOutput], *header);
  if (!written.ok()) {
    absl::FPrintF(stderr, "%s\n", written.ToString());
    return kUsage;
  }
  return 0;
}
