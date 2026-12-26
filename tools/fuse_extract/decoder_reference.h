// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
//
// A reference reading of a derived row's `in=` field: the shape of the
// arguments a request carries, and where each part of a message lies if the
// message fits it. It is the other side of decoder_check_test's comparison
// with fusewire/fuse_wire.cc, so it shares no code with it and none with the
// extractor's row parser (wire_key.h): it reads the field's text itself.

// The rules are those of the table's grammar and of
// docs/rules/design/older-build-newer-kernel.md. A struct is exactly its
// size. A string is the bytes up to the first NUL, which it consumes. A
// payload is exactly as many bytes, or structs of a size the row gives, as a
// field of the first struct says. Where
// the last item is a struct, or there is none, the kernel may have grown that
// struct, so bytes after it are ignored; after a string or a payload the
// message must end, because they cannot be told from its own.
#ifndef TOOLS_FUSE_EXTRACT_DECODER_REFERENCE_H_
#define TOOLS_FUSE_EXTRACT_DECODER_REFERENCE_H_

#include <cstddef>
#include <optional>
#include <string_view>
#include <vector>

#include "absl/status/statusor.h"

namespace dcfs {

// An extension is the rest of the message, some bytes the table gives no size:
// it is only sent to a daemon granted a flag for it. An unsaid item is a
// reply's, of a size the row does not say: there is nothing to compare with.
enum class RowItemKind { kStruct, kString, kPayload, kExtension, kUnsaid };

struct RowItem {
  RowItemKind kind = RowItemKind::kStruct;
  size_t size = 0;      // of a struct; or, in a payload, of each it counts
  size_t count_at = 0;  // where the 32 bits that count a payload lie

  friend bool operator==(const RowItem &a, const RowItem &b) {
    return a.kind == b.kind && a.size == b.size && a.count_at == b.count_at;
  }
};

struct RowShape {
  std::vector<RowItem> items;  // in wire order; an item of size 0 is not one

  friend bool operator==(const RowShape &, const RowShape &) = default;
};

// The shape of `in` (`-`, or items `A;B` of `N[text]`, `cstr[text]`, a string
// in two items, `chars[text];nul[text]`, `bytes[len == arg0.STRUCT.FIELD]`, of
// structs `bytes[len == arg0.STRUCT.FIELD*N]`, and `ext[text]`). An error names
// an item it does not know, such as `eq[text]`, a payload whose field it does
// not know, or one the first struct is too short to hold: a row whose shape
// this reading cannot give is never skipped.
absl::StatusOr<RowShape> ParseRowShape(std::string_view in);

// The shape of `out`, the reply's items, of a request of shape `request`,
// whose first struct counts a payload of the reply: the most it may be. Here
// `any[text]`, a size that is not said, is an item too.
absl::StatusOr<RowShape> ParseReplyShape(std::string_view out,
                                         const RowShape &request);

// The payload that `STRUCT.FIELD` counts, by the name a row's item or guard
// has, in a message whose first item is `first`; nothing for one it does not
// know.
std::optional<RowItem> PayloadCountedBy(std::string_view field,
                                        const RowItem &first);

// The bytes that `args`, which hold the first struct whole, say `payload` has;
// nothing when `args` end before the count.
std::optional<size_t> PayloadSize(const RowItem &payload,
                                  std::string_view args);

// Where one part of a message lies: a struct's bytes, a string's bytes
// without its NUL, or a payload's.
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
