// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
//
// A reference reading of a derived row's `in=` field: the shape of the
// arguments a request carries, and where each part of a message lies if the
// message fits it. It is the other side of decoder_check_test's comparison
// with dcfs/fuse_wire.cc, so it shares no code with it and none with the
// extractor's row parser (wire_key.h): it reads the field's text itself.

// The rules are those of the table's grammar and of
// docs/rules/design/older-build-newer-kernel.md. A struct is exactly its
// size. A string is the bytes up to the first NUL, which it consumes. Where
// the last item is a struct, or there is none, the kernel may have grown that
// struct, so bytes after it are ignored; after a string the message must
// end, because they cannot be told from the string's own.
#ifndef TOOLS_FUSE_EXTRACT_DECODER_REFERENCE_H_
#define TOOLS_FUSE_EXTRACT_DECODER_REFERENCE_H_

#include <cstddef>
#include <optional>
#include <string_view>
#include <vector>

#include "absl/status/statusor.h"

namespace dcfs {

enum class RowItemKind { kStruct, kString };

struct RowItem {
  RowItemKind kind = RowItemKind::kStruct;
  size_t size = 0;  // of a struct; a string has no size of its own

  friend bool operator==(const RowItem &a, const RowItem &b) {
    return a.kind == b.kind && a.size == b.size;
  }
};

struct RowShape {
  std::vector<RowItem> items;  // in wire order; an item of size 0 is not one

  friend bool operator==(const RowShape &, const RowShape &) = default;
};

// The shape of `in` (`-`, or items `A;B` of `N[text]` and `cstr[text]`). An
// error names an item it does not know, such as the counted payload
// `eq[text]`: a row whose shape this reading cannot give is never skipped.
absl::StatusOr<RowShape> ParseRowShape(std::string_view in);

// Where one part of a message lies: a struct's bytes, or a string's bytes
// without its NUL.
struct RowPart {
  size_t offset = 0;
  size_t size = 0;

  friend bool operator==(const RowPart &a, const RowPart &b) {
    return a.offset == b.offset && a.size == b.size;
  }
};

// One part for each item of the shape, in order.
using RowLayout = std::vector<RowPart>;

// Where the items of `shape` lie in `args`, or nullopt if `args` do not fit
// it.
std::optional<RowLayout> PlaceInRow(const RowShape &shape,
                                    std::string_view args);

}  // namespace dcfs

#endif  // TOOLS_FUSE_EXTRACT_DECODER_REFERENCE_H_
