// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
// Whether SHIPPED_BINARIES of tools/BUILD.bazel names every shipped binary,
// for the tests that read what each of them links.
#ifndef DCFS_TOOLS_SHIPPED_BINARIES_H_
#define DCFS_TOOLS_SHIPPED_BINARIES_H_

#include <span>
#include <string>
#include <string_view>
#include <vector>

namespace dcfs {

// The labels of the cc_binary rules that are not testonly in `text`, the BUILD
// file at `path`, as buildifier writes them.
std::vector<std::string> ShippedBinaries(std::string_view path,
                                         std::string_view text);

// How `listed`, the labels of SHIPPED_BINARIES in tools/BUILD.bazel, differs
// from `shipped`.
std::vector<std::string> ShippedListProblems(
    std::span<const std::string> listed, std::span<const std::string> shipped);

}  // namespace dcfs

#endif  // DCFS_TOOLS_SHIPPED_BINARIES_H_
