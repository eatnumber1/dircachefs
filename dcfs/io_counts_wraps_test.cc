// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
// Each call of the daemon on a backing file that dcfs/testonly/io_counts.h says
// it counts is counted, linked with the daemon's own list of `--wrap` names
// (IO_COUNTS_WRAPS). The linker takes a name that no code calls without a word:
// under _FILE_OFFSET_BITS=64 ftruncate is ftruncate64, and a wrapped ftruncate
// counted nothing.
#include <bits/types/struct_iovec.h>
#include <fcntl.h>
#include <sqlite3.h>

#include <array>
#include <cstddef>
#include <iterator>
#include <span>
#include <string>
#include <string_view>

#include "absl/cleanup/cleanup.h"
#include "absl/container/btree_set.h"
#include "absl/functional/any_invocable.h"
#include "absl/status/status.h"
#include "absl/status/status_macros.h"
#include "absl/status/status_matchers.h"
#include "absl/status/statusor.h"
#include "absl/strings/match.h"
#include "absl/strings/str_cat.h"
#include "absl/strings/str_split.h"
#include "bedrock/backing_syscalls.h"
#include "bedrock/fd.h"
#include "bedrock/syscalls.h"
#include "bedrock/testonly/assert_ok_and_assign.h"
#include "bedrock/testonly/files.h"
#include "dcfs/testonly/io_counts.h"
#include "gmock/gmock.h"
#include "gtest/gtest.h"

