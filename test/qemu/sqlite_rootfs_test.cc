// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
// What the image $SQLITE_ROOTFS holds, as $DEBUGFS says. The files that it has
// to have are for fsgauntlet's guest_rootfs_test; here it is that SQLite's and
// Tcl's own come, and that the image has what the tree says.
#include <sys/types.h>

#include <algorithm>
#include <cstddef>
#include <cstdint>
#include <iterator>
#include <string>
#include <string_view>
#include <vector>

#include "absl/container/btree_map.h"
#include "absl/container/btree_set.h"
#include "absl/status/status_macros.h"
#include "absl/status/status_matchers.h"
#include "absl/status/statusor.h"
#include "absl/strings/numbers.h"
#include "absl/strings/str_cat.h"
#include "absl/strings/str_split.h"
#include "bedrock/testonly/assert_ok_and_assign.h"
#include "gmock/gmock.h"
#include "gtest/gtest.h"
#include "third_party/debian/image_inodes.h"
#include "tools/script_test.h"

namespace dcfs {
namespace {

using ::absl_testing::IsOkAndHolds;
using ::testing::Contains;
using ::testing::Each;
using ::testing::EndsWith;
using ::testing::Gt;
using ::testing::HasSubstr;
using ::testing::Key;
using ::testing::Not;
using ::testing::StartsWith;

constexpr mode_t kProgram = 0755;
constexpr mode_t kData = 0644;

using Inodes = absl::btree_map<std::string, ImageInode>;

absl::StatusOr<std::string> Debugfs(std::string_view request) {
  ASSIGN_OR_RETURN(ScriptOutcome outcome,
                   RunScript(ScriptPathFromEnv("DEBUGFS"),
                             {"-R", std::string(request),
                              ScriptPathFromEnv("SQLITE_ROOTFS")},
                             {.capture = ScriptCapture::kStdout}));
  return outcome.output;
}

absl::StatusOr<Inodes> InodesOf(const std::vector<std::string> &paths) {
  return ImageInodes(ScriptPathFromEnv("DEBUGFS"),
                     ScriptPathFromEnv("SQLITE_ROOTFS"), paths);
}

// The names in a directory of the image, "." and ".." too.
absl::StatusOr<std::vector<std::string>> NamesIn(std::string_view directory) {
  // An entry is a line /INODE/MODE/UID/GID/NAME/SIZE/ (debugfs(8), ls -p).
  constexpr size_t kName = 5;
  ASSIGN_OR_RETURN(std::string output,
                   Debugfs(absl::StrCat("ls -p ", directory)));
  std::vector<std::string> names;
  for (std::string_view line : absl::StrSplit(output, '\n')) {
    std::vector<std::string_view> fields = absl::StrSplit(line, '/');
    if (fields.size() > kName) names.emplace_back(fields[kName]);
  }
  return names;
}

void ExpectAll(const std::vector<std::string> &paths, std::string_view type,
               mode_t mode) {
  ASSERT_OK_AND_ASSIGN(Inodes inodes, InodesOf(paths));
  for (const std::string &path : paths) {
    SCOPED_TRACE(path);
    ASSERT_THAT(inodes, Contains(Key(path)));
    const ImageInode &inode = inodes.at(path);
    EXPECT_EQ(inode.type, type);
    EXPECT_EQ(inode.mode, mode);
    EXPECT_EQ(inode.uid, 0);
    EXPECT_EQ(inode.gid, 0);
    EXPECT_THAT(inode.size, Gt(0));
  }
}

TEST(SqliteRootfsTest, HasTheProgramsAndTheLibraryOfTcl) {
  ExpectAll({"sqlite/testfixture", "bin/busybox"}, "regular", kProgram);
  EXPECT_THAT(Debugfs("cat /sqlite/testfixture"),
              IsOkAndHolds(StartsWith("\177ELF")));
  ExpectAll({"usr/lib/tcl8.6/init.tcl", "usr/lib/tcl8.6/tclIndex",
             "usr/lib/tcl8.6/package.tcl", "usr/lib/tcl8.6/clock.tcl",
             "usr/lib/tcl8.6/encoding/ascii.enc",
             "usr/lib/tcl8.6/encoding/iso8859-1.enc"},
            "regular", kData);
}

TEST(SqliteRootfsTest, HasTheTestsOfSqlite) {
  ExpectAll({"sqlite/test/select1.test", "sqlite/test/tester.tcl",
             "sqlite/test/thread_common.tcl", "sqlite/test/malloc_common.tcl",
             "sqlite/test/dbfuzz2-seed1.db", "sqlite/test/fuzzdata1.db",
             "sqlite/test/sessionfuzz-data1.db", "sqlite/test/imposter1.sql",
             "sqlite/test/regexp1.sql"},
            "regular", kData);
  ASSERT_OK_AND_ASSIGN(std::vector<std::string> names, NamesIn("/sqlite/test"));
  EXPECT_THAT(names, Each(Not(EndsWith(".c"))));
  // chosen: a little below the 1,190 of sqlite-src-3530400, so that another
  // release passes and a rule that leaves most of them out does not.
  constexpr int kMostTests = 1100;
  EXPECT_THAT(std::ranges::count_if(names,
                                    [](const std::string &name) {
                                      return name.ends_with(".test");
                                    }),
              Gt(kMostTests));
}

TEST(SqliteRootfsTest, IsARootThatGuestInitCanEnter) {
  ExpectAll({"", "mnt/test", "mnt/scratch", "cache", "proc", "sys", "dev"},
            "directory", kProgram);
  constexpr mode_t kShared = 01777;
  constexpr mode_t kLink = 0777;
  ExpectAll({"tmp"}, "directory", kShared);
  ExpectAll({"bin/sh", "etc/mtab"}, "symlink", kLink);
  ExpectAll({"etc/passwd", "etc/group"}, "regular", kData);
  EXPECT_THAT(Debugfs("cat /etc/passwd"),
              IsOkAndHolds("root:x:0:0::/root:/bin/sh\n"));
  EXPECT_THAT(Debugfs("cat /etc/group"),
              IsOkAndHolds(HasSubstr("root:x:0:\n")));
}

absl::btree_set<std::string> ParseGroupsFile(std::string_view text) {
  // 14 tab-separated fields: file plus 13 strace counters in sqlite_groups.txt.
  constexpr size_t kGroupFields = 14;
  // Indices of the 7 real-filesystem mutation/lock/mmap/sync counters
  // (lock=2, mmap=3, sync=4, rename=5, unlink=6, ftruncate=7, pwrite=9).
  constexpr size_t kRealFsIndices[] = {2, 3, 4, 5, 6, 7, 9};
  absl::btree_set<std::string> included;
  for (std::string_view line : absl::StrSplit(text, '\n')) {
    if (line.empty() || line.starts_with('#')) continue;
    std::vector<std::string_view> cols = absl::StrSplit(line, '\t');
    EXPECT_EQ(cols.size(), kGroupFields) << line;
    if (cols.size() != kGroupFields) continue;
    int64_t real_fs = 0;
    for (size_t i = 1; i < kGroupFields; ++i) {
      int64_t count = -1;
      EXPECT_TRUE(absl::SimpleAtoi(cols[i], &count)) << line;
      EXPECT_GE(count, 0) << line;
      if (std::ranges::find(kRealFsIndices, i) !=
          std::ranges::end(kRealFsIndices)) {
        real_fs += count;
      }
    }
    EXPECT_GT(real_fs, 0) << line;
    EXPECT_TRUE(included.insert(std::string(cols[0])).second) << cols[0];
  }
  return included;
}

absl::btree_set<std::string> ParseExcludedFile(std::string_view text) {
  // 2 tab-separated fields: file and reason in sqlite_excluded.txt.
  constexpr size_t kExcludedFields = 2;
  absl::btree_set<std::string> excluded;
  for (std::string_view line : absl::StrSplit(text, '\n')) {
    if (line.empty() || line.starts_with('#')) continue;
    std::vector<std::string_view> cols = absl::StrSplit(line, '\t');
    EXPECT_EQ(cols.size(), kExcludedFields) << line;
    if (cols.size() != kExcludedFields) continue;
    EXPECT_FALSE(cols[1].empty()) << line;
    EXPECT_TRUE(excluded.insert(std::string(cols[0])).second) << cols[0];
  }
  return excluded;
}

// No proof, and none tried: crux-llvm and TLA+ cannot inspect the generated
// ext4 image (//test/qemu:sqlite_rootfs) or verify every upstream SQLite
// test/*.test filename inside it against the checked-in strace tables.
// Every test/*.test file in @sqlite_src must appear in exactly one of
// guest/sqlite_groups.txt (measured real fs syscalls) or
// guest/sqlite_excluded.txt (reason for exclusion), so a SQLite re-pin cannot
// silently omit a new test file (sqlite-testfixture-design-2026-10-31.md).
TEST(SqliteRootfsTest, EveryTestFileIsListedInGroupsOrExcluded) {
  ASSERT_OK_AND_ASSIGN(std::vector<std::string> names, NamesIn("/sqlite/test"));
  absl::btree_set<std::string> image_tests;
  for (const std::string &name : names) {
    if (name.ends_with(".test")) image_tests.insert(name);
  }
  ASSERT_OK_AND_ASSIGN(std::string groups_text,
                       ScriptReadFile(ScriptPathFromEnv("SQLITE_GROUPS")));
  ASSERT_OK_AND_ASSIGN(std::string excluded_text,
                       ScriptReadFile(ScriptPathFromEnv("SQLITE_EXCLUDED")));
  absl::btree_set<std::string> included = ParseGroupsFile(groups_text);
  absl::btree_set<std::string> excluded = ParseExcludedFile(excluded_text);
  for (const std::string &file : included) {
    EXPECT_FALSE(excluded.contains(file)) << "in both lists: " << file;
  }
  absl::btree_set<std::string> listed = included;
  listed.insert(excluded.begin(), excluded.end());
  EXPECT_EQ(listed, image_tests);
}

}  // namespace
}  // namespace dcfs
