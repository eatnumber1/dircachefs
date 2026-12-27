// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
// Whether each `-Wl,--wrap=X` of a test binary binds something. ld's --wrap
// of a symbol nobody references is a no-op, so a wrapper whose X was
// misspelt, or went stale when the function was renamed, still links and the
// real function runs unwrapped. The check reads the symbol table of the
// linked binary: __wrap_X must be defined and X must be in the binary (the
// real function, defined, or in a dynamic link, imported).

// A counted binary (bedrock/testonly/wrapper_calls.h) must also define a
// __dcfs_wrapper_calls_X for each wrap, so that a wrapper that never fires
// fails its test, and a __dcfs_check_declared_<mode>, which says its target
// declared what that check covers, and have been made by wrapped_qemu_cc_test
// (generator_function): the symbol alone could be written by hand. Pure string
// work: the callers run llvm-nm and read the manifest.
#ifndef DCFS_TOOLS_WRAP_BINDS_H_
#define DCFS_TOOLS_WRAP_BINDS_H_

#include <string>
#include <string_view>
#include <vector>

#include "absl/container/flat_hash_set.h"
#include "groundrules/refusal.h"

namespace dcfs {

// One linked test binary of the manifest (tools/wrap_binaries.bzl): the
// label of its target, its runfiles path, the linkopts of the target that
// mention "wrap", and, if its wrappers do not count their firings, why not.
struct WrapTarget {
  std::string label;
  std::string path;
  std::vector<std::string> linkopts;
  std::string uncounted = {};
  // The macro of the BUILD file that made the binary (generator_function).
  std::string generator = {};
};

// The targets of a manifest, one `binary<TAB>label<TAB>path` line and then
// `linkopt<TAB>label<TAB>flag` lines for it, and `uncounted<TAB>label<TAB>
// reason` for a binary whose wrappers do not count, and
// `generator<TAB>label<TAB> macro` for the macro that made it. A malformed
// line, or a line of a label with no binary line, is added to `problems` as a
// refusal (groundrules/refusal.h).
std::vector<WrapTarget> ParseWrapManifest(std::string_view manifest,
                                          std::vector<Refusal> &problems);

// The X of each `-Wl,--wrap=X` (or `-Wl,--wrap,X`, `-Wl,-wrap=X`,
// `-Wl,-wrap,X`) of `linkopts`, in order. A linkopt that mentions "wrap" in
// another form, or holds more than one name, is added to `problems`: it would
// be a wrap this check cannot see.
std::vector<std::string> WrappedNames(const WrapTarget &target,
                                      std::vector<Refusal> &problems);

// The symbols of a binary, from `llvm-nm -P` output.
struct NmSymbols {
  absl::flat_hash_set<std::string> defined;
  absl::flat_hash_set<std::string> undefined;
};
NmSymbols ReadNmSymbols(std::string_view posix_nm);

// The problems of one binary: for each wrapped name, a missing __wrap_X or X
// or, unless the target is uncounted, a missing __dcfs_wrapper_calls_X; no
// __dcfs_check_declared_<mode> in a binary with wraps; and each defined
// __wrap_Y that no --wrap=Y asks for (Y then runs unwrapped).
std::vector<Refusal> CheckWrapBinary(const WrapTarget &target,
                                     const NmSymbols &symbols);

// The labels `queried` (the cc rules of the tests' closure whose linkopts
// mention "wrap") that the manifest does not list, and the listed targets
// that were not queried: a list that has drifted from the tree.
std::vector<Refusal> CheckWrapList(const std::vector<WrapTarget> &targets,
                                   const std::vector<std::string> &queried);

}  // namespace dcfs

#endif  // DCFS_TOOLS_WRAP_BINDS_H_
