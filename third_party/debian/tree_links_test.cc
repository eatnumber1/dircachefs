// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
// NormaliseTree makes the links a Bazel tree artifact accepts, and reports
// what it changed.
#include "third_party/debian/tree_links.h"

#include <filesystem>
#include <string>

#include "absl/status/status_matchers.h"
#include "dcfs/testonly/assert_ok_and_assign.h"
#include "gmock/gmock.h"
#include "gtest/gtest.h"
#include "tools/script_test.h"

namespace dcfs::debian {
namespace {

namespace fs = std::filesystem;

using ::testing::ElementsAre;
using ::testing::IsEmpty;

class TreeLinksTest : public testing::Test {
 protected:
  void SetUp() override {
    const auto *info = testing::UnitTest::GetInstance()->current_test_info();
    ASSERT_OK_AND_ASSIGN(std::string dir,
                         script_test::NewDirectory(info->name()));
    root_ = dir;
  }

  void File(const std::string &path) {
    ASSERT_THAT(script_test::WriteFile((root_ / path).string(), "x"),
                absl_testing::IsOk());
  }
  void Link(const std::string &path, const std::string &target) {
    fs::create_directories((root_ / path).parent_path());
    fs::create_symlink(target, root_ / path);
  }
  void Directory(const std::string &path) {
    fs::create_directories(root_ / path);
  }
  bool Exists(const std::string &path) {
    return fs::exists(fs::symlink_status(root_ / path));
  }
  std::string Target(const std::string &path) {
    return fs::read_symlink(root_ / path).string();
  }

  fs::path root_;
};

TEST_F(TreeLinksTest, AbsoluteLinkIntoTheTreeBecomesRelative) {
  File("etc/real");
  Link("usr/lib/python/s.py", "/etc/real");
  ASSERT_OK_AND_ASSIGN(TreeReport report, NormaliseTree(root_));
  EXPECT_EQ(Target("usr/lib/python/s.py"), "../../../etc/real");
  EXPECT_THAT(report.rewritten,
              ElementsAre("/usr/lib/python/s.py: /etc/real -> "
                          "../../../etc/real"));
  EXPECT_THAT(report.dropped, IsEmpty());
}

TEST_F(TreeLinksTest, LinksToNothingAreDroppedAndListed) {
  Link("etc/rmt", "/usr/sbin/rmt");
  Link("usr/bin/gone", "../nothing");
  Link("usr/bin/kept", "other");
  File("usr/bin/other");
  ASSERT_OK_AND_ASSIGN(TreeReport report, NormaliseTree(root_));
  EXPECT_FALSE(Exists("etc/rmt"));
  EXPECT_FALSE(Exists("usr/bin/gone"));
  EXPECT_EQ(Target("usr/bin/kept"), "other");
  EXPECT_THAT(report.dropped, ElementsAre("/etc/rmt -> /usr/sbin/rmt "
                                          "(absolute, target not in tree)",
                                          "/usr/bin/gone -> ../nothing "
                                          "(relative, target not in tree)"));
}

TEST_F(TreeLinksTest, ALinkThroughADirectoryLinkResolves) {
  Link("usr/lib64", "lib");
  File("usr/lib/ld.so");
  Link("etc/ld", "/usr/lib64/ld.so");
  ASSERT_OK_AND_ASSIGN(TreeReport report, NormaliseTree(root_));
  EXPECT_THAT(report.rewritten, ::testing::SizeIs(1));
  EXPECT_TRUE(fs::exists(root_ / "etc/ld"));
}

// ".." of a relative link is the kernel's: it follows the directory links
// before it (a/dirlink is a/b/c, so a/dirlink/.. is a/b, not a).
TEST_F(TreeLinksTest, ADotDotAfterADirectoryLinkIsFollowedAsTheKernelDoes) {
  File("a/b/c/x");
  File("a/b/file");
  Link("a/dirlink", "b/c");
  Link("a/good", "dirlink/../file");
  ASSERT_OK_AND_ASSIGN(TreeReport report, NormaliseTree(root_));
  EXPECT_TRUE(fs::exists(root_ / "a/good"));
  EXPECT_THAT(report.dropped, IsEmpty());
}

TEST_F(TreeLinksTest, ADotDotAfterADirectoryLinkIsNotTakenLexically) {
  File("a/b/c/x");
  File("a/file");  // where a lexical a/dirlink/../file would be
  Link("a/dirlink", "b/c");
  Link("a/bad", "dirlink/../file");
  ASSERT_OK_AND_ASSIGN(TreeReport report, NormaliseTree(root_));
  EXPECT_FALSE(Exists("a/bad"));
  EXPECT_THAT(report.dropped, ::testing::SizeIs(1));
}

// A link that climbs above the tree's root resolves outside it on disk.
TEST_F(TreeLinksTest, ALinkThatClimbsOutOfTheTreeIsDropped) {
  File("etc/passwd");
  Link("usr/bin/x", "../../../../etc/passwd");
  Link("usr/bin/y", "/../etc/passwd");
  ASSERT_OK_AND_ASSIGN(TreeReport report, NormaliseTree(root_));
  EXPECT_FALSE(Exists("usr/bin/x"));
  EXPECT_FALSE(Exists("usr/bin/y"));
  EXPECT_THAT(report.dropped, ::testing::SizeIs(2));
}

TEST_F(TreeLinksTest, ALinkLoopIsDropped) {
  Link("usr/a", "b");
  Link("usr/b", "a");
  ASSERT_OK_AND_ASSIGN(TreeReport report, NormaliseTree(root_));
  EXPECT_THAT(report.dropped, ::testing::SizeIs(2));
}

TEST_F(TreeLinksTest, ALinkToADroppedLinkIsDroppedToo) {
  Link("etc/a", "b");
  Link("etc/b", "nothing");
  ASSERT_OK_AND_ASSIGN(TreeReport report, NormaliseTree(root_));
  EXPECT_THAT(report.dropped, ::testing::SizeIs(2));
  // Both gone, so the directory they were in is empty and goes too.
  EXPECT_FALSE(Exists("etc"));
}

// A remote executor does not keep an empty directory in a tree, so a link to
// one is dangling there and fine here (etc/xdg/systemd/user, to the empty
// etc/systemd/user of the systemd package).
TEST_F(TreeLinksTest, ALinkToAnEmptyDirectoryIsDropped) {
  Directory("etc/systemd/user");
  File("etc/systemd/user.conf");
  Link("etc/xdg/user", "../systemd/user");
  ASSERT_OK_AND_ASSIGN(TreeReport report, NormaliseTree(root_));
  EXPECT_FALSE(Exists("etc/systemd/user"));
  EXPECT_FALSE(Exists("etc/xdg"));
  EXPECT_EQ(report.pruned_directories, 2);
  EXPECT_THAT(report.dropped, ElementsAre("/etc/xdg/user -> ../systemd/user "
                                          "(relative, target not in tree)"));
}

TEST_F(TreeLinksTest, TheReportIsSortedText) {
  Link("b", "/nothing");
  Link("a", "/nothing");
  File("c");
  Link("d", "/c");
  ASSERT_OK_AND_ASSIGN(TreeReport report, NormaliseTree(root_));
  EXPECT_EQ(FormatReport(report),
            "PRUNED 0 empty directories\n"
            "REWRITTEN /d: /c -> c\n"
            "DROPPED /a -> /nothing (absolute, target not in tree)\n"
            "DROPPED /b -> /nothing (absolute, target not in tree)\n");
}

}  // namespace
}  // namespace dcfs::debian
