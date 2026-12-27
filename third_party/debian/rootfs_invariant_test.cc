// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
// The real image ($IMAGE) holds each file of the tar it was made from ($TAR),
// as that file's header has it.
#include <sys/types.h>

#include <cstddef>
#include <cstdint>
#include <string>
#include <vector>

#include "absl/algorithm/container.h"
#include "absl/container/btree_map.h"
#include "absl/container/btree_set.h"
#include "bedrock/testonly/assert_ok_and_assign.h"
#include "gmock/gmock.h"
#include "gtest/gtest.h"
#include "third_party/debian/image_inodes.h"
#include "third_party/debian/rootfs_expectation.h"
#include "third_party/debian/tar_entries.h"
#include "tools/script_test.h"

namespace dcfs {
namespace {

using ::testing::Gt;
using ::testing::IsEmpty;
using ::testing::SizeIs;

TEST(RootfsInvariantTest, TheImageIsAsTheTarSays) {
  ASSERT_OK_AND_ASSIGN(std::string tar,
                       ScriptReadFile(ScriptPathFromEnv("TAR")));
  ASSERT_OK_AND_ASSIGN(std::vector<TarEntry> entries, ReadTar(tar));
  ASSERT_OK_AND_ASSIGN(RootfsExpectation expected, ExpectedOf(entries));
  std::vector<std::string> paths;
  paths.reserve(expected.inodes.size());
  for (const auto &[path, inode] : expected.inodes) paths.push_back(path);
  // Fewer is a tar that was not understood.
  constexpr size_t kFewestPaths = 7000;
  ASSERT_THAT(paths, SizeIs(Gt(kFewestPaths)));
  using Inodes = absl::btree_map<std::string, ImageInode>;
  ASSERT_OK_AND_ASSIGN(Inodes inodes,
                       ImageInodes(ScriptPathFromEnv("DEBUGFS"),
                                   ScriptPathFromEnv("IMAGE"), paths));
  EXPECT_THAT(Differences(expected, inodes), IsEmpty());

  absl::btree_map<uint32_t, std::vector<std::string>> names;
  for (const auto &[path, inode] : inodes) {
    if (inode.type != "directory") names[inode.number].push_back(path);
  }
  absl::btree_set<std::vector<std::string>> hard_links;
  for (const auto &[number, paths_of_it] : names) {
    if (paths_of_it.size() > 1) hard_links.insert(paths_of_it);
  }
  EXPECT_EQ(hard_links, expected.hard_links);

  // The two that a builder without privilege loses.
  EXPECT_EQ(inodes["usr/bin/mount"].mode, 04755);
  constexpr gid_t kShadow = 42;
  EXPECT_TRUE(absl::c_any_of(
      inodes, [](const auto &inode) { return inode.second.gid == kShadow; }));
}

}  // namespace
}  // namespace dcfs
