// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
#include "test/qemu/fstools_archive.h"

#include <elf.h>

#include <algorithm>
#include <cstddef>
#include <cstdint>
#include <iterator>
#include <span>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

#include "absl/container/btree_set.h"
#include "absl/status/status.h"
#include "absl/status/status_macros.h"
#include "absl/status/statusor.h"
#include "absl/strings/str_cat.h"
#include "bedrock/span_of.h"
#include "bedrock/status.h"
#include "bedrock/testonly/files.h"
#include "test/qemu/cpio_newc.h"

namespace dcfs {
namespace {

constexpr std::string_view kPrefix = "opt/fstools";
constexpr std::string_view kToolDirectory = "usr/sbin";
constexpr std::string_view kTools[] = {"mke2fs", "mkfs.xfs", "mkfs.btrfs"};
constexpr std::string_view kLibraryDirectories[] = {"usr/lib/x86_64-linux-gnu",
                                                    "usr/lib"};
constexpr std::string_view kLoader = "ld-linux-x86-64.so.2";

constexpr unsigned kDirectory = 040755;
constexpr unsigned kExecutable = 0100755;
constexpr unsigned kReadable = 0100644;

// The `index`th T of the table at `offset` in `file`.
template <typename T>
absl::StatusOr<T> TableEntry(std::string_view file, uint64_t offset,
                             uint64_t index) {
  if (offset > file.size() ||
      index >= (file.size() - offset) / sizeof(T)) {
    return InvalidArgumentErrorBuilder() << "an ELF table past the file's end";
  }
  return Load<T>(
      std::span<const char>(file).subspan(offset + (index * sizeof(T))));
}

// An archive being made, which has each directory before what is in it.
class ArchiveWriter {
 public:
  void Add(std::string_view path, unsigned mode, std::string_view data) {
    for (size_t slash = path.find('/'); slash != std::string_view::npos;
         slash = path.find('/', slash + 1)) {
      std::string_view directory = path.substr(0, slash);
      if (directories_.emplace(directory).second) {
        CpioAddEntry(&archive_, directory, kDirectory, "");
      }
    }
    CpioAddEntry(&archive_, path, mode, data);
  }

  std::string Finish() && {
    CpioAddTrailer(&archive_);
    return std::move(archive_);
  }

 private:
  std::string archive_;
  absl::btree_set<std::string> directories_;
};

// A library, and the file that names it.
struct Need {
  std::string wanter;
  std::string library;
};

struct FoundLibrary {
  std::string path;  // in the tree
  std::string contents;
};

absl::StatusOr<FoundLibrary> FindLibrary(std::string_view tree,
                                         const Need &need) {
  for (std::string_view directory : kLibraryDirectories) {
    std::string path = absl::StrCat(directory, "/", need.library);
    absl::StatusOr<std::string> contents =
        ReadFileToString(absl::StrCat(tree, "/", path));
    if (contents.ok()) {
      return FoundLibrary{.path = std::move(path),
                          .contents = *std::move(contents)};
    }
    if (!absl::IsNotFound(contents.status())) return contents.status();
  }
  return NotFoundErrorBuilder() << need.wanter << " needs " << need.library
                                << ", which is not in the tree";
}

absl::Status AddNeeds(std::string_view wanter, std::string_view contents,
                      std::vector<Need> &needs) {
  ASSIGN_OR_RETURN(std::vector<std::string> libraries,
                   NeededLibraries(contents), _ << "in " << wanter);
  for (std::string &library : libraries) {
    needs.push_back({.wanter = std::string(wanter),
                     .library = std::move(library)});
  }
  return absl::OkStatus();
}

}  // namespace

absl::StatusOr<std::vector<std::string>> NeededLibraries(
    std::string_view file) {
  std::vector<std::string> names;
  if (file.size() < sizeof(Elf64_Ehdr) || !file.starts_with(ELFMAG) ||
      file[EI_CLASS] != ELFCLASS64) {
    return names;
  }
  auto header = Load<Elf64_Ehdr>(file);
  for (uint64_t i = 0; i < header.e_shnum; ++i) {
    ASSIGN_OR_RETURN(Elf64_Shdr section,
                     TableEntry<Elf64_Shdr>(file, header.e_shoff, i));
    if (section.sh_type != SHT_DYNAMIC) continue;
    ASSIGN_OR_RETURN(
        Elf64_Shdr strings,
        TableEntry<Elf64_Shdr>(file, header.e_shoff, section.sh_link));
    for (uint64_t j = 0; j < section.sh_size / sizeof(Elf64_Dyn); ++j) {
      ASSIGN_OR_RETURN(Elf64_Dyn entry,
                       TableEntry<Elf64_Dyn>(file, section.sh_offset, j));
      if (entry.d_tag != DT_NEEDED) continue;
      uint64_t start = strings.sh_offset + entry.d_un.d_val;
      size_t end = file.find('\0', start);
      if (end == std::string_view::npos) {
        return InvalidArgumentErrorBuilder()
               << "a library's name past the file's end";
      }
      names.emplace_back(file.substr(start, end - start));
    }
  }
  return names;
}

absl::StatusOr<std::string> FstoolsArchive(std::string_view tree,
                                           std::string_view mke2fs_conf) {
  ArchiveWriter archive;
  std::vector<Need> needs = {
      {.wanter = "the loader", .library = std::string(kLoader)}};
  for (std::string_view tool : kTools) {
    std::string path = absl::StrCat(kToolDirectory, "/", tool);
    ASSIGN_OR_RETURN(std::string contents,
                     ReadFileToString(absl::StrCat(tree, "/", path)));
    archive.Add(absl::StrCat(kPrefix, "/", path), kExecutable, contents);
    RETURN_IF_ERROR(AddNeeds(tool, contents, needs));
  }
  absl::btree_set<std::string> stored;
  while (!needs.empty()) {
    Need need = std::move(needs.back());
    needs.pop_back();
    if (!stored.insert(need.library).second) continue;
    ASSIGN_OR_RETURN(FoundLibrary found, FindLibrary(tree, need));
    archive.Add(absl::StrCat(kPrefix, "/", found.path), kExecutable,
                found.contents);
    RETURN_IF_ERROR(AddNeeds(need.library, found.contents, needs));
  }
  ASSIGN_OR_RETURN(std::string profile, ReadFileToString(mke2fs_conf));
  archive.Add(absl::StrCat(kPrefix, "/etc/mke2fs.conf"), kReadable, profile);
  return std::move(archive).Finish();
}

}  // namespace dcfs
