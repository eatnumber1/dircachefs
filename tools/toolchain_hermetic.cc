// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
#include "tools/toolchain_hermetic.h"

#include <cstddef>
#include <cstdlib>
#include <fstream>
#include <ios>
#include <iterator>
#include <regex>
#include <set>
#include <span>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

#include "absl/algorithm/container.h"
#include "absl/strings/match.h"
#include "absl/strings/str_cat.h"
#include "absl/strings/str_join.h"
#include "absl/strings/str_split.h"
#include "absl/strings/string_view.h"
#include "absl/strings/strip.h"

namespace dcfs::toolchain {
namespace {

constexpr std::string_view kCallingInit = "calling init: ";
constexpr std::string_view kInitializeProgram = "initialize program: ";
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

// Where the probe ran: the exec root and the real directory of @dcfs_llvm
// there. The loader prints a library's path as the RUNPATH gives it:
// `external/...` relative to the exec root when $ORIGIN came from the path the
// program was started with, and an absolute one when it came from
// /proc/self/exe, which resolves the symlinks of a local sandbox into the
// output base (the repository's real directory) and shows the executor's
// exec root remotely. An absolute path is the repository's own only under one
// of these prefixes, never because it contains the component somewhere.
struct Roots {
  std::string exec_root;
  std::string repo_dir;
};

// The output base's copy of the repository. An exec root is
// OUTPUT_BASE/execroot/_main, or in a local sandbox
// OUTPUT_BASE/sandbox/STRATEGY/N/execroot/_main, and Bazel keeps external
// repositories in OUTPUT_BASE/external. A local run (a GitHub runner's too)
// loads the toolchain's libraries from there: /proc/self/exe resolves the
// sandbox's symlinks into the output base. Empty for an exec root of another
// shape.
std::string OutputBaseRepo(const Roots &roots) {
  static const std::regex kExecRoot(
      R"(^(/.+?)(/sandbox/[^/]+/[0-9]+)?/execroot/_main$)");
  std::smatch match;
  if (!std::regex_match(roots.exec_root, match, kExecRoot)) return "";
  return absl::StrCat(match[1].str(), "/external/+llvm_distribution+dcfs_llvm");
}

bool IsOwnLibraryBelow(std::string_view path, std::string_view prefix) {
  static const std::regex kLibrary("^(bin/\\.\\./)?lib/[^/]+$");
  std::string with_slash = absl::StrCat(prefix, "/");
  if (!absl::ConsumePrefix(&path, with_slash)) return false;
  return std::regex_match(std::string(path), kLibrary);
}

bool IsOwnLibrary(std::string_view path, const Roots &roots) {
  static const std::regex kRelative(
      R"(^external/\+llvm_distribution\+dcfs_llvm/(bin/\.\./)?lib/[^/]+$)");
  if (std::regex_match(std::string(path), kRelative)) return true;
  return IsOwnLibraryBelow(
             path, absl::StrCat(roots.exec_root,
                                "/external/+llvm_distribution+dcfs_llvm")) ||
         IsOwnLibraryBelow(path, roots.repo_dir) ||
         (!OutputBaseRepo(roots).empty() &&
          IsOwnLibraryBelow(path, OutputBaseRepo(roots)));
}

// A program of the toolchain: under external/ of the exec root, or of the
// repository's real directory.
bool IsToolchainPath(std::string_view path, const Roots &roots) {
  return absl::StartsWith(path, "external/") ||
         absl::StartsWith(path, absl::StrCat(roots.exec_root, "/external/")) ||
         absl::StartsWith(path, absl::StrCat(roots.repo_dir, "/")) ||
         (!OutputBaseRepo(roots).empty() &&
          absl::StartsWith(path, absl::StrCat(OutputBaseRepo(roots), "/")));
}

bool IsGlibcLibrary(const std::string &path) {
  static const std::regex kGlibc(
      "^(/usr)?/lib(64|/x86_64-linux-gnu)?/(ld-linux-x86-64|lib(c|m|dl|pthread"
      "|rt|resolv|util))\\.so\\.[0-9]+$");
  return std::regex_match(path, kGlibc);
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
// glibc's, from the image's library directories, or one of the repository's
// own lib/ of @dcfs_llvm (the RUNPATHs of its binaries): a path anywhere else,
// or one that is neither absolute nor under external/, is a finding.
void CheckLoaded(std::string_view probe, const Roots &roots,
                 std::vector<std::string> &found) {
  if (roots.exec_root.empty() || roots.repo_dir.empty()) {
    found.emplace_back("the probe does not say where it ran");
  }
  for (std::string_view line :
       Joined(Section(probe, "linker"), Section(probe, "loaded"))) {
    if (!absl::StrContains(line, "calling init:")) continue;
    size_t at = line.find(kCallingInit);
    std::string path(at == std::string_view::npos
                         ? line
                         : line.substr(at + kCallingInit.size()));
    if (!IsGlibcLibrary(path) && !IsOwnLibrary(path, roots)) {
      found.push_back(absl::StrCat("the compiler or linker loads ", path,
                                   ", neither glibc's nor the repository's "
                                   "lib/"));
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
  std::vector<std::string_view> programs;
  std::string_view program;
  for (std::string_view line : Section(probe, "linker")) {
    if (InitializedProgram(line, &program)) programs.push_back(program);
  }
  if (!absl::c_any_of(programs, [](std::string_view path) {
        return absl::EndsWith(path, "/ld.lld");
      })) {
    found.emplace_back("no record of the linker of the link step");
  }
  for (std::string_view path : programs) {
    if (absl::EndsWith(path, "/ld.lld") && !IsToolchainPath(path, roots)) {
      found.push_back(absl::StrCat("the link step ran ", path,
                                   ", not the toolchain's linker"));
    }
  }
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
  static const std::regex kWrapper(
      "^ *([0-9]+):\\s+initialize program: "
      "/(usr/)?bin/(bash|sh|dirname|mktemp|realpath|rm)$");
  return kWrapper;
}

// The pid a line starts with (`  57:	...`), or "".
std::string PidOf(const std::string &line) {
  static const std::regex kPid("^ *([0-9]+):.*");
  std::smatch match;
  return std::regex_match(line, match, kPid) ? match[1].str() : "";
}

}  // namespace

std::vector<std::string> CheckProbe(std::string_view probe,
                                    std::span<const std::string> tools) {
  std::vector<std::string> found;
  Roots roots;
  std::vector<std::string_view> root_lines = Section(probe, "roots");
  roots.exec_root = ValueOf(root_lines, "exec_root");
  roots.repo_dir = ValueOf(root_lines, "repo");
  CheckIncludes(probe, found);
  CheckFiles(probe, found);
  CheckConfig(probe, found);
  CheckTools(probe, tools, found);
  CheckLoaded(probe, roots, found);
  CheckLinker(probe, roots, found);
  return found;
}

std::vector<std::string> CheckDeclared(
    std::string_view runtime_labels,
    std::span<const std::pair<std::string, std::string>> file_sets) {
  std::vector<std::string> found;
  std::set<std::string_view> libraries;
  for (std::string_view line : absl::StrSplit(runtime_labels, '\n')) {
    if (absl::StrContains(line, ":lib/")) libraries.insert(line);
  }
  if (libraries.empty()) {
    found.emplace_back("no library among the labels of the runtime set");
  }
  for (const auto &[name, labels] : file_sets) {
    std::set<std::string_view> declared = absl::StrSplit(labels, '\n');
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
  std::set<std::string> wrappers;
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

std::string EnvOrEmpty(std::string_view name) {
  std::string key(name);
  // NOLINTNEXTLINE(concurrency-mt-unsafe): the tests have one thread.
  return std::string(absl::NullSafeStringView(std::getenv(key.c_str())));
}

std::string ReadFileOrEmpty(std::string_view path) {
  std::ifstream in{std::string(path), std::ios::binary};
  return std::string{std::istreambuf_iterator<char>(in),
                     std::istreambuf_iterator<char>()};
}

}  // namespace dcfs::toolchain
