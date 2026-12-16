// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
#include "tools/wrap_binds.h"

#include <cstddef>
#include <string>
#include <string_view>
#include <vector>

#include "absl/algorithm/container.h"
#include "absl/container/flat_hash_set.h"
#include "absl/strings/match.h"
#include "absl/strings/str_cat.h"
#include "absl/strings/str_split.h"
#include "absl/strings/strip.h"

namespace dcfs {
namespace {

constexpr std::string_view kWrapPrefix = "__wrap_";
constexpr std::string_view kBinaryKind = "binary";
constexpr std::string_view kLinkoptKind = "linkopt";
// A manifest line: the kind, the label, and the path or the flag.
constexpr size_t kManifestFields = 3;

// The leading `-Wl,` of a linkopt, and the spellings of the option after it.
constexpr std::string_view kLinkerPrefix = "-Wl,";
constexpr std::string_view kWrapOptions[] = {"--wrap=", "--wrap,",
                                             "-wrap=", "-wrap,"};

// The __wrap_ symbols glibc's libm defines for itself (the compatibility
// entry points of scalbn): no test asks for them and they wrap nothing.
// Measured in every static test binary of the tree (F1546).
bool IsLibcWrapper(std::string_view name) {
  return name == "scalbn" || name == "scalbnf" || name == "scalbnl";
}

// nm's type letters of a symbol that is not defined here: undefined, and the
// two weak undefined ones.
bool IsUndefinedType(char type) {
  return type == 'U' || type == 'w' || type == 'v';
}

}  // namespace

std::vector<WrapTarget> ParseWrapManifest(std::string_view manifest,
                                          std::vector<std::string> &problems) {
  std::vector<WrapTarget> targets;
  for (std::string_view line : absl::StrSplit(manifest, '\n')) {
    if (line.empty()) continue;
    std::vector<std::string_view> fields = absl::StrSplit(line, '\t');
    if (fields.size() != kManifestFields) {
      problems.push_back(
          absl::StrCat("manifest line is not three fields: ", line));
    } else if (fields[0] == kBinaryKind) {
      targets.push_back({.label = std::string(fields[1]),
                         .path = std::string(fields[2]),
                         .linkopts = {}});
    } else if (fields[0] == kLinkoptKind) {
      auto owner = absl::c_find_if(
          targets, [&](const WrapTarget &t) { return t.label == fields[1]; });
      if (owner == targets.end()) {
        problems.push_back(
            absl::StrCat("linkopt of ", fields[1], " before its binary line"));
      } else {
        owner->linkopts.emplace_back(fields[2]);
      }
    } else {
      problems.push_back(absl::StrCat("manifest line of unknown kind: ", line));
    }
  }
  return targets;
}

std::vector<std::string> WrappedNames(const WrapTarget &target,
                                      std::vector<std::string> &problems) {
  std::vector<std::string> names;
  for (const std::string &opt : target.linkopts) {
    std::string_view rest = opt;
    bool parsed = false;
    if (absl::ConsumePrefix(&rest, kLinkerPrefix)) {
      for (std::string_view option : kWrapOptions) {
        std::string_view name = rest;
        if (absl::ConsumePrefix(&name, option) && !name.empty() &&
            !absl::StrContains(name, ',')) {
          names.emplace_back(name);
          parsed = true;
          break;
        }
      }
    }
    if (!parsed) {
      problems.push_back(absl::StrCat(
          target.label, ": linkopt ", opt,
          " mentions wrap but is not -Wl,--wrap=NAME, a form this check "
          "cannot see"));
    }
  }
  return names;
}

NmSymbols ReadNmSymbols(std::string_view posix_nm) {
  NmSymbols symbols;
  for (std::string_view line : absl::StrSplit(posix_nm, '\n')) {
    // `name type [value [size]]`; a line that is not that (a blank line, the
    // `binary:` header of an archive) is not a symbol.
    std::vector<std::string_view> fields =
        absl::StrSplit(line, ' ', absl::SkipEmpty());
    if (fields.size() < 2 || fields[1].size() != 1) continue;
    // A dynamic link may print an import with its version: read@GLIBC_2.2.5.
    std::string_view name = fields[0].substr(0, fields[0].find('@'));
    (IsUndefinedType(fields[1][0]) ? symbols.undefined : symbols.defined)
        .emplace(name);
  }
  return symbols;
}

std::vector<std::string> CheckWrapBinary(const WrapTarget &target,
                                         const NmSymbols &symbols) {
  std::vector<std::string> problems;
  std::vector<std::string> names = WrappedNames(target, problems);
  absl::flat_hash_set<std::string> wrapped(names.begin(), names.end());
  for (const std::string &name : names) {
    if (!symbols.defined.contains(absl::StrCat(kWrapPrefix, name))) {
      problems.push_back(absl::StrCat(
          target.label, ": --wrap=", name, " has no defined ", kWrapPrefix,
          name, " in the binary: the wrapper is missing or named otherwise"));
    }
    if (!symbols.defined.contains(name) && !symbols.undefined.contains(name)) {
      problems.push_back(
          absl::StrCat(target.label, ": --wrap=", name,
                       " names a symbol that is not in the binary: the name is "
                       "misspelt or stale, and nothing is wrapped"));
    }
  }
  std::vector<std::string> unasked;
  for (const std::string &symbol : symbols.defined) {
    std::string_view name = symbol;
    if (absl::ConsumePrefix(&name, kWrapPrefix) && !wrapped.contains(name) &&
        !IsLibcWrapper(name)) {
      unasked.push_back(symbol);
    }
  }
  absl::c_sort(unasked);
  for (const std::string &symbol : unasked) {
    problems.push_back(absl::StrCat(
        target.label, ": defines ", symbol, " but has no -Wl,--wrap=",
        symbol.substr(kWrapPrefix.size()), ": that function runs unwrapped"));
  }
  return problems;
}

std::vector<std::string> CheckWrapList(
    const std::vector<WrapTarget> &targets,
    const std::vector<std::string> &queried) {
  std::vector<std::string> problems;
  absl::flat_hash_set<std::string> listed;
  for (const WrapTarget &target : targets) listed.insert(target.label);
  absl::flat_hash_set<std::string> found(queried.begin(), queried.end());
  for (const std::string &label : queried) {
    if (!listed.contains(label)) {
      problems.push_back(
          absl::StrCat(label,
                       " has --wrap linkopts and is not in WRAP_BINARIES "
                       "(tools/BUILD.bazel), so its wraps are unchecked"));
    }
  }
  for (const WrapTarget &target : targets) {
    if (!found.contains(target.label)) {
      problems.push_back(absl::StrCat(
          "WRAP_BINARIES lists ", target.label,
          ", which has no --wrap linkopts or is no cc rule of a test's "
          "closure: remove it"));
    }
  }
  return problems;
}

}  // namespace dcfs
