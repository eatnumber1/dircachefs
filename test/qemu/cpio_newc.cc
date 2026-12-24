// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
#include "test/qemu/cpio_newc.h"

#include <cstddef>
#include <cstdint>
#include <string>
#include <string_view>

#include "absl/container/btree_map.h"
#include "absl/strings/str_cat.h"
#include "absl/strings/str_format.h"

namespace dcfs {
namespace {

constexpr unsigned kDirectory = 040755;
constexpr unsigned kExecutable = 0100755;
// newc pads the header and the data of each entry to 4 bytes.
constexpr std::size_t kAlignment = 4;
// The first inode number an entry gets; the archive's size in words adds.
constexpr std::uint32_t kFirstInode = 0x7e000000;

void Pad(std::string *archive) {
  archive->append((kAlignment - (archive->size() % kAlignment)) % kAlignment,
                  '\0');
}

}  // namespace

void CpioAddEntry(std::string *archive, std::string_view name, unsigned mode,
                  std::string_view data) {
  auto inode = static_cast<std::uint32_t>(kFirstInode +
                                          (archive->size() / kAlignment) + 1);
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

void CpioAddTrailer(std::string *archive) {
  CpioAddEntry(archive, "TRAILER!!!", 0, "");
}

std::string ScriptsArchive(
    const absl::btree_map<std::string, std::string> &scripts,
    const absl::btree_map<std::string, std::string> &helpers) {
  std::string archive;
  CpioAddEntry(&archive, "tests", kDirectory, "");
  for (const auto &[name, text] : scripts) {
    CpioAddEntry(&archive, absl::StrCat("tests/", name), kExecutable, text);
  }
  if (!helpers.empty()) CpioAddEntry(&archive, "bin", kDirectory, "");
  for (const auto &[name, bytes] : helpers) {
    CpioAddEntry(&archive, absl::StrCat("bin/", name), kExecutable, bytes);
  }
  CpioAddTrailer(&archive);
  return archive;
}

}  // namespace dcfs
