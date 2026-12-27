// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
// The checks of stress_test.cc must reject what is wrong: a tree that differs
// from its twin in one thing, or is empty; an fsx output that does not say that
// all went well, or says it of another number of operations; an fsstress log
// with too few successes or an I/O error.
#include "test/qemu/guest/stress_checks.h"

#include <fcntl.h>
#include <sys/stat.h>

#include <cerrno>
#include <cstdint>
#include <ctime>
#include <string>
#include <string_view>
#include <vector>

#include "absl/functional/function_ref.h"
#include "absl/status/status.h"
#include "absl/status/status_macros.h"
#include "absl/status/status_matchers.h"
#include "absl/status/statusor.h"
#include "absl/strings/match.h"
#include "absl/strings/str_cat.h"
#include "absl/strings/str_join.h"
#include "absl/strings/str_replace.h"
#include "absl/strings/str_split.h"
#include "bedrock/backing_syscalls.h"
#include "bedrock/fd.h"
#include "bedrock/syscalls.h"
#include "bedrock/testonly/assert_ok_and_assign.h"
#include "bedrock/testonly/files.h"
#include "gmock/gmock.h"
#include "gtest/gtest.h"
#include "re2/re2.h"
#include "test/qemu/test_environment_value.h"

namespace dcfs {
namespace {

using ::absl_testing::IsOk;
using ::absl_testing::StatusIs;
using ::testing::ElementsAre;
using ::testing::HasSubstr;
using ::testing::Not;
using ::testing::Pair;
using ::testing::UnorderedElementsAre;

constexpr time_t kMtime = 1700000000;

auto Refused(std::string_view why) {
  return StatusIs(absl::StatusCode::kFailedPrecondition,
                  HasSubstr(std::string(why)));
}

absl::Status SetMtimes(const std::string &root, time_t to) {
  ASSIGN_OR_RETURN(std::vector<std::string> paths, ListTree(root));
  paths.push_back(root);
  struct timespec times[] = {{.tv_sec = to, .tv_nsec = 0},
                             {.tv_sec = to, .tv_nsec = 0}};
  for (const std::string &path : paths) {
    RETURN_IF_ERROR(
        BackingUtimensat(DirFd::kCwd, path, times, AT_SYMLINK_NOFOLLOW));
  }
  return absl::OkStatus();
}

class TreeDigestTest : public ::testing::Test {
 protected:
  // Makes a tree of a file, a directory with a file of its own mode and a
  // nested one, and a symlink, then `change`s it, then sets every mtime, so
  // that two trees differ in what `change` did alone.
  absl::StatusOr<std::string> MakeTree(
      std::string_view name,
      absl::FunctionRef<absl::Status(const std::string &)> change) {
    std::string root = absl::StrCat(work_, "/", name);
    RETURN_IF_ERROR(MakeDirectory(root));
    RETURN_IF_ERROR(MakeDirectory(root + "/d"));
    RETURN_IF_ERROR(MakeDirectory(root + "/d/e"));
    RETURN_IF_ERROR(WriteStringToFile(root + "/f", "hello\n"));
    RETURN_IF_ERROR(WriteStringToFile(root + "/d/g", "world\n"));
    RETURN_IF_ERROR(WriteStringToFile(root + "/d/e/h", "x"));
    RETURN_IF_ERROR(syscalls::symlink("f", root + "/l"));
    RETURN_IF_ERROR(syscalls::chmod(root + "/d/g", 0640));
    RETURN_IF_ERROR(change(root));
    RETURN_IF_ERROR(SetMtimes(root, kMtime));
    return root;
  }

  // The digest with no ctime, which no test can set.
  absl::StatusOr<std::vector<std::string>> Digest(const std::string &root) {
    ASSIGN_OR_RETURN(std::vector<std::string> lines,
                     TreeDigest(testutil_, root));
    int ctimes = 0;
    for (std::string &line : lines) {
      ctimes += RE2::Replace(&line, R"( ctime=\d+\.\d+)", "") ? 1 : 0;
    }
    EXPECT_GT(ctimes, 0);
    return lines;
  }