namespace dcfs {
namespace {

using ::absl_testing::IsOk;
using ::absl_testing::IsOkAndHolds;
using ::testing::ContainerEq;

struct Call {
  std::string name;
  absl::AnyInvocable<absl::Status()> make;
  // What the call adds to the backing's counts.
  IoClassCounts adds;
};

// The counts as text, which a failure shows.
std::string Text(const IoClassCounts &c) {
  return absl::StrCat("read ", c.read_calls, " of ", c.read_bytes, ", write ",
                      c.write_calls, " of ", c.write_bytes, ", sync ",
                      c.sync_calls, ", resize ", c.resize_calls);
}

IoClassCounts Less(const IoClassCounts &a, const IoClassCounts &b) {
  return {.read_calls = a.read_calls - b.read_calls,
          .read_bytes = a.read_bytes - b.read_bytes,
          .write_calls = a.write_calls - b.write_calls,
          .write_bytes = a.write_bytes - b.write_bytes,
          .sync_calls = a.sync_calls - b.sync_calls,
          .resize_calls = a.resize_calls - b.resize_calls};
}

// The other calls on the backing filesystem, which the counts leave out.
constexpr std::string_view kNotCounted[] = {
    // They serve the FUSE device, procfs, and the inotify and signal
    // descriptors; file data goes by pread and pwrite.
    "BackingRead",
    "BackingReadv",
    "BackingWrite",
    "BackingWritev",
    // They move no file data: names, attributes, descriptors and mounts.
    "BackingFaccessat",
    "BackingFchmod",
    "BackingFchmodat",
    "BackingFchmodat2",
    "BackingFchownat",
    "BackingFgetxattr",
    "BackingFlistxattr",
    "BackingFremovexattr",
    "BackingFsetxattr",
    "BackingFstat",
    "BackingFstatat",
    "BackingFstatfs",
    "BackingFstatvfs",
    "BackingFutimens",
    "BackingGetdents64",
    "BackingGetxattr",
    "BackingLinkat",
    "BackingListxattr",
    "BackingLseek",
    "BackingMkdirat",
    "BackingMknodat",
    "BackingMount",
    "BackingNameToHandleAt",
    "BackingOpenByHandleAt",
    "BackingOpenat",
    "BackingPosixFadvise",
    "BackingReadlinkat",
    "BackingRemovexattr",
    "BackingRenameat2",
    "BackingSetxattr",
    "BackingStatx",
    "BackingSymlinkat",
    "BackingUmount2",
    "BackingUnlinkat",
    "BackingUtimensat",
    // A caller's own request, forwarded (a clone, a trim, inode flags; a hint
    // to read ahead, whose data does not come to dcfs).
    "BackingIoctl",
};

// The functions that bedrock/backing_syscalls.h declares.
absl::StatusOr<absl::btree_set<std::string>> Declared() {
  ASSIGN_OR_RETURN(std::string header,
                   ReadFileToString("bedrock/backing_syscalls.h"));
  absl::btree_set<std::string> names;
  for (std::string_view line : absl::StrSplit(header, '\n')) {
    if (absl::StrContains(line, "//")) continue;
    for (std::string_view word :
         absl::StrSplit(line, absl::ByAnyChar(" *&"), absl::SkipEmpty())) {
      std::string_view name = word.substr(0, word.find('('));
      if (name.size() < word.size() && name.starts_with("Backing")) {
        names.emplace(name);
      }
    }
  }
  return names;
}

TEST(IoCountsWrapsTest, EveryCallOnABackingFileIsCounted) {
  constexpr mode_t kMode = 0600;
  constexpr off_t kLength = 4096;
  std::string path = absl::StrCat(::testing::TempDir(), "/counted");
  ASSERT_OK_AND_ASSIGN(FileDescriptor file,
                       syscalls::open(path, O_RDWR | O_CREAT | O_TRUNC, kMode));
  ASSERT_OK_AND_ASSIGN(FileDescriptor copy,
                       syscalls::open(absl::StrCat(path, ".copy"),
                                      O_RDWR | O_CREAT | O_TRUNC, kMode));
  constexpr size_t kBytes = 4;
  std::array<char, kBytes> bytes = {'d', 'a', 't', 'a'};
  struct iovec iov = {.iov_base = bytes.data(), .iov_len = bytes.size()};
  Call calls[] = {
      {.name = "BackingPwrite",
       .make =
           [&] {
             return BackingPwrite(file, bytes.data(), bytes.size(), 0).status();
           },
       .adds = {.write_calls = 1, .write_bytes = kBytes}},
      {.name = "BackingPwritev",
       .make = [&] { return BackingPwritev(file, &iov, 1, 0).status(); },
       .adds = {.write_calls = 1, .write_bytes = kBytes}},
      {.name = "BackingPwritev2",
       .make =
           [&] {
             return BackingPwritev2(file, std::span(&iov, 1), 0, 0).status();
           },
       .adds = {.write_calls = 1, .write_bytes = kBytes}},
      {.name = "BackingPread",
       .make =
           [&] {
             return BackingPread(file, bytes.data(), bytes.size(), 0).status();
           },
       .adds = {.read_calls = 1, .read_bytes = kBytes}},
      {.name = "BackingPreadv",
       .make = [&] { return BackingPreadv(file, &iov, 1, 0).status(); },
       .adds = {.read_calls = 1, .read_bytes = kBytes}},
      {.name = "BackingCopyFileRange",
       .make =
           [&] {
             return BackingCopyFileRange(file, 0, copy, 0, bytes.size(), 0)
                 .status();
           },
       .adds = {.read_calls = 1,
                .read_bytes = kBytes,
                .write_calls = 1,
                .write_bytes = kBytes}},
      {.name = "BackingFsync",
       .make = [&] { return BackingFsync(file); },
       .adds = {.sync_calls = 1}},
      {.name = "BackingFdatasync",
       .make = [&] { return BackingFdatasync(file); },
       .adds = {.sync_calls = 1}},
      {.name = "BackingSyncfs",
       .make = [&] { return BackingSyncfs(file); },
       .adds = {.sync_calls = 1}},
      {.name = "BackingSyncFileRange",
       .make =
           [&] {
             return BackingSyncFileRange(file, 0, 0, SYNC_FILE_RANGE_WRITE);
           },
       .adds = {.sync_calls = 1}},
      {.name = "BackingWriteOut",
       .make = [&] { return BackingWriteOut(file); },
       .adds = {.sync_calls = 1}},
      // It waits and starts no write.
      {.name = "BackingUnheardError",
       .make = [&] { return BackingUnheardError(file); },
       .adds = {}},
      {.name = "BackingFtruncate",
       .make = [&] { return BackingFtruncate(file, kLength); },
       .adds = {.resize_calls = 1}},
      {.name = "BackingTruncate",
       .make = [&] { return BackingTruncate(path, kLength / 2); },
       .adds = {.resize_calls = 1}},
      {.name = "BackingFallocate",
       .make = [&] { return BackingFallocate(file, 0, 0, kLength); },
       .adds = {.resize_calls = 1}},
  };
  // Each function is counted here or left out by name.
  absl::btree_set<std::string> known(std::begin(kNotCounted),
                                     std::end(kNotCounted));
  for (const Call &call : calls) known.insert(call.name);
  EXPECT_THAT(Declared(), IsOkAndHolds(ContainerEq(known)));
  for (Call &call : calls) {
    SCOPED_TRACE(call.name);
    IoClassCounts before = IoCountsNow().backing;
    ASSERT_THAT(call.make(), IsOk());
    EXPECT_EQ(Text(Less(IoCountsNow().backing, before)), Text(call.adds));
  }
}

// What SQLite does to a database counts as the cache's and not as the
// backing's, by the default VFS and by the one that bedrock's Database names.
// No proof, and none was tried: which calls a VFS of SQLite makes is SQLite's
// own code, and that they come to the shim is what the linker and the table of
// registered VFSes make of it, which no harness has.
TEST(IoCountsWrapsTest, WhatSqliteDoesIsTheCachesByEitherVfs) {
  sqlite3_vfs *by_default = sqlite3_vfs_find(nullptr);
  ASSERT_NE(by_default, nullptr);
  for (const std::string &vfs :
       {std::string(by_default->zName), std::string("unix-excl")}) {
    SCOPED_TRACE(vfs);
    std::string path = absl::StrCat(::testing::TempDir(), "/cache_", vfs);
    IoCounts before = IoCountsNow();
    sqlite3 *db = nullptr;
    int opened = sqlite3_open_v2(path.c_str(), &db,
                                 SQLITE_OPEN_READWRITE | SQLITE_OPEN_CREATE,
                                 vfs.c_str());
    absl::Cleanup close = [&] { EXPECT_EQ(sqlite3_close(db), SQLITE_OK); };
    ASSERT_EQ(opened, SQLITE_OK);
    ASSERT_EQ(sqlite3_exec(db,
                           "PRAGMA synchronous = FULL;"
                           "PRAGMA journal_mode = WAL;"
                           "CREATE TABLE t (a);"
                           "INSERT INTO t VALUES (1);"
                           "PRAGMA wal_checkpoint(TRUNCATE);",
                           nullptr, nullptr, nullptr),
              SQLITE_OK);
    IoCounts after = IoCountsNow();
    IoClassCounts cache = Less(after.cache, before.cache);
    EXPECT_GT(cache.read_calls, 0);
    EXPECT_GT(cache.write_calls, 0);
    EXPECT_GT(cache.sync_calls, 0);
    EXPECT_GT(cache.resize_calls, 0);
    EXPECT_EQ(Text(Less(after.backing, before.backing)), Text({}));
  }
}

}  // namespace
}  // namespace dcfs
