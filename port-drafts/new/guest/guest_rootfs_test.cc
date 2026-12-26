// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
#include "test/qemu/guest_rootfs.h"

#include <sys/stat.h>
#include <sys/types.h>

#include <cstdint>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

#include "absl/status/status.h"
#include "absl/status/status_macros.h"
#include "absl/status/status_matchers.h"
#include "absl/status/statusor.h"
#include "absl/strings/str_cat.h"
#include "absl/strings/str_format.h"
#include "bedrock/status.h"
#include "bedrock/syscalls.h"
#include "bedrock/testonly/assert_ok_and_assign.h"
#include "gmock/gmock.h"
#include "gtest/gtest.h"
#include "third_party/debian/rootfs_tree.h"
#include "third_party/debian/tar_entries.h"
#include "tools/script_test.h"

namespace dcfs {
namespace {

using ::absl_testing::IsOk;
using ::absl_testing::IsOkAndHolds;
using ::absl_testing::StatusIs;
using ::testing::AllOf;
using ::testing::EndsWith;
using ::testing::FieldsAre;
using ::testing::HasSubstr;
using ::testing::StartsWith;

constexpr int64_t kEpoch = 1700000000;
constexpr int64_t kMebibyte = 1 << 20;

// The node of `path`, which `tree` has to have.
absl::StatusOr<RootfsNode> NodeOf(const RootfsTree &tree,
                                  std::string_view path) {
  auto found = tree.paths().find(path);
  if (found == tree.paths().end()) {
    return NotFoundErrorBuilder() << "no " << path;
  }
  return tree.node(found->second);
}

// "file MODE SOURCE", "text MODE CONTENTS", "link TARGET", "directory MODE" or
// "none": what `tree` has at `path`.
std::string Entry(const RootfsTree &tree, std::string_view path) {
  absl::StatusOr<RootfsNode> node = NodeOf(tree, path);
  if (!node.ok()) return "none";
  constexpr mode_t kPermissions = 07777;
  std::string mode = absl::StrFormat("%04o", node->mode & kPermissions);
  if (node->kind == TarKind::kSymlink) {
    return absl::StrCat("link ", node->target);
  }
  if (node->kind == TarKind::kDirectory) return absl::StrCat("directory ", mode);
  if (node->source.empty()) {
    return absl::StrCat("text ", mode, " ", node->contents);
  }
  return absl::StrCat("file ", mode, " ", node->source);
}

// A new directory with the files that both images need, and more.
class GuestRootfsTest : public ::testing::Test {
 protected:
  void SetUp() override {
    ASSERT_OK_AND_ASSIGN(directory_, ScriptNewDirectory("inputs"));
    xfstests_.busybox = ScriptPathFromEnv("BUSYBOX");
    sqlite_.busybox = xfstests_.busybox;
    xfstests_.debian = In("debian");
    MakeFile("debian/usr/bin/gawk", 0755);
    MakeFile("debian/usr/bin/su", 0755);
    MakeFile("debian/usr/lib/libx.so.1", 0644);
    sqlite_.testfixture = MakeFile("testfixture", 0755);
    sqlite_.tests = {MakeFile(kSqlite, "test/a.test", 0644)};
  }

  std::string In(std::string_view name) const {
    return absl::StrCat(directory_, "/", name);
  }

  // A file of the inputs that holds its own name, and its path.
  std::string MakeFile(std::string_view name, mode_t mode) const {
    std::string path = In(name);
    EXPECT_THAT(ScriptWriteFile(path, name), IsOk());
    EXPECT_THAT(syscalls::chmod(path, mode), IsOk());
    return path;
  }
  // One of a repository.
  std::string MakeFile(std::string_view repository, std::string_view name,
                       mode_t mode) const {
    return MakeFile(absl::StrCat(repository, name), mode);
  }

  static constexpr std::string_view kXfstests =
      "external/+http_archive+xfstests/";
  static constexpr std::string_view kSqlite =
      "external/+http_archive+sqlite_src/";