  // Compares a tree changed by `a` with one changed by `b`.
  absl::Status Compare(absl::FunctionRef<absl::Status(const std::string &)> a,
                       absl::FunctionRef<absl::Status(const std::string &)> b) {
    ASSIGN_OR_RETURN(std::string root_a, MakeTree("a", a));
    ASSIGN_OR_RETURN(std::string root_b, MakeTree("b", b));
    ASSIGN_OR_RETURN(std::vector<std::string> of_a, Digest(root_a));
    ASSIGN_OR_RETURN(std::vector<std::string> of_b, Digest(root_b));
    return SameTree(of_a, of_b);
  }
  absl::Status CompareWithChanged(
      absl::FunctionRef<absl::Status(const std::string &)> change) {
    return Compare(Unchanged, change);
  }

  static absl::Status Unchanged(const std::string & /*root*/) {
    return absl::OkStatus();
  }

  void SetUp() override { ASSERT_THAT(MakeDirectory(work_), IsOk()); }
  void TearDown() override { RemoveAll(work_); }

  std::string work_ = absl::StrCat(::testing::TempDir(), "/stress_checks");
  std::string testutil_ = TestEnvironmentValue("TESTUTIL");
};

TEST_F(TreeDigestTest, IdenticalTreesAreTheSame) {
  EXPECT_THAT(CompareWithChanged(Unchanged), IsOk());
}

TEST_F(TreeDigestTest, OneByteOfAFileDiffers) {
  EXPECT_THAT(CompareWithChanged([](const std::string &root) {
                return WriteStringToFile(root + "/f", "hellp\n");
              }),
              Refused("./f "));
}

// Split at its newline the name is of no file, and both trees would lose the
// file alike.
TEST_F(TreeDigestTest, AFileWhoseNameHasANewlineIsCompared) {
  auto with = [](std::string_view contents) {
    return [contents](const std::string &root) {
      return WriteStringToFile(root + "/two\nlines", contents);
    };
  };
  EXPECT_THAT(Compare(with("one"), with("two")), Refused(R"(./two\nlines )"));
}

TEST_F(TreeDigestTest, AModeDiffers) {
  EXPECT_THAT(CompareWithChanged([](const std::string &root) {
                return syscalls::chmod(root + "/d/g", 0600);
              }),
              Refused("lines differ"));
}

TEST_F(TreeDigestTest, ThereIsOneNameMore) {
  EXPECT_THAT(CompareWithChanged([](const std::string &root) {
                return WriteStringToFile(root + "/d/e/extra", "");
              }),
              Refused("./d/e/extra "));
}

TEST_F(TreeDigestTest, ThereIsOneNameLess) {
  EXPECT_THAT(CompareWithChanged([](const std::string &root) {
                return syscalls::unlink(root + "/d/g");
              }),
              Refused("./d/g "));
}

TEST_F(TreeDigestTest, ASymlinksTargetDiffers) {
  EXPECT_THAT(CompareWithChanged([](const std::string &root) -> absl::Status {
                RETURN_IF_ERROR(syscalls::unlink(root + "/l"));
                return syscalls::symlink("d", root + "/l");
              }),
              Refused("lines differ"));
}

TEST_F(TreeDigestTest, AnMtimeDiffers) {
  ASSERT_OK_AND_ASSIGN(std::string root, MakeTree("a", Unchanged));
  ASSERT_OK_AND_ASSIGN(std::vector<std::string> before, Digest(root));
  ASSERT_THAT(SetMtimes(root + "/d/e", kMtime + 1), IsOk());
  ASSERT_OK_AND_ASSIGN(std::vector<std::string> after, Digest(root));
  EXPECT_THAT(SameTree(before, after), Refused("mtime=1700000001.0"));
}

TEST_F(TreeDigestTest, ACtimeDiffers) {
  ASSERT_OK_AND_ASSIGN(std::string root, MakeTree("a", Unchanged));
  ASSERT_OK_AND_ASSIGN(std::vector<std::string> before,
                       TreeDigest(testutil_, root));
  std::vector<std::string> after = before;
  ASSERT_TRUE(RE2::Replace(&after.back(), R"(ctime=\d+)", "ctime=1"));
  EXPECT_THAT(SameTree(before, after), Refused("ctime=1."));
}

TEST_F(TreeDigestTest, AFileHasAnXattrMore) {
  EXPECT_THAT(CompareWithChanged([](const std::string &root) {
                return BackingSetxattr(root + "/f", "user.k",
                                       std::vector<uint8_t>{'v'}, 0);
              }),
              Refused("lines differ"));
}

TEST_F(TreeDigestTest, AFifoIsWhereAFileWas) {
  EXPECT_THAT(CompareWithChanged([](const std::string &root) -> absl::Status {
                RETURN_IF_ERROR(syscalls::unlink(root + "/d/e/h"));
                return BackingMknodat(DirFd::kCwd, root + "/d/e/h",
                                      S_IFIFO | 0644, 0);
              }),
              Refused("lines differ"));
}

TEST_F(TreeDigestTest, TwoEmptyTreesAreRefused) {
  std::string empty = absl::StrCat(work_, "/empty");
  ASSERT_THAT(MakeDirectory(empty), IsOk());
  ASSERT_OK_AND_ASSIGN(std::vector<std::string> digest, Digest(empty));
  EXPECT_THAT(SameTree(digest, digest), Refused("the tree is empty"));
}

TEST_F(TreeDigestTest, ATreeThatIsNotThereHasNoDigest) {
  EXPECT_THAT(TreeDigest(testutil_, absl::StrCat(work_, "/none")), Not(IsOk()));
}

TEST_F(TreeDigestTest, TwoFilesHaveTheSameContents) {
  std::string a = absl::StrCat(work_, "/a");
  std::string b = absl::StrCat(work_, "/b");
  EXPECT_THAT(SameContents(a, b), StatusIs(absl::StatusCode::kNotFound));
  ASSERT_THAT(WriteStringToFile(a, "hello"), IsOk());
  EXPECT_THAT(SameContents(a, b), StatusIs(absl::StatusCode::kNotFound));
  EXPECT_THAT(SameContents(b, a), StatusIs(absl::StatusCode::kNotFound));
  ASSERT_THAT(WriteStringToFile(b, "hello"), IsOk());
  EXPECT_THAT(SameContents(a, b), IsOk());
  ASSERT_THAT(WriteStringToFile(b, "hellp"), IsOk());
  EXPECT_THAT(SameContents(a, b), Refused("differs"));
  ASSERT_THAT(WriteStringToFile(b, "hello!"), IsOk());
  EXPECT_THAT(SameContents(a, b), Refused("differs"));
  ASSERT_THAT(WriteStringToFile(a, ""), IsOk());
  ASSERT_THAT(WriteStringToFile(b, ""), IsOk());
  EXPECT_THAT(SameContents(a, b), IsOk());
  EXPECT_THAT(SameContents(work_, work_), Not(IsOk()));
}

TEST(FsxTest, OnlyAllTheOperationsAreAccepted) {
  EXPECT_THAT(FsxCompleted(
                  "Seed set to 1\nAll 2500 operations completed A-OK!\n", 2500),
              IsOk());
  EXPECT_THAT(FsxCompleted("Seed set to 1\nmapped read: BAD DATA\n"
                           "READ BAD DATA: offset = 0x0\n",
                           2500),
              Refused("BAD DATA"));
  EXPECT_THAT(FsxCompleted("Seed set to 1\nAll 100 operations completed "
                           "A-OK!\n",
                           2500),
              Refused("All 2500"));
  EXPECT_THAT(FsxCompleted("", 2500), Refused("All 2500"));
}

TEST(FsxTest, TheDisabledFeaturesAreSortedAndOnce) {
  EXPECT_THAT(
      FsxDisabled("Seed set to 1\n"
                  "fsx: main: filesystem does not support dedupe range, "
                  "disabling!\n"
                  "fsx: main: filesystem does not support clone range, "
                  "disabling!\n"
                  "fsx: main: filesystem does not support clone range, "
                  "disabling!\n"),
      ElementsAre("filesystem does not support clone range",
                  "filesystem does not support dedupe range"));
}

constexpr int kOfEachKind = 100;
constexpr std::string_view kMainOperations[] = {
    "creat", "mkdir", "link", "symlink", "rename", "unlink", "write"};

// A log in which each kind of operation succeeded kOfEachKind times. The
// asynchronous ones read or wrote 4096 bytes and none in turn.
std::string GoodLog() {
  std::string log;
  for (int i = 1; i <= kOfEachKind; ++i) {
    for (std::string_view op : kMainOperations) {
      absl::StrAppend(&log, "0/", i, ": ", op, " f", i, " 0\n");
    }
    std::string_view result = i % 2 == 0 ? "0" : "4096";
    for (std::string_view op : {"aread", "awrite", "uring_read"}) {
      absl::StrAppend(&log, "0/", i, ": ", op, " f", i, " [0,4096(res=", result,
                      ")] 0\n");
    }
  }
  return log;
}

absl::Status Judge(std::string_view log, int64_t least) {
  return FsstressWorked(ReadFsstressLog(log), least);
}

TEST(FsstressTest, EnoughOfEachMustSucceed) {
  EXPECT_THAT(Judge(GoodLog(), kOfEachKind), IsOk());
  EXPECT_THAT(Judge(GoodLog(), kOfEachKind + 1),
              Refused("creat succeeded 100 times, want 101; mkdir"));
  EXPECT_THAT(Judge("fsstress: out of memory\n", 1), Refused("creat"));
}

TEST(FsstressTest, AsynchronousOperationsMustSucceedOnce) {
  for (std::string_view op : {"aread", "awrite", "uring_read"}) {
    std::vector<std::string> kept = absl::StrSplit(GoodLog(), '\n');
    std::erase_if(kept, [op](const std::string &line) {
      return absl::StrContains(line, absl::StrCat(": ", op, " "));
    });
    EXPECT_THAT(Judge(absl::StrJoin(kept, "\n"), 1),
                Refused(absl::StrCat(op == "uring_read" ? "uring" : op,
                                     " succeeded 0 times")));
    absl::StrAppend(&kept.emplace_back(), "0/1: ", op, " f [0,1(res=1)] 0");
    EXPECT_THAT(Judge(absl::StrJoin(kept, "\n"), 1), IsOk());
  }
  // A write of io_uring's does as well as a read.
  EXPECT_THAT(
      Judge(absl::StrReplaceAll(GoodLog(), {{"uring_read", "uring_write"}}), 1),
      IsOk());
}

TEST(FsstressTest, AnIoErrorIsRefused) {
  EXPECT_THAT(Judge(GoodLog() + "0/201: write f1 [0,5] 5\n", 1),
              Refused("1 operations failed with EIO"));
  // A negative result is minus the errno.
  for (std::string_view op : {"aread", "awrite", "uring_read", "uring_write"}) {
    EXPECT_THAT(
        Judge(absl::StrCat(GoodLog(), "0/9: ", op, " f [0,1(res=-5)] 0\n"), 1),
        Refused("1 operations failed with EIO"));
  }
}

TEST(FsstressTest, OperationsThatAllFailedAreRefused) {
  std::string log = absl::StrReplaceAll(GoodLog(), {{" 0\n", " 2\n"}});
  EXPECT_THAT(Judge(log, 1), Refused("creat succeeded"));
}

TEST(FsstressTest, EachKindOfLineIsRead) {
  EXPECT_THAT(
      ReadFsstressLog("1/0: writev - no filename\n"
                      "1/4: mknod c0 0\n"
                      "1/4: mknod add id=0,parent=-1\n"
                      "1/9: creat f1 x:0 0 0\n"
                      "1/9: creat add id=1,parent=-1\n"
                      "1/10: creat f2 x:0 17 0\n"
                      "1/14: clonerange f1[1 2] [0,1] -> f1[1 2] [2,1] error "
                      "95\n"
                      "1/18: rename(NOREPLACE) f2 to f3 0\n"
                      "1/18: rename source entry: id=2,parent=-1\n"
                      "1/26: copyrange f3[1] [0,0] -> f3[1] [2,0]\n"
                      "1/28: read - f3[1 2] zero size\n"
                      "1/29: setxattr c0 3 -1\n"),
      UnorderedElementsAre(
          Pair(Pair("clonerange", EOPNOTSUPP), 1),
          Pair(Pair("copyrange", 0), 1), Pair(Pair("creat", 0), 1),
          Pair(Pair("creat", EEXIST), 1), Pair(Pair("mknod", 0), 1),
          Pair(Pair("rename", 0), 1), Pair(Pair("setxattr", -1), 1)));
}

}  // namespace
}  // namespace dcfs
