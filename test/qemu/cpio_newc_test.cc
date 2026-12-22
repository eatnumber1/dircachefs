// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
// Host test of cpio_newc.h: the archive of a test's guest scripts is what the
// kernel's unpacker reads, entry by entry (init/initramfs.c: a 110-byte ASCII
// header of the magic and thirteen eight-digit hex fields, the name and the
// data, each padded to four bytes), and the same scripts make the same bytes.
#include "test/qemu/cpio_newc.h"

#include <cstddef>
#include <string>
#include <string_view>
#include <vector>

#include "absl/container/btree_map.h"
#include "absl/container/btree_set.h"
#include "absl/strings/numbers.h"
#include "absl/strings/str_cat.h"
#include "gtest/gtest.h"

namespace dcfs {
namespace {

constexpr std::string_view kMagic = "070701";
constexpr size_t kFieldWidth = 8;
constexpr size_t kHeaderBytes = 110;
constexpr size_t kAlignment = 4;
// The header's fields, counted from the one after the magic.
constexpr size_t kModeField = 1;
constexpr size_t kSizeField = 6;
constexpr size_t kNameSizeField = 11;

// `at` rounded up to the next multiple of kAlignment.
size_t Aligned(size_t at) {
  return (at + kAlignment - 1) / kAlignment * kAlignment;
}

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
    EXPECT_TRUE(absl::SimpleHexAtoi(
        archive.substr(at + kMagic.size() + (kFieldWidth * index), kFieldWidth),
        &value));
    return value;
  };
  while (at < archive.size()) {
    if (archive.substr(at, kMagic.size()) != kMagic) {
      *problem = absl::StrCat("no magic at ", at);
      return entries;
    }
    unsigned mode = field(kModeField);
    unsigned size = field(kSizeField);
    unsigned name_size = field(kNameSizeField);
    std::string name(archive.substr(at + kHeaderBytes, name_size - 1));
    size_t data_at = Aligned(at + kHeaderBytes + name_size);
    entries.push_back({.name = name,
                       .mode = mode,
                       .data = std::string(archive.substr(data_at, size))});
    at = Aligned(data_at + size);
    if (name == "TRAILER!!!") break;
  }
  if (at != archive.size()) *problem = "bytes after the trailer";
  return entries;
}

TEST(ScriptsArchive, IsTheDirectoryTheScriptsAndTheTrailer) {
  std::string archive =
      ScriptsArchive({{"lib.sh", "echo lib\n"}, {"cancel.sh", ". lib.sh\n"}});
  std::string problem;
  std::vector<Entry> entries = Read(archive, &problem);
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
  EXPECT_EQ(archive.size() % kAlignment, 0u);
}

TEST(ScriptsArchive, IsTheSameBytesForTheSameScripts) {
  absl::btree_map<std::string, std::string> scripts = {{"a.sh", "a"},
                                                       {"b.sh", "bb"}};
  EXPECT_EQ(ScriptsArchive(scripts), ScriptsArchive(scripts));
}

TEST(ScriptsArchive, GivesEveryEntryAnInodeOfItsOwn) {
  std::string archive = ScriptsArchive({{"a.sh", ""}, {"b.sh", ""}});
  absl::btree_set<std::string> inodes;
  for (size_t at = archive.find(kMagic); at != std::string::npos;
       at = archive.find(kMagic, at + kMagic.size())) {
    inodes.insert(archive.substr(at + kMagic.size(), kFieldWidth));
  }
  EXPECT_GE(inodes.size(), 4u);
}

}  // namespace
}  // namespace dcfs
