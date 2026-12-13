// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
// Host test of cpio_newc.h: the archive of a test's guest scripts is what the
// kernel's unpacker reads, entry by entry (init/initramfs.c: a 110-byte ASCII
// header of the magic and thirteen eight-digit hex fields, the name and the
// data, each padded to four bytes), and the same scripts make the same bytes.
#include "test/qemu/cpio_newc.h"

#include <map>
#include <set>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

#include "absl/strings/numbers.h"
#include "absl/strings/str_cat.h"
#include "gmock/gmock.h"
#include "gtest/gtest.h"

namespace dcfs::cpio {
namespace {

struct Entry {
  std::string name;
  unsigned mode;
  std::string data;
};

// Reads an archive as the kernel does, or says what is wrong with it.
std::vector<Entry> Read(std::string_view archive, std::string *problem) {
  std::vector<Entry> entries;
  size_t at = 0;
  auto field = [&](size_t index) {
    unsigned value = 0;
    EXPECT_TRUE(
        absl::SimpleHexAtoi(archive.substr(at + 6 + 8 * index, 8), &value));
    return value;
  };
  while (at < archive.size()) {
    if (archive.substr(at, 6) != "070701") {
      *problem = absl::StrCat("no magic at ", at);
      return entries;
    }
    const unsigned mode = field(1), size = field(6), name_size = field(11);
    std::string name(archive.substr(at + 110, name_size - 1));
    size_t data_at = (at + 110 + name_size + 3) / 4 * 4;
    entries.push_back({name, mode, std::string(archive.substr(data_at, size))});
    at = (data_at + size + 3) / 4 * 4;
    if (name == "TRAILER!!!") break;
  }
  if (at != archive.size()) *problem = "bytes after the trailer";
  return entries;
}

TEST(ScriptsArchive, IsTheDirectoryTheScriptsAndTheTrailer) {
  const std::string archive =
      ScriptsArchive({{"lib.sh", "echo lib\n"}, {"cancel.sh", ". lib.sh\n"}});
  std::string problem;
  const std::vector<Entry> entries = Read(archive, &problem);
  EXPECT_EQ(problem, "");
  ASSERT_EQ(entries.size(), 4u);
  EXPECT_EQ(entries[0].name, "tests");
  EXPECT_EQ(entries[0].mode, 040755u);
  EXPECT_EQ(entries[1].name, "tests/cancel.sh");
  EXPECT_EQ(entries[1].mode, 0100755u);
  EXPECT_EQ(entries[1].data, ". lib.sh\n");
  EXPECT_EQ(entries[2].name, "tests/lib.sh");
  EXPECT_EQ(entries[2].data, "echo lib\n");
  EXPECT_EQ(entries[3].name, "TRAILER!!!");
  EXPECT_EQ(archive.size() % 4, 0u);
}

TEST(ScriptsArchive, IsTheSameBytesForTheSameScripts) {
  const std::map<std::string, std::string> scripts = {{"a.sh", "a"},
                                                      {"b.sh", "bb"}};
  EXPECT_EQ(ScriptsArchive(scripts), ScriptsArchive(scripts));
}

TEST(ScriptsArchive, GivesEveryEntryAnInodeOfItsOwn) {
  std::string archive = ScriptsArchive({{"a.sh", ""}, {"b.sh", ""}});
  std::set<std::string> inodes;
  for (size_t at = archive.find("070701"); at != std::string::npos;
       at = archive.find("070701", at + 6)) {
    inodes.insert(archive.substr(at + 6, 8));
  }
  EXPECT_GE(inodes.size(), 4u);
}

}  // namespace
}  // namespace dcfs::cpio
