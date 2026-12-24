// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
//
// The requests the kernel builds by hand (dev.c's fuse_read_interrupt and the
// forgets): no struct fuse_args holds one. A function fills a struct
// fuse_in_header and a struct, each a local, and copies them to the daemon one
// after the other, so its own statements say what is on the wire.
#ifndef TOOLS_FUSE_EXTRACT_HAND_BUILT_H_
#define TOOLS_FUSE_EXTRACT_HAND_BUILT_H_

#include <string>

#include "absl/base/nullability.h"
#include "absl/status/statusor.h"
#include "clang/AST/Decl.h"

namespace dcfs {

// The function that copies one run of bytes to the daemon, `(state, value,
// size)`, and is 0 when it did (dev.c): known by its name.
inline constexpr char kCopyOne[] = "fuse_copy_one";

// What the request `f` builds and copies by hand is on the wire, when each copy
// is made: the fields of a row after its op. They are `in=A;B`, an item
// `N[text]`, or `bytes[len == arg0.STRUCT.FIELD*N]` for a list of structs of N
// bytes as long as that field of the first argument says; and `header=F,G`, the
// fields of the header that are given a value, by name. An error says why it is
// not derived, NotFound where the function copies nothing. The design note says
// what is taken for granted of fuse_copy_one and of a list.
absl::StatusOr<std::string> HandBuiltWire(
    const clang::FunctionDecl *absl_nonnull f);

}  // namespace dcfs

#endif  // TOOLS_FUSE_EXTRACT_HAND_BUILT_H_
