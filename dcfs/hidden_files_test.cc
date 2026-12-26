// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
#include "dcfs/hidden_files.h"

#include <cstdint>
#include <string>

#include "dcfs/hidden_names.h"
#include "gtest/gtest.h"

namespace dcfs {
namespace {

HiddenFile File(uint8_t directory, const std::string &name, uint64_t ino) {
  return {.directory = {.handle_type = 1, .bytes = {directory}},
          .name = name,
          .ino = ino};
}

// Each name counts once, for its own file, until it goes.
TEST(HiddenFilesTest, CountsTheNamesOfEachFile) {
  HiddenFiles files{HiddenNameKey{}};
  EXPECT_EQ(files.LinksOf(1), 0u);
  files.Add(File(1, "a", 1));
  files.Add(File(1, "a", 1));
  EXPECT_EQ(files.LinksOf(1), 1u);
  files.Add(File(1, "b", 1));
  files.Add(File(2, "a", 1));
  files.Add(File(1, "c", 2));
  EXPECT_EQ(files.LinksOf(1), 3u);
  EXPECT_EQ(files.LinksOf(2), 1u);
  files.Remove(File(1, "a", 1));
  files.Remove(File(1, "a", 1));
  EXPECT_EQ(files.LinksOf(1), 2u);
  files.Remove(File(1, "b", 1));
  files.Remove(File(2, "a", 1));
  EXPECT_EQ(files.LinksOf(1), 0u);
  EXPECT_EQ(files.LinksOf(2), 1u);
}

}  // namespace
}  // namespace dcfs
