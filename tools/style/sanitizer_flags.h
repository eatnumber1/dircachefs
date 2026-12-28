// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
// The lists of compiler flags in three .bzl files that must be those of the
// sanitizer configurations of .bazelrc. A rule cannot read .bazelrc, so each
// list is a copy.
#ifndef DCFS_TOOLS_STYLE_SANITIZER_FLAGS_H_
#define DCFS_TOOLS_STYLE_SANITIZER_FLAGS_H_

#include <string>
#include <string_view>
#include <vector>

namespace dcfs {

// _SANITIZER_COPTS of `style_checks_bzl` (tools/style_checks.bzl), with which
// a target of a sanitizer build alone is analysed.
std::vector<std::string> StyleFlagProblems(std::string_view style_checks_bzl,
                                           std::string_view bazelrc);

// SANITIZER_COPTS and SANITIZER_LINKOPTS of `sanitized_bzl`
// (test/qemu/sanitized.bzl), which its transition adds to the guest's dcfs: a
// drift builds it without the sanitizer that the test is there for. Any other
// line of those configurations must be one that the transition reproduces.
std::vector<std::string> SanitizedTransitionProblems(
    std::string_view sanitized_bzl, std::string_view bazelrc);

// _COPTS and _LINKOPTS of `unsanitized_bzl`
// (@bedrock//test/qemu:unsanitized.bzl), which its transition takes from a
// third-party guest helper: a flag it leaves instruments the helper, in which
// MemorySanitizer reports false positives and which ThreadSanitizer does not
// link into when it is static.
std::vector<std::string> UnsanitizedTransitionProblems(
    std::string_view unsanitized_bzl, std::string_view bazelrc);

}  // namespace dcfs

#endif  // DCFS_TOOLS_STYLE_SANITIZER_FLAGS_H_
