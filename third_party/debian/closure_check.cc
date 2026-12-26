// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
#include "third_party/debian/closure_check.h"

#include <elf.h>

#include <algorithm>
#include <cstddef>
#include <filesystem>
#include <fstream>
#include <ios>
#include <string>
#include <string_view>
#include <system_error>
#include <utility>
#include <vector>

#include "absl/status/status.h"
#include "absl/status/statusor.h"
#include "absl/strings/ascii.h"
#include "absl/strings/match.h"
#include "absl/strings/str_cat.h"
#include "absl/strings/str_join.h"
#include "absl/strings/str_split.h"
#include "bedrock/syscalls.h"
#include "tools/script_test.h"

namespace dcfs {
namespace {

namespace fs = std::filesystem;

constexpr char kLoader[] = "usr/lib/x86_64-linux-gnu/ld-linux-x86-64.so.2";
constexpr char kLibraryDirectories[] = "usr/lib/x86_64-linux-gnu:usr/lib";
constexpr std::string_view kArrow = "=>";
constexpr std::string_view kElfMagic = "\177ELF";
// What ld.so exits with when it cannot load the program (glibc's rtld).
constexpr int kLoaderFailed = 127;

struct Listing {
  int exit_code = 0;
  std::vector<std::string> lines;
};

absl::StatusOr<Listing> List(std::string_view tree, std::string_view program,
                             const std::vector<std::string> &extra_dirs) {
  fs::path root(tree);
  if (!fs::exists(root / kLoader)) {
    return Listing{.exit_code = kLoaderFailed,
                   .lines = {absl::StrCat("the tree has no loader ", kLoader)}};
  }
  std::vector<std::string> directories;
  for (std::string_view directory : absl::StrSplit(kLibraryDirectories, ':')) {
    directories.push_back((root / directory).string());
  }
  for (const std::string &directory : extra_dirs) {
    directories.push_back((root / directory).string());
  }
  const std::pair<std::string, std::string> environment[] = {{"LC_ALL", "C"}};
  ScriptOptions options;
  options.environment = environment;
  options.replace_environment = true;
  absl::StatusOr<ScriptOutcome> run =
      RunScript((root / kLoader).string(),
                {"--library-path", absl::StrJoin(directories, ":"), "--list",
                 (root / program).string()},
                options);
  if (!run.ok()) return run.status();
  return Listing{.exit_code = run->exit_code,
                 .lines = absl::StrSplit(run->output, '\n', absl::SkipEmpty())};
}

// Where a `name => /path (0x...)` line says the library is; empty for a line
// that has none.
std::string_view ResolvedPath(std::string_view line) {
  size_t arrow = line.find(kArrow);
  if (arrow == std::string_view::npos) return "";
  std::string_view where = line.substr(arrow + kArrow.size());
  where = where.substr(0, where.find('('));
  return absl::StripAsciiWhitespace(where);
}

}  // namespace

absl::StatusOr<bool> NeedsLoader(std::string_view path) {
  std::ifstream in{std::string(path), std::ios::binary};
  Elf64_Ehdr header;
  if (!in.read(reinterpret_cast<char *>(&header), sizeof(header)) ||
      std::string_view(reinterpret_cast<const char *>(header.e_ident),
                       kElfMagic.size()) != kElfMagic ||
      header.e_ident[EI_CLASS] != ELFCLASS64) {
    return absl::InvalidArgumentError(absl::StrCat(path, " is not ELF64"));
  }
  in.seekg(static_cast<std::streamoff>(header.e_phoff));
  for (size_t i = 0; i < header.e_phnum; ++i) {
    Elf64_Phdr program;
    if (!in.read(reinterpret_cast<char *>(&program), sizeof(program))) {
      return absl::InvalidArgumentError("program headers past the end");
    }
    if (program.p_type == PT_INTERP || program.p_type == PT_DYNAMIC) {
      return true;
    }
    in.seekg(static_cast<std::streamoff>(header.e_phentsize) -
                 static_cast<std::streamoff>(sizeof(program)),
             std::ios::cur);
  }
  return false;
}

absl::StatusOr<std::vector<std::string>> Libraries(
    std::string_view tree, std::string_view program,
    const std::vector<std::string> &extra_dirs) {
  absl::StatusOr<Listing> listing = List(tree, program, extra_dirs);
  if (!listing.ok()) return listing.status();
  std::string prefix = absl::StrCat(tree, "/");
  std::vector<std::string> found;
  for (const std::string &line : listing->lines) {
    std::string_view where = ResolvedPath(line);
    if (absl::StartsWith(where, prefix)) {
      found.emplace_back(where.substr(prefix.size()));
    }
  }
  return found;
}

absl::StatusOr<std::vector<std::string>> Problems(
    std::string_view tree, std::string_view program,
    const std::vector<std::string> &extra_dirs) {
  absl::StatusOr<bool> dynamic = NeedsLoader(absl::StrCat(tree, "/", program));
  if (!dynamic.ok()) {
    return dynamic.status();
  }
  if (!*dynamic) {
    return std::vector<std::string>();
  }
  absl::StatusOr<Listing> listing = List(tree, program, extra_dirs);
  if (!listing.ok()) return listing.status();
  std::string prefix = absl::StrCat(tree, "/");
  std::vector<std::string> problems;
  for (const std::string &line : listing->lines) {
    std::string_view where = ResolvedPath(line);
    if (absl::StrContains(line, "not found")) {
      problems.push_back(absl::StrCat(program, ": ", line));
    } else if (!where.empty() && !absl::StartsWith(where, prefix)) {
      problems.push_back(
          absl::StrCat(program, ": resolves outside the tree: ", line));
    }
  }
  if (listing->exit_code != 0 && problems.empty()) {
    problems.push_back(absl::StrCat(program, ": ld.so --list exited ",
                                    listing->exit_code, ": ",
                                    absl::StrJoin(listing->lines, " | ")));
  }
  return problems;
}

namespace {

// Whether the link at `relative` in `tree` is how a sandbox stages the tree:
// an absolute link to the same relative path in the real tree. A link the
// tree itself holds (an alias of a program or a library) is not, where the
// tree's files are real; a sandbox may stage such an alias the same way, and
// then the file it names is checked twice, which passes nothing it fails.
bool IsStagingLink(std::string_view tree, std::string_view relative) {
  absl::StatusOr<std::string> target =
      syscalls::readlink(absl::StrCat(tree, "/", relative));
  return target.ok() && target->starts_with('/') &&
         absl::EndsWith(*target, absl::StrCat("/", relative));
}

}  // namespace

absl::StatusOr<std::vector<std::string>> ElfPrograms(std::string_view tree) {
  std::vector<std::string> programs;
  for (const char *directory : {"usr/bin", "usr/sbin"}) {
    fs::path full = fs::path(tree) / directory;
    std::error_code error;
    if (!fs::is_directory(full, error)) continue;
    for (const fs::directory_entry &entry : fs::directory_iterator(full)) {
      // A link of the tree's own (an alias) is not a program of its own; a
      // sandbox's staging link (absolute, to the same path in the real tree)
      // is the program itself.
      std::string relative =
          absl::StrCat(directory, "/", entry.path().filename().string());
      if (entry.is_symlink() && !IsStagingLink(tree, relative)) continue;
      if (!entry.is_regular_file()) continue;
      std::ifstream in(entry.path(), std::ios::binary);
      char magic[kElfMagic.size()] = {};
      in.read(magic, sizeof(magic));
      if (std::string_view(magic, sizeof(magic)) == kElfMagic) {
        programs.push_back(relative);
      }
    }
  }
  std::sort(programs.begin(), programs.end());
  return programs;
}

}  // namespace dcfs

