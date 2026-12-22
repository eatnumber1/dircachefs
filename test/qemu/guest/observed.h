// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
// What the kernel sends over /dev/fuse, as shapes: the audit of the table of
// what each FUSE request carries that is derived from the kernel's source,
// by what the pinned kernels send. A shape key is a pure function of one raw
// message's bytes, and of the kernel's behaviour, not of the test's data: the
// opcode's name, then the structure its bytes show (grammar in ShapeKey's
// comment). The guest test (guest/kernel_facts_fuse_requests_test.cc) keeps
// the set of keys each kernel sent in guest/observed_shapes.txt, byte for
// byte; this library is pure, so its tests run on the host.
#ifndef TEST_QEMU_GUEST_OBSERVED_H_
#define TEST_QEMU_GUEST_OBSERVED_H_

#include <array>
#include <string>
#include <string_view>

#include "absl/container/btree_map.h"
#include "absl/container/btree_set.h"
#include "absl/status/statusor.h"

namespace dcfs {

// The kernels the repository pins (third_party/linux/BUILD.bazel), as the
// guest's uname gives them, in the order of the table's blocks.
inline constexpr std::array<std::string_view, 3> kPinnedReleases = {
    "6.12.122", "6.18.68", "7.3.9"};

// The lines that frame a block in the guest's output, for the regeneration:
// `BEGIN release`, the keys, `END`.
inline constexpr std::string_view kBlockBegin = "OBSERVED-SHAPES-BEGIN";
inline constexpr std::string_view kBlockEnd = "OBSERVED-SHAPES-END";

// The command that regenerates the table: the three guest targets, then the
// tool that reads their logs.
inline constexpr std::string_view kRegenerateCommand =
    "bazel test --config=remote --cache_test_results=no "
    "//test/qemu:kernel_facts_fuse_requests_test "
    "//test/qemu:kernel_facts_fuse_requests_test_6_12 "
    "//test/qemu:kernel_facts_fuse_requests_test_latest && "
    "bazel run --config=remote //test/qemu:observed_shapes_regen";

// The shape key of one message read from /dev/fuse (header and body).
//
// Grammar: NAME, then one of
//   `len=L`                        the body (after struct fuse_in_header) is L
//                                  bytes, an opcode whose body is fixed-size;
//   `fixed=F cstr=N`               F bytes of struct, then N NUL-terminated
//                                  strings and nothing else (F is the size of
//                                  the opcode's struct in <linux/fuse.h>);
//   `fixed=F [cstr=1 ]rest == R`   F bytes of struct (and a string), then
//                                  exactly as many bytes as the relation R
//                                  names, a field of the UAPI struct:
//                                  `fuse_write_in.size`,
//                                  `fuse_ioctl_in.in_size`,
//                                  `fuse_setxattr_in.size`,
//                                  `fuse_batch_forget_in.count*16`;
//   `len=L unclassified`           an opcode of no known structure, or bytes
//                                  that do not fit the structure the opcode
//                                  has (L is the body's length);
//   `header.len!=read unclassified`  the header's len is not the message's;
//   `unclassified`                 less than a header.
// NAME is the opcode's name without FUSE_, or `OPCODE-N` for one this
// library does not know. The key holds no name, size of user data, id, time
// or unique.
std::string ShapeKey(std::string_view message);

using ShapeSet = absl::btree_set<std::string>;
// Release (uname) to the set of keys that kernel sent.
using ShapeTable = absl::btree_map<std::string, ShapeSet>;

// The table's text: `#` lines and blank lines are ignored; `kernel RELEASE`
// starts a block, whose lines are keys. Refuses a key or a block that is not
// in sorted order, a duplicate, and a key before the first block.
absl::StatusOr<ShapeTable> ParseShapeTable(std::string_view text);

// The pinned releases that `table` has no block for, "" if none.
std::string MissingReleases(const ShapeTable &table);

// The blocks `log` holds between kBlockBegin and kBlockEnd lines (a console
// may prefix each line).
absl::StatusOr<ShapeTable> ExtractBlocks(std::string_view log);

// The block of `release` as the table and the guest's output print it.
std::string RenderBlock(std::string_view release, const ShapeSet &keys);

// The table's text: `header` (the table's `#` lines) then each block.
std::string RenderTable(std::string_view header, const ShapeTable &table);

// What differs between what `release` sent and the table's block for it, one
// line each with `-` for a key of the table the kernel did not send and `+`
// for one it sent that the table lacks, then the line that says how to fix it;
// "" if they are equal.
std::string CompareToTable(std::string_view release, const ShapeSet &observed,
                           const ShapeTable &table);

// The keys that the pinned kernels do not all send, one line each, with the
// releases that sent it: a protocol change between versions, or a scenario
// that sent something on one only.
std::string KernelDifferences(const ShapeTable &table);

}  // namespace dcfs

#endif  // TEST_QEMU_GUEST_OBSERVED_H_
