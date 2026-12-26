// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
// The macros dcfs may define: tools/approved_macros.txt, whose header has the
// format, against the C++ sources and .clang-tidy. The scan of the sources is
// what enforces approval: clang-tidy's cppcoreguidelines-macro-usage reports
// only the macros that another feature of the language could express.
#ifndef DCFS_TOOLS_APPROVED_MACROS_H_
#define DCFS_TOOLS_APPROVED_MACROS_H_

#include <cstdint>
#include <span>
#include <string>
#include <string_view>
#include <vector>

#include "absl/container/btree_map.h"
#include "absl/status/statusor.h"

namespace dcfs {

enum class MacroKind : uint8_t {
  kPrefixed,    // starts with DCFS_
  kExempt,      // another name that russ chose
  kThirdParty,  // the name is a library's
};

struct ApprovedMacro {
  std::string name;
  MacroKind kind = MacroKind::kPrefixed;
  std::string allowance;  // why macro-usage's finding is dropped, or empty
};

absl::StatusOr<std::vector<ApprovedMacro>> ParseApprovedMacros(
    std::string_view text);

// The two options of .clang-tidy that `macros` determines, by key.
// macro-usage's AllowedRegexp matches no name, so that one run of clang-tidy
// reports the approved macros too and the style check applies the allowances;
// identifier-naming's MacroDefinitionIgnoredRegexp matches the header guards
// and every macro that needs no DCFS_.
absl::btree_map<std::string, std::string> MacroOptions(
    std::span<const ApprovedMacro> macros);

// The options of `config`, the text of .clang-tidy, that are not
// MacroOptions(`macros`).
std::vector<std::string> ConfigProblems(std::span<const ApprovedMacro> macros,
                                        std::string_view config);

// `config` with MacroOptions(`macros`).
std::string WithMacroOptions(std::span<const ApprovedMacro> macros,
                             std::string_view config);

// The macros the C++ `sources` (text by path) define that are neither the
// header guard of their file nor among `macros`, and the members of `macros`
// that none defines.
std::vector<std::string> SourceProblems(
    std::span<const ApprovedMacro> macros,
    const absl::btree_map<std::string, std::string> &sources);

}  // namespace dcfs

#endif  // DCFS_TOOLS_APPROVED_MACROS_H_
