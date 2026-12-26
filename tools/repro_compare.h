// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
// Compares two builds of one output byte for byte, for the reproducible-build
// gate (//tools:reproducible_build).
#ifndef DCFS_TOOLS_REPRO_COMPARE_H_
#define DCFS_TOOLS_REPRO_COMPARE_H_

#include <optional>
#include <string>
#include <string_view>

namespace dcfs {

// One build of an output: where it is, for the report, and its bytes.
struct BuiltFile {
  std::string_view path;
  std::string_view bytes;
};

// How `first` and `second` differ, or nullopt if they are the same bytes: the
// sizes, the number of differing bytes, and the printable ASCII strings (6
// characters or more) that only one of them holds, the first 20 in byte order
// from each. An embedded path, host name or timestamp shows up there.
std::optional<std::string> BuildDifference(const BuiltFile &first,
                                           const BuiltFile &second);

}  // namespace dcfs

#endif  // DCFS_TOOLS_REPRO_COMPARE_H_
