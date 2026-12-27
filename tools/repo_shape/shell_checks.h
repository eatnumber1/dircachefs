// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
// The checks that hold the shell of the repository to what is left of it: what
// is new is C++ (docs/rules/style/cpp-over-shell.md). Each returns what is
// wrong with the tree, and nothing if its rule holds.
#ifndef DCFS_TOOLS_REPO_SHAPE_SHELL_CHECKS_H_
#define DCFS_TOOLS_REPO_SHAPE_SHELL_CHECKS_H_

#include <vector>

#include "groundrules/refusal.h"
#include "tools/repo_shape/source_tree.h"

namespace dcfs {

// Each script of the guest, test/qemu/guest/*.sh, is the guest_script of a test
// in test/qemu/BUILD.bazel or is sourced by another script of the guest.
std::vector<Refusal> GuestScriptsUsed(const SourceTree &tree);

// A script of the guest waits for an event and does not sleep, but for the
// sleeps that tools/repo_shape_sleeps.txt counts.
std::vector<Refusal> GuestSleeps(const SourceTree &tree);

// tools/repo_shape_guest_shell.txt lists each .sh file below test/qemu.
std::vector<Refusal> NoNewGuestShell(const SourceTree &tree);

// No shell file below test/qemu, with a .sh name or a shell's shebang, has more
// lines of code than tools/repo_shape_guest_shell_lines.txt counts.
std::vector<Refusal> GuestShellLines(const SourceTree &tree);

// No shell file below test/qemu reads an absent value as 0 or as nothing: a
// check that a count stayed at 0 would pass with nothing measured. The lines
// that did when the check began are counted in
// tools/repo_shape_shell_absent_defaults.txt.
std::vector<Refusal> ShellAbsentDefaults(const SourceTree &tree);

// A script of the guest that tools/repo_shape_guest_shell.txt does not list
// sources lib.sh, defines no function and ends by running one program.
std::vector<Refusal> NewGuestScriptThinGlue(const SourceTree &tree);

// Each check that a script of the guest disables is named in
// docs/limitations.md.
std::vector<Refusal> DisabledChecksListed(const SourceTree &tree);

// A shell file outside test/qemu is listed in tools/repo_shape_shell_files.txt,
// and the shebangs of a shell that other files hold, as the text of a script
// they write, are counted in tools/repo_shape_shell_shebangs.txt. Shell that
// has no shebang (`sh -c`) is not seen.
std::vector<Refusal> ShellInTheTree(const SourceTree &tree);

}  // namespace dcfs

#endif  // DCFS_TOOLS_REPO_SHAPE_SHELL_CHECKS_H_
