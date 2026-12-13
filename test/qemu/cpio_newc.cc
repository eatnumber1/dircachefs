// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
#include "test/qemu/cpio_newc.h"

#include <cstdint>
#include <map>
#include <string>
#include <string_view>

#include "absl/strings/str_cat.h"
#include "absl/strings/str_format.h"

namespace dcfs::cpio {
namespace {

constexpr unsigned kDirectory = 040755;
constexpr unsigned kExecutable = 0100755;

void Pad(std::string *archive) {
  archive->append((4 - archive->size() % 4) % 4, '\0');
}

}  // namespace

void AddEntry(std::string *archive, std::string_view name, unsigned mode,
              std::string_view data) {
  const std::uint32_t inode = 0x7e000000 + archive->size() / 4 + 1;
  absl::StrAppendFormat(archive,
                        "070701%08x%08x%08x%08x%08x%08x%08x%08x%08x%08x%08x"
                        "%08x%08x",
                        inode, mode, 0, 0, 1, 0, data.size(), 0, 0, 0, 0,
                        name.size() + 1, 0);
  archive->append(name).push_back('\0');
  Pad(archive);
  archive->append(data);
  Pad(archive);
}

void AddTrailer(std::string *archive) {
  AddEntry(archive, "TRAILER!!!", 0, "");
}

std::string ScriptsArchive(const std::map<std::string, std::string> &scripts) {
  std::string archive;
  AddEntry(&archive, "tests", kDirectory, "");
  for (const auto &[name, text] : scripts) {
    AddEntry(&archive, absl::StrCat("tests/", name), kExecutable, text);
  }
  AddTrailer(&archive);
  return archive;
}

}  // namespace dcfs::cpio
