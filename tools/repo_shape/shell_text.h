// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
// What the shape checks read in the text of a shell script.
#ifndef DCFS_TOOLS_REPO_SHAPE_SHELL_TEXT_H_
#define DCFS_TOOLS_REPO_SHAPE_SHELL_TEXT_H_

#include <string>
#include <string_view>
#include <vector>

namespace dcfs {

// Whether `line`, the first of a file, is a shebang that names a shell: sh,
// bash, ash, dash, ksh, zsh or busybox's sh, directly or through env.
bool IsShellShebang(std::string_view line);

// How many shebangs of a shell `text` holds, wherever they stand in it. One
// that is put together from pieces is not seen.
int CountShebangLiterals(std::string_view text);

// The lines of `text` that are neither blank nor a comment.
int CountShellCodeLines(std::string_view text);

// The lines of `text` that run `sleep` with an argument.
int CountSleeps(std::string_view text);

// The lines of `text` that make up a value where the real one is absent, which
// a check would then take for a measured one: `|| echo 0`, `n=$(count) || n=0`,
// `${n:-0}`, and `print n + 0` in awk.
int CountAbsentDefaults(std::string_view text);

// The simple commands of one line of shell, each as its words with their
// quotes: what stands between the separators, and what a command substitution
// runs. A comment is left out.
std::vector<std::vector<std::string>> SimpleCommands(std::string_view line);

// Whether `text` sources the lib.sh beside it.
bool SourcesLibSh(std::string_view text);

bool DefinesFunction(std::string_view text);

// Whether the last command of `text` runs one program, named by its absolute
// path, and nothing else.
bool EndsByRunningOneBinary(std::string_view text);

}  // namespace dcfs

#endif  // DCFS_TOOLS_REPO_SHAPE_SHELL_TEXT_H_
