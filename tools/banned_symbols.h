// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
// Banned symbols in the shipped binary. tools/banned_symbols.txt names the
// symbols the binary must not reference, each with the rule it enforces. A
// violation is an object linked into the binary that references one, or one
// that the binary defines and no object references: something outside the
// build graph, glibc or libc++, pulled it in.
#ifndef DCFS_TOOLS_BANNED_SYMBOLS_H_
#define DCFS_TOOLS_BANNED_SYMBOLS_H_

#include <cstddef>
#include <optional>
#include <span>
#include <string>
#include <string_view>
#include <vector>

#include "absl/container/btree_set.h"
#include "absl/status/statusor.h"
#include "weakens/command_runner.h"

namespace dcfs {

// Begins the reason of an allow line for an object that names `environ` only to
// hand it to a program that it runs.
inline constexpr std::string_view kPassThrough =
    "pass-through to a child's exec (russ, 2026-12-22)";

// `ban SYMBOL | rule`. SYMBOL is a glob over the mangled name without a
// version suffix, as every SYMBOL here.
struct BanLine {
  std::string symbol;
  std::string rule;
};

// `allow ORIGIN SYMBOL [via FUNCTION] | reason`. ORIGIN is a glob over the
// path of an object, or `<runtime>` for a symbol that no object references.
// With `via` the line covers only the references from the code of the
// functions that FUNCTION, a glob over mangled names, matches: every object of
// ours references __assert_fail from the Abseil functions compiled into it, and
// none of ours may.
struct AllowLine {
  std::string origin;
  std::string symbol;
  std::optional<std::string> via;
  std::string reason;
};

// `input CLASS PATH | reason`: the link input PATH (a glob over an archive of
// the toolchain, or over needed:SONAME), whose objects are not scanned, is in a
// class of tools/approved_settings.txt.
struct InputLine {
  std::string input_class;
  std::string path;
};

struct DenyList {
  std::vector<BanLine> bans;
  std::vector<AllowLine> allows;
  std::vector<InputLine> inputs;
};

absl::StatusOr<DenyList> ParseDenyList(std::string_view text);

// Where `list` and the text of tools/approved_settings.txt disagree: an allow
// line for a symbol that reads the environment names no `env` row or one that
// is not there, or an input's class has no `class` row. An `env` row needs no
// allow line: what reads it may be in the source only.
std::vector<std::string> SettingsProblems(const DenyList &list,
                                          std::string_view settings);

// The LLVM tools that read objects.
struct ObjectTools {
  std::string nm;
  std::string objdump;
  std::string readobj;
};

struct SymbolReport {
  std::vector<std::string> problems;
  absl::btree_set<size_t> used;  // the allow lines that covered something
};

// Judges `binary`, linked from the objects at `objects`.
absl::StatusOr<SymbolReport> CheckBannedSymbols(
    CommandRunner &runner, const ObjectTools &tools, std::string_view binary,
    std::span<const std::string> objects, const DenyList &list);

// The path of an object or archive without the way to its repository.
std::string_view OriginOf(std::string_view path);

// The origins of the `archives` that contribute to `binary`, then its shared
// libraries as needed:SONAME. An archive contributes when it defines a strong
// symbol that the binary defines: a weak one is in every user.
absl::StatusOr<std::vector<std::string>> UnscannedInputs(
    CommandRunner &runner, const ObjectTools &tools, std::string_view binary,
    std::span<const std::string> archives);

// The members of `inputs` in no class, and the input lines that match none.
std::vector<std::string> InputProblems(std::span<const std::string> inputs,
                                       const DenyList &list);

}  // namespace dcfs

#endif  // DCFS_TOOLS_BANNED_SYMBOLS_H_
