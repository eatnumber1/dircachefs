// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
//
// What a derived row of the table says the kernel puts on /dev/fuse, in the
// grammar of the keys the pinned kernels were observed to send
// (fusewire/testonly/observed_shapes.txt), so that a test can set the one
// against the other. The mapping is "wire:dev": the bytes after the request
// header are the request's in arguments, one after another (fuse_copy_args).
#ifndef TOOLS_FUSE_EXTRACT_WIRE_KEY_H_
#define TOOLS_FUSE_EXTRACT_WIRE_KEY_H_

#include <optional>
#include <string>
#include <string_view>

#include "absl/status/statusor.h"

namespace dcfs {

// The parts of a derived row (`KERNEL FILE:FUNC#N derived | via=... |
// op=N[FUSE_NAME] | in=A;B | ... | compat=adjusted | guard=...`) the
// cross-check reads.
struct DerivedRow {
  std::string kernel;
  std::string site;    // FILE:FUNC#N
  std::string opcode;  // the name without `FUSE_`, as the keys have it
  std::string in;      // the items, `A;B`, or `-`
  std::string compat;  // `none` or `adjusted`
};

// The row of `line`, or why it is not a derived row of that grammar.
absl::StatusOr<DerivedRow> ParseDerivedRow(std::string_view line);

// The key of the in side of `row` on /dev/fuse, in the grammar of the
// observed table: `OP len=L` when every item is a size of L bytes in all,
// `OP fixed=F cstr=C` for F bytes of sizes and then C strings, with
// ` rest == FIELD` last when the final item is a payload that field of the
// first argument counts, and ` rest == *` when it is a size only the request
// knows (the observed key names the field, `*` is any). Empty when
// the items are in no order the keys can say (a size after a string, or a
// string or a payload anywhere but at the end).
std::string WireDevKey(const DerivedRow &row);

// Whether the observed key `observed` is what `wire_key` (a WireDevKey) says:
// the same, with `rest == FIELD` for the `rest == *` of the template.
bool Explains(std::string_view wire_key, std::string_view observed);

}  // namespace dcfs

#endif  // TOOLS_FUSE_EXTRACT_WIRE_KEY_H_
