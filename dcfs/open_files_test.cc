// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
// OpenFiles by itself: its counts, its handles and what it refuses. That each
// open's descriptors and registration end is dir_cache_fs_open_test.cc's.
#include "dcfs/open_files.h"

#include <cstdint>
#include <optional>
#include <utility>
#include <vector>

#include "absl/status/status.h"
#include "absl/status/status_matchers.h"
#include "bedrock/fd.h"
#include "bedrock/testonly/assert_ok_and_assign.h"
#include "dcfs/held.h"
#include "dcfs/metadata_cache.h"
#include "gmock/gmock.h"
#include "gtest/gtest.h"

namespace dcfs {
namespace {

using ::absl_testing::IsOk;
using ::absl_testing::StatusIs;
using ::testing::ElementsAre;
using ::testing::HasSubstr;
using ::testing::IsEmpty;
using ::testing::IsNull;
using ::testing::Ne;
using ::testing::NotNull;

constexpr InodeId kFile = 2;
constexpr InodeId kOther = 3;

// A file that counts `refs` opens, `writable_refs` of which may write.
BackingFile Counting(int refs, int writable_refs) {
  return BackingFile{.fd = HeldFd(FileDescriptor()),
                     .backing_id = std::nullopt,
                     .writable_refs = writable_refs,
                     .refs = refs};
}

std::vector<InodeId> InodesOfOpens(const OpenFiles &files) {
  std::vector<InodeId> inodes;
  files.ForEachOpen([&](const OpenFile &open) { inodes.push_back(open.ino); });
  return inodes;
}

TEST(OpenFilesTest, AnOpenIsFoundByItsHandleWithItsFile) {
  OpenFiles files;
  Held<BackingFile> added = files.Add(kFile, Counting(1, 1));
  uint64_t handle = files.Open(OpenFile{.ino = kFile, .writable = true});
  ASSERT_OK_AND_ASSIGN(OpenFiles::Found found, files.Find(handle));
  EXPECT_EQ(found.open.ino, kFile);
  EXPECT_TRUE(found.open.writable);
  EXPECT_EQ(found.file, added);
  EXPECT_EQ(files.FileOf(kFile), added);
  EXPECT_EQ(std::as_const(files).FileOf(kFile), added);
  EXPECT_THAT(files.FileOf(kOther), IsNull());
  EXPECT_THAT(std::as_const(files).FileOf(kOther), IsNull());
}

// Files, directories and what has no entry here share one sequence.
TEST(OpenFilesTest, NoHandleIsGivenTwice) {
  OpenFiles files;
  files.Add(kFile, Counting(1, 0));
  uint64_t file = files.Open(OpenFile{.ino = kFile});
  uint64_t directory = files.Open(OpenDirectory{.ino = kOther});
  uint64_t neither = files.NewHandle();
  EXPECT_THAT(directory, Ne(file));
  EXPECT_THAT(neither, Ne(file));
  EXPECT_THAT(neither, Ne(directory));
  ASSERT_THAT(files.Close(file), IsOk());
  uint64_t next = files.Open(OpenFile{.ino = kFile});
  EXPECT_THAT(next, Ne(file));
  EXPECT_THAT(next, Ne(neither));
  EXPECT_THAT(files.DirectoryOf(file), IsNull());
  EXPECT_THAT(files.Find(directory), StatusIs(absl::StatusCode::kInternal));
}

TEST(OpenFilesTest, WhatOnlyWritersUseGoesWithTheLastOfThem) {
  constexpr int kOpens = 3;
  constexpr int kWriters = 2;
  OpenFiles files;
  Held<BackingFile> held = files.Add(kFile, Counting(kOpens, kWriters));
  BackingFile &file = *held;
  uint64_t reader = files.Open(OpenFile{.ino = kFile});
  uint64_t writer = files.Open(OpenFile{.ino = kFile, .writable = true});
  uint64_t last_writer = files.Open(OpenFile{.ino = kFile, .writable = true});
  file.capability_removed = true;

  ASSERT_THAT(files.Close(writer), IsOk());
  EXPECT_EQ(file.refs, 2);
  EXPECT_EQ(file.writable_refs, 1);
  EXPECT_TRUE(file.capability_removed);

  ASSERT_THAT(files.Close(last_writer), IsOk());
  EXPECT_EQ(file.writable_refs, 0);
  EXPECT_FALSE(file.capability_removed);

  // The last open of all leaves the file to the caller.
  file.capability_removed = true;
  ASSERT_THAT(files.Close(reader), IsOk());
  EXPECT_EQ(file.refs, 0);
  EXPECT_TRUE(file.capability_removed);
  EXPECT_THAT(InodesOfOpens(files), IsEmpty());
  EXPECT_THAT(files.Ids(), ElementsAre(kFile));
  files.Erase(kFile);
  EXPECT_THAT(files.Ids(), IsEmpty());
}

TEST(OpenFilesTest, ABrokenCountIsRefused) {
  OpenFiles files;
  EXPECT_THAT(files.Find(1), StatusIs(absl::StatusCode::kInternal,
                                      HasSubstr("unknown handle 1")));
  EXPECT_THAT(files.Close(1), StatusIs(absl::StatusCode::kInternal,
                                       HasSubstr("unknown handle 1")));
  uint64_t handle = files.Open(OpenFile{.ino = kFile, .writable = true});
  EXPECT_THAT(files.Find(handle),
              StatusIs(absl::StatusCode::kInternal,
                       HasSubstr("inode 2 with no BackingFile")));
  files.Add(kFile, Counting(0, 0));
  EXPECT_THAT(files.Close(handle),
              StatusIs(absl::StatusCode::kInternal,
                       HasSubstr("refs underflow for inode 2")));
  files.Add(kOther, Counting(1, 0));
  uint64_t uncounted = files.Open(OpenFile{.ino = kOther, .writable = true});
  EXPECT_THAT(files.Close(uncounted),
              StatusIs(absl::StatusCode::kInternal,
                       HasSubstr("writable_refs underflow for inode 3")));
}

TEST(OpenFilesTest, OnlyTheOpensOfAFileThatIsGoneAreDropped) {
  OpenFiles files;
  files.Add(kOther, Counting(1, 0));
  files.Add(kFile, Counting(2, 0));
  files.Open(OpenFile{.ino = kFile});
  uint64_t kept = files.Open(OpenFile{.ino = kOther});
  files.Open(OpenFile{.ino = kFile});
  EXPECT_THAT(files.Ids(), ElementsAre(kFile, kOther));
  EXPECT_THAT(InodesOfOpens(files), ElementsAre(kFile, kOther, kFile));
  files.Erase(kFile);
  files.DropOpensOfNoFile();
  EXPECT_THAT(InodesOfOpens(files), ElementsAre(kOther));
  EXPECT_THAT(files.Find(kept), IsOk());
  files.Clear();
  EXPECT_THAT(files.Ids(), IsEmpty());
  EXPECT_THAT(InodesOfOpens(files), IsEmpty());
}

TEST(OpenFilesTest, AFileThatWasNotRegisteredIsNotSaidToHaveBeen) {
  OpenFiles files;
  Held<BackingFile> file = files.Add(kFile, Counting(1, 0));
  files.EndPassthrough();
  EXPECT_FALSE(file->passthrough_ended);
}

TEST(OpenFilesTest, ADirectoryIsOpenUntilItsLastHandleIsClosed) {
  constexpr uint64_t kErrorsSeen = 5;
  OpenFiles files;
  uint64_t first = files.Open(OpenDirectory{.ino = kFile});
  uint64_t second =
      files.Open(OpenDirectory{.ino = kFile, .write_errors_seen = kErrorsSeen});
  ASSERT_THAT(files.DirectoryOf(second), NotNull());
  EXPECT_EQ(files.DirectoryOf(second)->write_errors_seen, kErrorsSeen);
  files.CloseDirectory(first);
  EXPECT_THAT(files.DirectoryOf(first), IsNull());
  EXPECT_TRUE(files.IsDirectoryOpen(kFile));
  EXPECT_FALSE(files.IsDirectoryOpen(kOther));
  files.CloseDirectory(second);
  EXPECT_FALSE(files.IsDirectoryOpen(kFile));
  files.CloseDirectory(second);  // As a mountpoint's, which has no entry.
}

}  // namespace
}  // namespace dcfs
