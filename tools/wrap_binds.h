// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
// Whether each `-Wl,--wrap=X` of a test binary binds something. ld's --wrap
// of a symbol nobody references is a no-op, so a wrapper whose X was
// misspelt, or went stale when the function was renamed, still links and the
// real function runs unwrapped. The check reads the symbol table of the
// linked binary: __wrap_X must be defined (the wrapper exists under that
// exact name) and X must be in the binary (the real function, defined, or in
// a dynamic link, imported). Pure string work: the callers run llvm-nm and
// read the manifest.
#ifndef DCFS_TOOLS_WRAP_BINDS_H_
#define DCFS_TOOLS_WRAP_BINDS_H_

#include <string>
#include <string_view>
#include <vector>

#include "absl/container/flat_hash_set.h"

namespace dcfs {

// One linked test binary of the manifest (tools/wrap_binaries.bzl): the
// label of its target, its runfiles path, and the linkopts of the target
// that mention "wrap".
struct WrapTarget {
  std::string label;
  std::string path;
  std::vector<std::string> linkopts;
};

// The targets of a manifest, one `binary<TAB>label<TAB>path` line and then
// `linkopt<TAB>label<TAB>flag` lines for it. A malformed line, or a linkopt
// line of a label with no binary line, is added to `problems`.
std::vector<WrapTarget> ParseWrapManifest(std::string_view manifest,
                                          std::vector<std::string> &problems);

// The X of each `-Wl,--wrap=X` (or `-Wl,--wrap,X`, `-Wl,-wrap=X`,
// `-Wl,-wrap,X`) of `linkopts`, in order. A linkopt that mentions "wrap" in
// another form is added to `problems`: it would be a wrap this check cannot
// see.
std::vector<std::string> WrappedNames(const WrapTarget &target,
                                      std::vector<std::string> &problems);

// The symbols of a binary, from `llvm-nm -P` output.
struct NmSymbols {
  absl::flat_hash_set<std::string> defined;
  absl::flat_hash_set<std::string> undefined;
};
NmSymbols ReadNmSymbols(std::string_view posix_nm);

// The problems of one binary: for each wrapped name, a missing __wrap_X or X;
// and each defined __wrap_Y that no --wrap=Y asks for (Y then runs
// unwrapped).
std::vector<std::string> CheckWrapBinary(const WrapTarget &target,
                                         const NmSymbols &symbols);

// The labels `queried` (the cc rules of the tests' closure whose linkopts
// mention "wrap") that the manifest does not list, and the listed targets
// that were not queried: a list that has drifted from the tree.
std::vector<std::string> CheckWrapList(const std::vector<WrapTarget> &targets,
                                       const std::vector<std::string> &queried);

}  // namespace dcfs

#endif  // DCFS_TOOLS_WRAP_BINDS_H_