namespace dcfs {

absl::StatusOr<std::vector<std::string>> SharedObjects(std::string_view tree,
                                                       std::string_view spec) {
  std::vector<std::string> found;
  std::string_view directory = spec;
  std::string_view prefix;
  size_t at = spec.find('@');
  bool recursive = at == std::string_view::npos;
  if (!recursive) {
    directory = spec.substr(0, at);
    prefix = spec.substr(at + 1);
  }
  fs::path root = fs::path(tree) / directory;
  std::error_code error;
  if (!fs::is_directory(root, error)) {
    return absl::NotFoundError(absl::StrCat("no directory ", root.string()));
  }
  auto consider = [&](const fs::directory_entry &entry) {
    std::string name = entry.path().filename().string();
    std::string relative = entry.path().lexically_relative(tree).string();
    if ((entry.is_symlink() && !IsStagingLink(tree, relative)) ||
        !entry.is_regular_file() || !absl::StrContains(name, ".so") ||
        !absl::StartsWith(name, prefix)) {
      return;
    }
    found.push_back(relative);
  };
  if (recursive) {
    for (const fs::directory_entry &entry :
         fs::recursive_directory_iterator(root)) {
      consider(entry);
    }
  } else {
    for (const fs::directory_entry &entry : fs::directory_iterator(root)) {
      consider(entry);
    }
  }
  std::sort(found.begin(), found.end());
  return found;
}

}  // namespace dcfs
