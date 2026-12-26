// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
//
// The facts only a header of protocol 7.45 or later has (Linux 6.18): the
// 64-bit COPY_FILE_RANGE and its reply. Included, after
// fuse_layout_facts.inc, by the wrappers of the kernels that have them; a
// kernel without them never sends the opcode, which is why dcfs decodes it
// without a negotiated minor. Each entry says the minor it appeared in.

#include <linux/fuse.h>

#include <array>
#include <cstddef>

#include "fusewire/fuse_layout_facts.h"

namespace dcfs {
namespace {

inline constexpr std::array kLateFacts = {
    ConstantFact("FUSE_COPY_FILE_RANGE_64", FUSE_COPY_FILE_RANGE_64, 45),
    StructFact("fuse_copy_file_range_out", sizeof(fuse_copy_file_range_out),
               false, 45),
    FieldFact("fuse_copy_file_range_out.bytes_copied",
              offsetof(fuse_copy_file_range_out, bytes_copied),
              &fuse_copy_file_range_out::bytes_copied, 45),
};

}  // namespace
}  // namespace dcfs
