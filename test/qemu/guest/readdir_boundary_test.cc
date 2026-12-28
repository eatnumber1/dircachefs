// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
// READDIR and READDIRPLUS stop adding entries exactly when the next one would
// not fit in the reply, and the call at the offset they return goes on from
// there: a directory that no single reply can hold is listed through dcfs with
// each entry once, as on the backing filesystem. What a listing costs is
// ReaddirWorkTest's (dcfs/dir_cache_fs_listing_test.cc), which counts SQLite's
// steps.
// The comments name the checks of the shell script this replaced.
#include <fcntl.h>
#include <sys/types.h>

#include <cstddef>
#include <cstdint>
#include <memory>
#include <span>
#include <string>
#include <string_view>
#include <vector>

#include "absl/base/nullability.h"
#include "absl/container/btree_map.h"
#include "absl/status/status_macros.h"
#include "absl/status/status_matchers.h"
#include "absl/status/statusor.h"
#include "absl/strings/str_cat.h"
#include "absl/strings/str_format.h"
#include "bedrock/backing_syscalls.h"
#include "bedrock/dirents.h"
#include "bedrock/fd.h"
#include "bedrock/testonly/assert_ok_and_assign.h"
#include "bedrock/testonly/files.h"
#include "gmock/gmock.h"
#include "gtest/gtest.h"
#include "test/qemu/guest/dcfs_mount.h"
#include "test/qemu/guest/guest.h"

namespace dcfs {
namespace {

using ::absl_testing::IsOk;
using ::absl_testing::IsOkAndHolds;
using ::testing::Eq;

// chosen: far more names than fit in one reply, however large the buffer the
// kernel gives it (Linux v6.18: up to 256 pages).
constexpr size_t kEntries = 6000;
// chosen: more than one record of any name here.
constexpr size_t kBufferBytes = 4096;
// A record of "." or "..": the 19 bytes before the name, the name and its NUL,
// rounded up to 8. It is all the first call of a small first read has room for.
constexpr size_t kOneDotRecordBytes = 24;

using Inodes = absl::btree_map<std::string, uint64_t>;

// The inode numbers of `directory`'s "." and "..", from getdents64 calls of
// kBufferBytes after a first one of `first_bytes`.
absl::StatusOr<Inodes> Dots(std::string_view directory, size_t first_bytes) {
  ASSIGN_OR_RETURN(FileDescriptor fd, BackingOpenat(DirFd::kCwd, directory,
                                                    O_RDONLY | O_DIRECTORY));
  Inodes dots;
  std::vector<char> buffer(kBufferBytes);
  size_t room = first_bytes;
  while (true) {
    ASSIGN_OR_RETURN(ssize_t n, BackingGetdents64(fd, buffer.data(), room));
    if (n == 0) return dots;
    RETURN_IF_ERROR(ForEveryDirent(
        std::span<const char>(buffer).first(static_cast<size_t>(n)),
        [&](const Dirent &dirent) {
          if (dirent.name == "." || dirent.name == "..") {
            dots.emplace(dirent.name, dirent.ino);
          }
        }));
    room = buffer.size();
  }
}

class ReaddirBoundaryTest : public ::testing::Test {
 protected:
  // mount.
  void SetUp() override {
    ASSERT_THAT(Mkdir(source_), IsOk());
    ASSERT_OK_AND_ASSIGN(mount_, StartDcfsMount({.source = source_,
                                                 .mountpoint = "/mnt",
                                                 .cache_db = cache_}));
  }

  void TearDown() override {
    if (mount_ != nullptr) EXPECT_THAT(mount_->Unmount(), IsOk());
  }

  std::string name_ =
      ::testing::UnitTest::GetInstance()->current_test_info()->name();
  std::string source_ = absl::StrCat(TestTmp(), "/", name_);
  std::string cache_ = absl::StrCat("/cache/", name_, ".db");
  std::unique_ptr<DaemonMount> absl_nullable mount_;
};

// listing-count, listing-matches-exactly, no-duplicate-entries,
// find-sees-all-entries. The files are made through dcfs, so that it knows the
// listing whole before the first read of it.
TEST_F(ReaddirBoundaryTest, AListingOfManyRepliesHasEachEntryOnce) {
  ASSERT_THAT(Mkdir("/mnt/many"), IsOk());
  std::vector<std::string> names;
  names.reserve(kEntries);
  for (size_t i = 0; i < kEntries; ++i) {
    names.push_back(absl::StrFormat("file-%05d-the-quick-brown-fox-jumped", i));
    ASSERT_THAT(WriteFile(absl::StrCat("/mnt/many/", names.back())), IsOk());
  }
  EXPECT_THAT(ListDirectory("/mnt/many"), IsOkAndHolds(Eq(names)));
  EXPECT_THAT(ListDirectory(absl::StrCat(source_, "/many")),
              IsOkAndHolds(Eq(names)));
  // Again from dcfs alone, with nothing of it in the kernel, and each entry
  // looked at as find(1) does.
  ASSERT_THAT(DropCachesQuiesced(source_), IsOk());
  std::vector<std::string> paths;
  paths.reserve(kEntries);
  for (std::string_view name : names) {
    paths.push_back(absl::StrCat("/mnt/many/", name));
  }
  EXPECT_THAT(ListTree("/mnt/many"), IsOkAndHolds(Eq(paths)));
}

// dot-inodes: "." and ".." have the backing inode numbers (".." of the root is
// the root itself). dcfs puts them first in its first reply, so the first call
// on it has room for one record alone: the kernel uses READDIRPLUS at offset 0
// only, so the rest comes from READDIR too, and both of dcfs's answers are
// seen. A plain directory may return any entry first, which need not fit, so
// the source is read with whole buffers.
TEST_F(ReaddirBoundaryTest, TheDotsHaveTheBackingInodeNumbers) {
  ASSERT_THAT(Mkdir("/mnt/d1"), IsOk());
  ASSERT_THAT(Mkdir("/mnt/d1/d2"), IsOk());
  for (std::string_view directory : {"", "/d1", "/d1/d2"}) {
    SCOPED_TRACE(directory);
    ASSERT_OK_AND_ASSIGN(Inodes backing,
                         Dots(absl::StrCat(source_, directory), kBufferBytes));
    if (directory.empty()) backing[".."] = backing["."];
    EXPECT_THAT(Dots(absl::StrCat("/mnt", directory), kOneDotRecordBytes),
                IsOkAndHolds(Eq(backing)));
  }
}

}  // namespace
}  // namespace dcfs
