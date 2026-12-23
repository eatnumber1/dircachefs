// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
#include "tools/toolchain_hermetic.h"

#include <cstddef>
#include <cstdlib>
#include <fstream>
#include <ios>
#include <iterator>
#include <regex>
#include <span>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

#include "absl/algorithm/container.h"
#include "absl/base/no_destructor.h"
#include "absl/container/btree_set.h"
#include "absl/functional/function_ref.h"
#include "absl/strings/match.h"
#include "absl/strings/str_cat.h"
#include "absl/strings/str_join.h"
#include "absl/strings/str_split.h"
#include "absl/strings/string_view.h"
#include "absl/strings/strip.h"

namespace dcfs {
namespace {

constexpr std::string_view kCallingInit = "calling init: ";
constexpr std::string_view kInitializeProgram = "initialize program: ";
// The line the probe's filter prints after each library or program it keeps.
constexpr std::string_view kRealPrefix = "real: ";
// How many lines of the link step's record a finding quotes.
constexpr size_t kQuotedLines = 3;

// The lines of section `name` of the probe: those after its `== name` line up
// to the next line that starts with `== `.
std::vector<std::string_view> Section(std::string_view probe,
                                      std::string_view name) {
  std::vector<std::string_view> lines;
  std::string header = absl::StrCat("== ", name);
  bool inside = false;
  for (std::string_view line : absl::StrSplit(probe, '\n')) {
    if (inside && absl::StartsWith(line, "== ")) break;
    if (inside) lines.push_back(line);
    inside = inside || line == header;
  }
  return lines;
}

// The lines of `lines` and `more` together.
std::vector<std::string_view> Joined(
    std::vector<std::string_view> lines,
    const std::vector<std::string_view> &more) {
  lines.insert(lines.end(), more.begin(), more.end());
  return lines;
}

// A path under one of the host's directories is the host's.
bool IsHostPath(std::string_view path) {
  return absl::c_any_of(
      std::vector<std::string_view>{"/usr/", "/lib/", "/lib64/", "/opt/",
                                    "/etc/"},
      [&](std::string_view prefix) { return absl::StartsWith(path, prefix); });
}

// The value of the first line `key=value` of `lines`, or "".
std::string ValueOf(const std::vector<std::string_view> &lines,
                    std::string_view key) {
  std::string prefix = absl::StrCat(key, "=");
  for (std::string_view line : lines) {
    if (absl::ConsumePrefix(&line, prefix)) return std::string(line);
  }
  return "";
}

void CheckIncludes(std::string_view probe, std::vector<std::string> &found) {
  bool any = false;
  for (std::string_view line : Section(probe, "include")) {
    if (!absl::ConsumePrefix(&line, " ")) continue;
    any = true;
    if (!line.empty() && IsHostPath(line)) {
      found.push_back(
          absl::StrCat("the include search list has the host's ", line));
    }
  }
  if (!any) found.emplace_back("no include search list in the probe");
}

void CheckFiles(std::string_view probe, std::vector<std::string> &found) {
  // -print-file-name prints the bare name when the file is not found.
  for (std::string_view line : Section(probe, "files")) {
    std::pair<std::string_view, std::string_view> pair =
        absl::StrSplit(line, absl::MaxSplits('=', 1));
    if (pair.first.empty()) continue;
    if (!absl::StrContains(pair.second, "/sysroot/")) {
      found.push_back(absl::StrCat(
          pair.first, " is not found in the sysroot: ", pair.second));
    }
  }
}

// Exactly one configuration file, the repository's: a host's /etc/clang* file
// would change what every compile does.
void CheckConfig(std::string_view probe, std::vector<std::string> &found) {
  std::string configs = absl::StrJoin(Section(probe, "config"), "\n");
  bool one_line = Section(probe, "config").size() == 1;
  if (!(one_line && absl::EndsWith(configs, "/bin/clang.cfg")) ||
      IsHostPath(configs)) {
    found.push_back(
        absl::StrCat("the compiler read ",
                     configs.empty() ? "no configuration file" : configs,
                     ", not only the repository's bin/clang.cfg"));
  }
}

// Where the toolchain really is: the real directories (symlinks resolved,
// as the probe's genrule and filter see them) of the repository's lib/ and
// bin/. A local sandbox, a remote executor and an output base each show the
// same files by different paths, but all resolve a library or a program of
// @dcfs_llvm into these two directories.
struct Roots {
  std::string lib_real;
  std::string bin_real;
};

// The directory part of `path`.
std::string_view DirName(std::string_view path) {
  return path.substr(
      0, path.rfind('/') == std::string_view::npos ? 0 : path.rfind('/'));
}

// The real path the filter printed after line `at` of `lines` (`real: PATH`),
// or "" if there is none or the path did not resolve.
std::string RealAfter(const std::vector<std::string_view> &lines, size_t at) {
  if (at + 1 >= lines.size()) return "";
  std::string_view next = lines[at + 1];
  return absl::ConsumePrefix(&next, kRealPrefix) ? std::string(next) : "";
}

// A library of the repository's own lib/: its real directory is the real lib/
// of the repository, whatever path the loader printed.
bool IsOwnLibrary(std::string_view real, const Roots &roots) {
  return !roots.lib_real.empty() && DirName(real) == roots.lib_real;
}

// A program of the toolchain: its real directory is the repository's real
// bin/.
bool IsToolchainProgram(std::string_view real, const Roots &roots) {
  return !roots.bin_real.empty() && DirName(real) == roots.bin_real;
}

bool IsGlibcLibrary(const std::string &path) {
  static const absl::NoDestructor<std::regex> kGlibc(
      "^(/usr)?/lib(64|/x86_64-linux-gnu)?/(ld-linux-x86-64|lib(c|m|dl|pthread"
      "|rt|resolv|util))\\.so\\.[0-9]+$");
  return std::regex_match(path, *kGlibc);
}

// The probe's own program linked.
void CheckLinked(std::string_view probe, std::vector<std::string> &found) {
  std::vector<std::string_view> link = Section(probe, "link");
  if (absl::c_linear_search(link, "LINK-OK")) return;
  size_t from = link.size() > kQuotedLines ? link.size() - kQuotedLines : 0;
  std::string tail;
  for (size_t i = from; i < link.size(); ++i) {
    absl::StrAppend(&tail, i == from ? "" : "\n", link[i]);
  }
  found.push_back(absl::StrCat("the probe program did not link: ", tail));
}

// `calling init: <path>` is ld.so's LD_DEBUG=libs line for each library it
// initializes, for the processes of the link step and of the tools (the
// probe's filter drops only the wrapper's shell). Every library is one of
// glibc's, from the image's library directories, or one whose real path is in
// the real lib/ of @dcfs_llvm (the RUNPATHs of its binaries): a library
// anywhere else, or one that resolves outside it, is a finding.
void CheckLoaded(std::string_view probe, const Roots &roots,
                 std::vector<std::string> &found) {
  if (roots.lib_real.empty() || roots.bin_real.empty()) {
    found.emplace_back("the probe does not say where the toolchain is");
  }
  std::vector<std::string_view> lines =
      Joined(Section(probe, "linker"), Section(probe, "loaded"));
  for (size_t i = 0; i < lines.size(); ++i) {
    std::string_view line = lines[i];
    if (!absl::StrContains(line, "calling init:")) continue;
    size_t at = line.find(kCallingInit);
    std::string path(at == std::string_view::npos
                         ? line
                         : line.substr(at + kCallingInit.size()));
    if (IsGlibcLibrary(path)) continue;
    std::string real = RealAfter(lines, i);
    if (!IsOwnLibrary(real, roots)) {
      found.push_back(
          absl::StrCat("the compiler or linker loads ", path, " (",
                       real.empty() ? "unresolved" : real,
                       "), neither glibc's nor the repository's lib/"));
    }
  }
  CheckLinked(probe, found);
}

// The program a line of LD_DEBUG output initializes (the text after the last
// `initialize program: `), if it does.
bool InitializedProgram(std::string_view line, std::string_view *program) {
  size_t at = line.rfind(kInitializeProgram);
  if (at == std::string_view::npos) return false;
  *program = line.substr(at + kInitializeProgram.size());
  return true;
}

// The linker of the link step is a recorded process of the toolchain, not
// one clang found on the image's PATH.
void CheckLinker(std::string_view probe, const Roots &roots,
                 std::vector<std::string> &found) {
  std::vector<std::string_view> lines = Section(probe, "linker");
  bool recorded = false;
  std::string_view program;
  for (size_t i = 0; i < lines.size(); ++i) {
    if (!InitializedProgram(lines[i], &program) ||
        !absl::EndsWith(program, "/ld.lld")) {
      continue;
    }
    recorded = true;
    if (!IsToolchainProgram(RealAfter(lines, i), roots)) {
      found.push_back(absl::StrCat("the link step ran ", program,
                                   ", not the toolchain's linker"));
    }
  }
  if (!recorded) found.emplace_back("no record of the linker of the link step");
}

// Whether a line of `lines` is `initialize program: <anything>/tool`.
bool HasRecordOf(const std::vector<std::string_view> &lines,
                 std::string_view tool) {
  std::string tail = absl::StrCat("/", tool);
  return absl::c_any_of(lines, [&](std::string_view line) {
    size_t at = line.find(kInitializeProgram);
    return at != std::string_view::npos &&
           line.size() >= at + kInitializeProgram.size() + tail.size() &&
           absl::EndsWith(line, tail);
  });
}

// Every tool the probe runs has a record: it exited 0 and the filtered
// LD_DEBUG output has its `initialize program:` line. Without this a tool that
// did not start, or a filter that stopped matching, would leave nothing for
// CheckLoaded to judge.
void CheckTools(std::string_view probe, std::span<const std::string> tools,
                std::vector<std::string> &found) {
  std::vector<std::string_view> loaded =
      Joined(Section(probe, "linker"), Section(probe, "loaded"));
  std::vector<std::string_view> runs = Section(probe, "tools");
  for (const std::string &tool : tools) {
    if (!absl::c_linear_search(runs, absl::StrCat(tool, " rc=0"))) {
      std::vector<std::string_view> own;
      absl::c_copy_if(runs, std::back_inserter(own), [&](std::string_view l) {
        return absl::StartsWith(l, absl::StrCat(tool, " "));
      });
      found.push_back(
          absl::StrCat(tool, " did not run: ", absl::StrJoin(own, "\n")));
    }
    if (!HasRecordOf(loaded, tool)) {
      found.push_back(
          absl::StrCat("no LD_DEBUG record of ", tool, " in the probe"));
    }
  }
}

// The programs the probe's own shell commands run under LD_DEBUG=libs, by
// their resolved paths (what ld.so prints after `initialize program:`).
const std::regex &WrapperProcess() {
  static const absl::NoDestructor<std::regex> kWrapper(
      "^ *([0-9]+):\\s+initialize program: "
      "/(usr/)?bin/(bash|sh|dirname|mktemp|realpath|rm)$");
  return *kWrapper;
}

// The pid a line starts with (`  57:	...`), or "".
std::string PidOf(const std::string &line) {
  static const absl::NoDestructor<std::regex> kPid("^ *([0-9]+):.*");
  std::smatch match;
  return std::regex_match(line, match, *kPid) ? match[1].str() : "";
}

}  // namespace

std::vector<std::string> CheckToolchainProbe(
    std::string_view probe, std::span<const std::string> tools) {
  std::vector<std::string> found;
  Roots roots;
  std::vector<std::string_view> root_lines = Section(probe, "roots");
  roots.lib_real = ValueOf(root_lines, "lib_real");
  roots.bin_real = ValueOf(root_lines, "bin_real");
  CheckIncludes(probe, found);
  CheckFiles(probe, found);
  CheckConfig(probe, found);
  CheckTools(probe, tools, found);
  CheckLoaded(probe, roots, found);
  CheckLinker(probe, roots, found);
  return found;
}

std::vector<std::string> CheckToolchainDeclared(
    std::string_view runtime_labels,
    std::span<const std::pair<std::string, std::string>> file_sets) {
  std::vector<std::string> found;
  absl::btree_set<std::string_view> libraries;
  for (std::string_view line : absl::StrSplit(runtime_labels, '\n')) {
    if (absl::StrContains(line, ":lib/")) libraries.insert(line);
  }
  if (libraries.empty()) {
    found.emplace_back("no library among the labels of the runtime set");
  }
  for (const auto &[name, labels] : file_sets) {
    absl::btree_set<std::string_view> declared = absl::StrSplit(labels, '\n');
    std::vector<std::string_view> missing;
    absl::c_set_difference(libraries, declared, std::back_inserter(missing));
    if (!missing.empty()) {
      found.push_back(absl::StrCat("the file set ", name, " lacks ",
                                   absl::StrJoin(missing, " ")));
    }
  }
  return found;
}

std::string FilterToolchainProcesses(std::string_view ld_debug) {
  std::string_view text = ld_debug;
  while (absl::ConsumeSuffix(&text, "\n")) {
  }
  if (text.empty()) return "";
  std::vector<std::string> lines = absl::StrSplit(text, '\n');
  absl::btree_set<std::string> wrappers;
  std::smatch match;
  for (const std::string &line : lines) {
    if (std::regex_match(line, match, WrapperProcess())) {
      wrappers.insert(match[1].str());
    }
  }
  std::string kept;
  for (const std::string &line : lines) {
    if (!wrappers.contains(PidOf(line))) absl::StrAppend(&kept, line, "\n");
  }
  return kept;
}

std::string AddRealPaths(
    std::string_view filtered,
    absl::FunctionRef<std::string(std::string_view)> resolve) {
  std::string out;
  for (std::string_view line : absl::StrSplit(filtered, '\n')) {
    if (line.empty()) continue;
    absl::StrAppend(&out, line, "\n");
    std::string_view program;
    size_t at = line.find(kCallingInit);
    if (at != std::string_view::npos) {
      program = line.substr(at + kCallingInit.size());
    } else if (!InitializedProgram(line, &program)) {
      continue;
    }
    absl::StrAppend(&out, kRealPrefix, resolve(program), "\n");
  }
  return out;
}

std::string ToolchainEnvOrEmpty(std::string_view name) {
  std::string key(name);
  // NOLINTNEXTLINE(concurrency-mt-unsafe): the tests have one thread.
  return std::string(absl::NullSafeStringView(std::getenv(key.c_str())));
}

std::string ToolchainReadFileOrEmpty(std::string_view path) {
  std::ifstream in{std::string(path), std::ios::binary};
  return std::string{std::istreambuf_iterator<char>(in),
                     std::istreambuf_iterator<char>()};
}

}  // namespace dcfs
