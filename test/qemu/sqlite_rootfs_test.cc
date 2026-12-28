// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
// What the image $SQLITE_ROOTFS holds, as $DEBUGFS says. The files that it has
// to have are for fsgauntlet's guest_rootfs_test; here it is that SQLite's and
// Tcl's own come, and that the image has what the tree says.
#include <sys/types.h>

#include <algorithm>
#include <cstddef>
#include <string>
#include <string_view>
#include <vector>

#include "absl/container/btree_map.h"
#include "absl/status/status_macros.h"
#include "absl/status/status_matchers.h"
#include "absl/status/statusor.h"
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

}  // namespace
}  // namespace dcfs
