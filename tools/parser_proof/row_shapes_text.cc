// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
#include "tools/parser_proof/row_shapes_text.h"

#include <array>
#include <cstddef>
#include <optional>
#include <string>
#include <string_view>
#include <vector>

#include "absl/algorithm/container.h"
#include "absl/container/btree_map.h"
#include "absl/status/status.h"
#include "absl/status/status_macros.h"
#include "absl/status/statusor.h"
#include "absl/strings/ascii.h"
#include "absl/strings/str_cat.h"
#include "absl/strings/str_join.h"
#include "absl/strings/str_split.h"
#include "bedrock/status.h"
#include "tools/fuse_extract/decoder_reference.h"

namespace dcfs {
namespace {

// FUSE_COPY_FILE_RANGE_64 as kFuseCopyFileRange64.
std::string ConstantName(std::string_view op) {
  std::string name = "k";
  for (std::string_view word : absl::StrSplit(op, '_', absl::SkipEmpty())) {
    std::string lower = absl::AsciiStrToLower(word);
    lower[0] = absl::ascii_toupper(static_cast<unsigned char>(lower[0]));
    absl::StrAppend(&name, lower);
  }
  return name;
}

std::string_view KindName(RowItemKind kind) {
  // In the order of the enumerators (kStruct, kString, kPayload, kExtension,
  // kUnsaid).
  static constexpr std::array<std::string_view, 5> kNames = {
      "kStruct", "kString", "kPayload", "kExtension", "kUnsaid"};
  static_assert(static_cast<size_t>(RowItemKind::kUnsaid) + 1 == kNames.size());
  return kNames[static_cast<size_t>(kind)];
}

// The text between `key` and the next `]` or end of `field`: `op=3[FUSE_X]`.
std::string_view OpName(std::string_view field) {
  size_t open = field.find('[');
  size_t close = field.find(']');
  if (open == std::string_view::npos || close == std::string_view::npos) {
    return "";
  }
  return field.substr(open + 1, close - open - 1);
}

constexpr std::string_view kOpField = "op=";
constexpr std::string_view kInField = "in=";
constexpr std::string_view kOpcodeField = "opcode=";

// The two kinds of the table's "rows naming no opcode", both of fuse_file_put:
// the object is sent as it was made, or with an OPEN's reply in it. No op's
// shape, so none is given; the opcode is no op dcfs serves
// (decoder_check_test checks that for each row). A kind not named here is an
// error: it would hide a shape.
bool IsKnownUnnamedOpcode(std::string_view field) {
  return field == "opcode=0[never stored]" ||
         field == "opcode=any[fuse_open_out.open_flags]";
}

struct DerivedRow {
  std::string op;
  RowShape shape;
};

// What the fields of a derived row say of its shape.
struct Fields {
  std::string op;
  std::string_view in;
  bool names_no_op = false;
};

// `caller=` and `compat=` may or may not stand between the fields.
absl::StatusOr<Fields> ReadFields(std::string_view line,
                                  const std::vector<std::string_view> &fields) {
  Fields read;
  for (std::string_view field : fields) {
    if (field.starts_with(kOpField)) read.op = OpName(field);
    if (field.starts_with(kInField)) read.in = field.substr(kInField.size());
    if (!field.starts_with(kOpcodeField)) continue;
    if (!IsKnownUnnamedOpcode(field)) {
      return InvalidArgumentErrorBuilder()
             << "a row naming no opcode of an unknown kind: " << line;
    }
    read.names_no_op = true;
  }
  return read;
}

// The shape of a derived row of the table, or none for a line that is no such
// row or a row that names no opcode; an error for a row that would hide a
// shape.
absl::StatusOr<std::optional<DerivedRow>> ReadRow(std::string_view line) {
  if (line.starts_with("#")) return std::nullopt;
  std::vector<std::string_view> fields = absl::StrSplit(line, " | ");
  if (!fields[0].ends_with(" derived")) return std::nullopt;
  ASSIGN_OR_RETURN(Fields read, ReadFields(line, fields));
  if (read.names_no_op) return std::nullopt;
  if (read.op.empty() || read.in.empty()) {
    return InvalidArgumentErrorBuilder()
           << "a derived row with no op= or no in=: " << line;
  }
  absl::StatusOr<RowShape> shape = ParseRowShape(read.in);
  if (!shape.ok()) {
    return InvalidArgumentErrorBuilder()
           << "a derived row ParseRowShape refuses (" << read.op
           << "): " << read.in << ": " << shape.status();
  }
  return DerivedRow{.op = read.op, .shape = *shape};
}

// The shapes of each op, by name: those with no extension, and apart those with
// one (the request sent with `total_extlen` not 0, which the header's check
// refuses for every opcode: counted, not given).
struct Shapes {
  absl::btree_map<std::string, std::vector<RowShape>> plain;
  absl::btree_map<std::string, std::vector<RowShape>> extension;
};

absl::StatusOr<Shapes> ReadShapes(std::string_view table) {
  Shapes shapes;
  for (std::string_view line : absl::StrSplit(table, '\n')) {
    ASSIGN_OR_RETURN(std::optional<DerivedRow> row, ReadRow(line));
    if (!row.has_value()) continue;
    bool extension = absl::c_any_of(row->shape.items, [](const RowItem &item) {
      return item.kind == RowItemKind::kExtension;
    });
    std::vector<RowShape> &known =
        extension ? shapes.extension[row->op] : shapes.plain[row->op];
    if (!absl::c_linear_search(known, row->shape)) known.push_back(row->shape);
  }
  return shapes;
}

// The array of one shape: `kFuseGetattrShape0`.
std::string ShapeArray(const std::string &name, size_t index,
                       const RowShape &shape) {
  std::vector<std::string> items;
  items.reserve(shape.items.size());
  for (const RowItem &item : shape.items) {
    items.push_back(absl::StrCat("{.kind = RowItemKind::", KindName(item.kind),
                                 ", .size = ", item.size,
                                 ", .count_at = ", item.count_at, "}"));
  }
  return absl::StrCat("inline constexpr std::array<RowItem, ",
                      shape.items.size(), "> ", name, "Shape", index, " = {{",
                      absl::StrJoin(items, ", "), "}};\n");
}

}  // namespace

absl::StatusOr<std::string> RowShapesHeader(std::string_view table) {
  ASSIGN_OR_RETURN(Shapes shapes, ReadShapes(table));
  std::string out = absl::StrCat(
      "// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0\n",
      "// Generated by table_header_gen from tools/fuse_extract/table.txt: do "
      "not edit.\n#ifndef TOOLS_PARSER_PROOF_ROW_SHAPES_H_\n",
      "#define TOOLS_PARSER_PROOF_ROW_SHAPES_H_\n\n#include <array>\n",
      "#include <cstddef>\n\n",
      "#include \"tools/fuse_extract/decoder_reference.h\"\n\n",
      "namespace dcfs {\n\n");
  for (const auto &[op, known] : shapes.plain) {
    std::string name = ConstantName(op);
    for (size_t i = 0; i < known.size(); ++i) {
      absl::StrAppend(&out, ShapeArray(name, i, known[i]));
    }
    absl::StrAppend(&out, "inline constexpr size_t ", name,
                    "Shapes = ", known.size(), ";\n");
    absl::StrAppend(&out, "inline constexpr size_t ", name,
                    "ExtensionShapes = ", shapes.extension[op].size(), ";\n\n");
  }
  absl::StrAppend(&out, "\n}  // namespace dcfs\n\n",
                  "#endif  // TOOLS_PARSER_PROOF_ROW_SHAPES_H_\n");
  return out;
}

}  // namespace dcfs