  std::string directory_;
  XfstestsInputs xfstests_;
  SqliteInputs sqlite_;
};

TEST_F(GuestRootfsTest, DebianFilesKeepTheirLinksAndGetTheMergedUsrOnes) {
  ASSERT_THAT(syscalls::symlink("libx.so.1", In("debian/usr/lib/libx.so")),
              IsOk());
  MakeFile("debian/etc/deep/er/conf", 0600);
  ASSERT_OK_AND_ASSIGN(RootfsTree tree, XfstestsTree(xfstests_, kEpoch));
  EXPECT_EQ(Entry(tree, "bin"), "link usr/bin");
  EXPECT_EQ(Entry(tree, "sbin"), "link usr/sbin");
  EXPECT_EQ(Entry(tree, "lib"), "link usr/lib");
  EXPECT_EQ(Entry(tree, "lib64"), "link usr/lib64");
  EXPECT_EQ(Entry(tree, "usr/bin/awk"), "link gawk");
  EXPECT_EQ(Entry(tree, "usr/lib/libx.so"), "link libx.so.1");
  EXPECT_EQ(Entry(tree, "usr/bin/gawk"),
            absl::StrCat("file 0755 ", In("debian/usr/bin/gawk")));
  EXPECT_EQ(Entry(tree, "etc/deep/er"), "directory 0755");
  EXPECT_EQ(Entry(tree, "etc/deep/er/conf"),
            absl::StrCat("file 0644 ", In("debian/etc/deep/er/conf")));
}

// CI's sandbox gave the guest an image of links to nothing (F2002).
TEST_F(GuestRootfsTest, TheLinksOfASandboxAreFollowedToTheTreesOutput) {
  ASSERT_THAT(syscalls::symlink("gawk", In("debian/usr/bin/nawk")), IsOk());
  MakeFile("debian/usr/share/one", 0644);
  MakeFile("sandbox/debian/usr/bin/marker", 0644);
  for (std::string_view name :
       {"usr/bin/gawk", "usr/bin/su", "usr/bin/nawk", "usr/share"}) {
    ASSERT_THAT(syscalls::symlink(In(absl::StrCat("debian/", name)),
                                  In(absl::StrCat("sandbox/debian/", name))),
                IsOk());
  }
  // As Bazel may give it.
  xfstests_.debian = In("sandbox/debian/");
  ASSERT_OK_AND_ASSIGN(RootfsTree tree, XfstestsTree(xfstests_, kEpoch));
  EXPECT_EQ(Entry(tree, "usr/bin/gawk"),
            absl::StrCat("file 0755 ", In("debian/usr/bin/gawk")));
  EXPECT_EQ(Entry(tree, "usr/bin/nawk"), "link gawk");
  EXPECT_EQ(Entry(tree, "usr/share"), "directory 0755");
  EXPECT_EQ(Entry(tree, "usr/share/one"),
            absl::StrCat("file 0644 ", In("debian/usr/share/one")));
}

TEST_F(GuestRootfsTest, AnAbsoluteLinkOutOfTheTreeIsRefused) {
  std::string outside = MakeFile("host/passwd", 0644);
  MakeFile("debian/etc/hosts", 0644);
  ASSERT_THAT(syscalls::symlink(outside, In("debian/etc/passwd")), IsOk());
  EXPECT_THAT(
      XfstestsTree(xfstests_, kEpoch),
      StatusIs(absl::StatusCode::kInvalidArgument,
               AllOf(HasSubstr("etc/passwd: absolute link to "),
                     HasSubstr("host/passwd"), HasSubstr("fix: "))));
}

TEST_F(GuestRootfsTest, BusyboxStandsForWhatDebianHasNoProgramFor) {
  ASSERT_OK_AND_ASSIGN(RootfsTree tree, XfstestsTree(xfstests_, kEpoch));
  EXPECT_EQ(Entry(tree, "usr/bin/busybox"),
            absl::StrCat("file 0755 ", xfstests_.busybox));
  // Through the merged-usr link.
  EXPECT_EQ(Entry(tree, "usr/bin/sh"), "link ../bin/busybox");
  EXPECT_EQ(Entry(tree, "usr/bin/gawk"),
            absl::StrCat("file 0755 ", In("debian/usr/bin/gawk")));
  // An applet, which the link to gawk is before.
  EXPECT_EQ(Entry(tree, "usr/bin/awk"), "link gawk");
  // Debian's own is left out.
  EXPECT_THAT(Entry(tree, "usr/bin/su"), HasSubstr("/busybox"));

  ASSERT_OK_AND_ASSIGN(tree, SqliteTree(sqlite_, kEpoch));
  EXPECT_EQ(Entry(tree, "bin/sh"), "link ../bin/busybox");
  EXPECT_EQ(Entry(tree, "usr/bin/awk"), "link ../../bin/busybox");
}

TEST_F(GuestRootfsTest, ABusyboxThatFailsIsAnError) {
  sqlite_.busybox = "/bin/false";
  EXPECT_THAT(SqliteTree(sqlite_, kEpoch),
              StatusIs(absl::StatusCode::kInternal, HasSubstr("wait status")));
}

TEST_F(GuestRootfsTest, XfstestsAreWhereCheckLooks) {
  auto test = [&](std::string_view name, std::string_view text) {
    std::string path = MakeFile(kXfstests, name, 0644);
    EXPECT_THAT(ScriptWriteFile(path, text), IsOk());
    xfstests_.xfstests.push_back(path);
    return path;
  };
  std::string first = test("tests/generic/002", "_begin_fstest auto  quick \n"
                                                "_begin_fstest late\n");
  test("tests/generic/001", "#!/bin/bash\n_begin_fstests no\n_begin_fstest\n");
  test("tests/generic/003-more", "_begin_fstest\tlog");
  test("tests/generic/004", "# no groups\n");
  test("tests/generic/002.out", "_begin_fstest never\n");
  test("tests/ext4/005", "_begin_fstest never\n");
  std::string common = test("common/rc", "");
  std::string check = test("check", "");
  for (std::string_view name :
       {"helper_vfs_mount-idmapped", "helper_aio-dio-regress_aiocp",
        "helper_af_unix", "fsstress", "fsx", "aio-stress"}) {
    xfstests_.helpers.push_back(MakeFile(name, 0644));
  }
  xfstests_.lists = {MakeFile("lists/xfstests.slow", 0755)};
  xfstests_.wrappers = {{"mount", MakeFile("mount_wrapper", 0644)}};

  ASSERT_OK_AND_ASSIGN(RootfsTree tree, XfstestsTree(xfstests_, kEpoch));
  EXPECT_THAT(Entry(tree, "xfstests/tests/generic/group.list"),
              AllOf(StartsWith("text 0644 # QA groups control file"),
                    EndsWith("\n\n001\n002 auto  quick\n"
                                        "003-more log\n")));
  EXPECT_EQ(Entry(tree, "xfstests/tests/generic/002"),
            absl::StrCat("file 0755 ", first));
  EXPECT_THAT(Entry(tree, "xfstests/tests/generic/002.out"),
              StartsWith("file 0644 "));
  EXPECT_THAT(Entry(tree, "xfstests/tests/ext4/005"), StartsWith("file 0755 "));
  EXPECT_EQ(Entry(tree, "xfstests/common/rc"),
            absl::StrCat("file 0644 ", common));
  EXPECT_EQ(Entry(tree, "xfstests/check"), absl::StrCat("file 0755 ", check));
  EXPECT_EQ(Entry(tree, "xfstests/src/vfs/mount-idmapped"),
            absl::StrCat("file 0755 ", In("helper_vfs_mount-idmapped")));
  EXPECT_EQ(Entry(tree, "xfstests/src/aio-dio-regress/aiocp"),
            absl::StrCat("file 0755 ", In("helper_aio-dio-regress_aiocp")));
  EXPECT_EQ(Entry(tree, "xfstests/src/af_unix"),
            absl::StrCat("file 0755 ", In("helper_af_unix")));
  for (std::string_view name : {"fsstress", "fsx", "aio-stress"}) {
    EXPECT_EQ(Entry(tree, absl::StrCat("xfstests/ltp/", name)),
              absl::StrCat("file 0755 ", In(name)));
  }
  EXPECT_EQ(Entry(tree, "xfstests/dcfs/xfstests.slow"),
            absl::StrCat("file 0644 ", In("lists/xfstests.slow")));
  EXPECT_EQ(Entry(tree, "usr/local/bin/mount"),
            absl::StrCat("file 0755 ", In("mount_wrapper")));

  xfstests_.helpers = {MakeFile("other", 0755)};
  EXPECT_THAT(XfstestsTree(xfstests_, kEpoch),
              StatusIs(absl::StatusCode::kInvalidArgument,
                       HasSubstr("other: not a helper program")));
}

TEST_F(GuestRootfsTest, XfstestsHasItsUsersAndMountPoints) {
  ASSERT_OK_AND_ASSIGN(RootfsTree tree, XfstestsTree(xfstests_, kEpoch));
  EXPECT_EQ(Entry(tree, "etc/passwd"),
            "text 0644 root:x:0:0::/root:/bin/bash\n"
            "nobody:x:65534:65534::/:/bin/bash\n"
            "daemon:x:2:2::/:/bin/bash\n"
            "fsgqa:x:123456:123456::/home/fsgqa:/bin/bash\n"
            "123456-fsgqa:x:123457:123457::/home/123456-fsgqa:/bin/bash\n"
            "fsgqa2:x:123458:123458::/home/fsgqa2:/bin/bash\n");
  EXPECT_EQ(Entry(tree, "etc/group"),
            "text 0644 wheel:x:0:\nnobody:x:65534:\ndaemon:x:2:\n"
            "fsgqa:x:123456:\n123456-fsgqa:x:123457:\nfsgqa2:x:123458:\n"
            "root:x:0:\n");
  EXPECT_EQ(Entry(tree, "etc/hostname"), "text 0644 dcfs-xfstests\n");
  EXPECT_EQ(Entry(tree, "etc/mtab"), "link /proc/self/mounts");
  for (std::string_view name :
       {"proc", "sys", "dev", "mnt/test", "mnt/scratch", "cache", "src", "root",
        "home/fsgqa", "home/123456-fsgqa", "home/fsgqa2", "run", "var/tmp",
        "usr/local/bin", "xfstests/results"}) {
    EXPECT_EQ(Entry(tree, name), "directory 0755") << name;
  }
  EXPECT_EQ(Entry(tree, "tmp"), "directory 1777");
}

TEST_F(GuestRootfsTest, OnlyWhatSqlitesTestsReadIsStaged) {
  sqlite_.tests.clear();
  for (std::string_view name :
       {"test/a.test", "test/b.db", "test/c.c", "test/sub/d.test",
        "src/e.test", "test/f.tcl", "test/g.sql", "test/h.in"}) {
    sqlite_.tests.push_back(MakeFile(kSqlite, name, 0755));
  }
  sqlite_.tcl_library = {
      MakeFile("+http_archive+tcl/library/encoding/ascii.enc", 0755)};
  ASSERT_OK_AND_ASSIGN(RootfsTree tree, SqliteTree(sqlite_, kEpoch));
  for (std::string_view name : {"a.test", "b.db", "f.tcl", "g.sql", "h.in"}) {
    EXPECT_THAT(Entry(tree, absl::StrCat("sqlite/test/", name)),
                StartsWith("file 0644 "))
        << name;
  }
  EXPECT_EQ(Entry(tree, "sqlite/test/c.c"), "none");
  EXPECT_EQ(Entry(tree, "sqlite/test/sub"), "none");
  EXPECT_EQ(Entry(tree, "sqlite/src"), "none");
  EXPECT_THAT(Entry(tree, "usr/lib/tcl8.6/encoding/ascii.enc"),
              StartsWith("file 0644 "));
  EXPECT_EQ(Entry(tree, "sqlite/testfixture"),
            absl::StrCat("file 0755 ", sqlite_.testfixture));
  EXPECT_EQ(Entry(tree, "etc/passwd"),
            "text 0644 root:x:0:0::/root:/bin/sh\n");

  sqlite_.tests = {MakeFile(kSqlite, "test/c.c", 0644)};
  EXPECT_THAT(SqliteTree(sqlite_, kEpoch),
              StatusIs(absl::StatusCode::kInvalidArgument,
                       HasSubstr("no SQLite test files")));
  sqlite_.tcl_library = {"/x/init.tcl"};
  EXPECT_THAT(SqliteTree(sqlite_, kEpoch),
              StatusIs(absl::StatusCode::kInvalidArgument,
                       HasSubstr("/x/init.tcl: no ")));
}

TEST_F(GuestRootfsTest, TheProgramSaysWhatIsWrong) {
  std::string program = ScriptPathFromEnv("MKGUEST_ROOTFS");
  const std::vector<std::string> image = {
      "--out",         In("out.ext4"), "--mke2fs", "/bin/false",
      "--mke2fs-conf", "conf",         "--debugfs", "/bin/false",
      "--margin",      "1M"};
  auto run = [&](std::vector<std::string> args) {
    args.insert(args.end(), image.begin(), image.end());
    return RunScript(program, args);
  };
  EXPECT_THAT(RunScript(program, {"xfstests"}),
              IsOkAndHolds(FieldsAre(1, HasSubstr("is after no option"))));
  EXPECT_THAT(run({}), IsOkAndHolds(FieldsAre(1, HasSubstr("--image is "))));
  EXPECT_THAT(run({"--image", "other"}),
              IsOkAndHolds(FieldsAre(1, HasSubstr("no such image: other"))));
  EXPECT_THAT(run({"--image", "xfstests", "sqlite"}),
              IsOkAndHolds(FieldsAre(1, HasSubstr("--image has one value"))));
  EXPECT_THAT(run({"--image", "sqlite", "--busybox"}),
              IsOkAndHolds(FieldsAre(1, HasSubstr("--busybox is needed"))));
  std::vector<std::string> xfstests = {
      "--image",    "xfstests", "--busybox", sqlite_.busybox, "--debian",
      In("debian"), "--list",   "none",      "--helpers",     "none",
      "--xfstests", "none",     "--wrapper", "mount"};
  EXPECT_THAT(run(xfstests),
              IsOkAndHolds(FieldsAre(1, HasSubstr("NAME=FILE: mount"))));
  xfstests.back() = "mount=none";
  xfstests.insert(xfstests.end(), {"--tests", "none"});
  EXPECT_THAT(run(xfstests),
              IsOkAndHolds(FieldsAre(1, HasSubstr("--tests is no option"))));
}

TEST_F(GuestRootfsTest, TheImageHoldsTheTreeAndTheMargin) {
  std::string file = MakeFile("file", 0644);
  ASSERT_THAT(syscalls::truncate(file, 160 * kMebibyte), IsOk());
  RootfsTree tree(kEpoch);
  ASSERT_THAT(tree.AddHostFile("helper", file, 0644), IsOk());
  // 160 MiB and the block of the root, a sixteenth more, and that rounded up.
  EXPECT_EQ(ImageBytes(tree, 0), 171 * kMebibyte);
  EXPECT_EQ(ImageBytes(tree, 96 * kMebibyte), 267 * kMebibyte);
}

// 4,096 entries that take a block each are 16 MiB. The entries themselves are
// far less than one.
TEST_F(GuestRootfsTest, ASmallFileAndALongLinkTakeABlock) {
  constexpr int kEntries = 4096;
  std::string file = MakeFile("file", 0644);
  RootfsTree files(kEpoch);
  RootfsTree short_links(kEpoch);
  RootfsTree long_links(kEpoch);
  RootfsTree directories(kEpoch);
  auto add = [](RootfsTree &tree, std::string name, TarKind kind,
                std::string target) {
    EXPECT_THAT(tree.Add({.name = std::move(name),
                          .kind = kind,
                          .mode = 0755,
                          .uid = 0,
                          .gid = 0,
                          .mtime = kEpoch,
                          .contents = "",
                          .target = std::move(target)}),
                IsOk());
  };
  for (int i = 0; i < kEntries; ++i) {
    std::string name = absl::StrCat(i);
    EXPECT_THAT(files.AddHostFile(name, file, 0644), IsOk());
    add(short_links, name, TarKind::kSymlink, std::string(59, 'a'));
    add(long_links, name, TarKind::kSymlink, std::string(60, 'a'));
    add(directories, name, TarKind::kDirectory, "");
  }
  EXPECT_EQ(ImageBytes(files, 0), 18 * kMebibyte);
  EXPECT_EQ(ImageBytes(short_links, 0), 1 * kMebibyte);
  EXPECT_EQ(ImageBytes(long_links, 0), 18 * kMebibyte);
  EXPECT_EQ(ImageBytes(directories, 0), 18 * kMebibyte);
}

}  // namespace
}  // namespace dcfs
