// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
// Whether what a shipped binary links may be linked
// (docs/rules/licenses/gpl-no-linking.md). tools/licenses.json maps the
// prefix of a label to the SPDX id of the code the label carries, read as
// docs/licenses.md reads it. glibc, the LLVM runtime and the kernel's UAPI
// headers come with the sysroot and the toolchain and have no label:
// docs/licenses.md lists them, and StaticGlibcProblems refuses a static glibc.
#ifndef DCFS_TOOLS_GPL_LINK_H_
#define DCFS_TOOLS_GPL_LINK_H_

#include <cstdint>
#include <span>
#include <string>
#include <string_view>
#include <vector>

#include "absl/container/btree_map.h"
#include "absl/status/statusor.h"

namespace dcfs {

struct LicenseTable {
  absl::btree_map<std::string, std::string> declared;  // prefix to SPDX id
  absl::btree_map<std::string, std::string> exempt;    // prefix to the reason
};

absl::StatusOr<LicenseTable> ParseLicenseTable(std::string_view json);

// `label` with the @@ that starts a canonical one.
std::string CanonicalLabel(std::string_view label);

enum class LicenseVerdict : uint8_t {
  kAllowed,
  kForbidden,
  kUnknown,     // an id nobody decided on
  kUndeclared,  // a label no prefix names
  kExempt,      // a label with no linked code
};

// The verdict on an SPDX id: kAllowed, kForbidden or kUnknown.
LicenseVerdict JudgeLicense(std::string_view spdx);

struct LabelLicense {
  LicenseVerdict verdict = LicenseVerdict::kUndeclared;
  std::string_view spdx;  // of the declaration; empty without one
};

// What the longest prefix of `table` that names `label` says. A prefix names
// itself and what continues it behind a separator: @@r+//:lib does not name
// @@r+//:libtool.c, whose licence may be another. A prefix that is both
// declared and exempt is declared.
LabelLicense LicenseOf(std::string_view label, const LicenseTable &table);

// Why some of `labels` may not be linked, a line for each.
std::vector<std::string> LinkProblems(std::span<const std::string> labels,
                                      const LicenseTable &table);

struct ShippedBinary {
  std::string label;
  bool static_glibc = false;
};

// The cc_binary rules that are not testonly in `text`, the BUILD file at
// `path`, as buildifier writes them.
std::vector<ShippedBinary> ShippedBinaries(std::string_view path,
                                           std::string_view text);

// How `listed`, the labels of SHIPPED_BINARIES in tools/BUILD.bazel, differs
// from `shipped`.
std::vector<std::string> ShippedListProblems(
    std::span<const std::string> listed,
    std::span<const ShippedBinary> shipped);

// The binaries of `shipped` that take glibc's libc.a (LGPL).
std::vector<std::string> StaticGlibcProblems(
    std::span<const ShippedBinary> shipped);

}  // namespace dcfs

#endif  // DCFS_TOOLS_GPL_LINK_H_
