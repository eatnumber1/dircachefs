// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
//
// Writes row_shapes.h from the table (tools/fuse_extract/table.txt), by
// row_shapes_text.h, natively: the proofs include the shapes, type none by
// hand and never run the parser (crux-llvm cannot: it refuses its read of
// uninitialised padding). Exits nonzero if a derived row cannot be read.
// Arguments: the table, the output file.
#include <cstddef>
#include <span>
#include <string>

#include "absl/base/nullability.h"
#include "absl/status/status.h"
#include "absl/status/statusor.h"
#include "absl/strings/str_format.h"
#include "dcfs/span_of.h"
#include "dcfs/testonly/files.h"
#include "tools/parser_proof/row_shapes_text.h"

namespace {

constexpr size_t kArguments = 3;  // the program, the table, the output
constexpr size_t kTable = 1;
constexpr size_t kOutput = 2;
constexpr int kBadRow = 1;
constexpr int kUsage = 2;

}  // namespace

int main(int argc, char *absl_nonnull *absl_nonnull argv) {
  std::span<char *absl_nonnull> args =
      dcfs::SpanOf(argv, static_cast<size_t>(argc));
  if (args.size() != kArguments) {
    absl::FPrintF(stderr, "usage: row_shapes_gen TABLE OUTPUT\n");
    return kUsage;
  }
  absl::StatusOr<std::string> table = dcfs::ReadFileToString(args[kTable]);
  if (!table.ok()) {
    absl::FPrintF(stderr, "%s\n", table.status().ToString());
    return kUsage;
  }
  absl::StatusOr<std::string> header = dcfs::RowShapesHeader(*table);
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
