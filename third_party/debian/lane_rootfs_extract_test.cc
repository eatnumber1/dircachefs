// SPDX-License-Identifier: MIT
// Tests of lane_rootfs_extract over tars made by hand (tar_builder.h). They run
// in the QEMU guest like every test (docs/rules/style/tests-in-qemu.md), as
// root, which no permission bit stops: "read-only" is checked on the modes.
#include "third_party/debian/lane_rootfs_extract.h"

#include <fcntl.h>
#include <sys/stat.h>

#include <cstdlib>
#include <string>
#include <string_view>
#include <vector>

#include "absl/status/status.h"
#include "absl/status/status_matchers.h"
#include "absl/status/statusor.h"
#include "absl/strings/str_cat.h"
#include "dcfs/fd.h"
#include "dcfs/syscalls.h"
#include "dcfs/testonly/files.h"
#include "gmock/gmock.h"
#include "gtest/gtest.h"
#include "third_party/debian/sha256.h"
#include "third_party/debian/testonly/tar_builder.h"

namespace dcfs::lane_rootfs {
namespace {

using ::absl_testing::IsOk;
using ::absl_testing::IsOkAndHolds;
using ::absl_testing::StatusIs;
using ::dcfs::tar_tree::TarBuilder;
using ::testing::ElementsAre;
using ::testing::HasSubstr;
using ::testing::IsEmpty;
using ::testing::Not;

constexpr mode_t kWriteBits = 0222;

absl::Status WriteFile(const std::string &path, std::string_view contents) {
  ASSIGN_OR_RETURN(FileDescriptor fd,
                   syscalls::open(path, O_WRONLY | O_CREAT | O_TRUNC, 0644));
  ASSIGN_OR_RETURN(size_t n,
                   syscalls::write(fd, contents.data(), contents.size()));
  if (n != contents.size()) return absl::InternalError("short write");
  return absl::OkStatus();
}

class ExtractTest : public ::testing::Test {
 protected:
  void SetUp() override {
    const char *tmp = std::getenv("TEST_TMPDIR");
    ASSERT_NE(tmp, nullptr);
    dir_ = absl::StrCat(tmp, "/extract.", syscalls::getpid());
    testonly::RemoveAll(dir_);
    ASSERT_THAT(syscalls::mkdir(dir_, 0755), IsOk());
    cache_ = dir_ + "/cache";
    outside_ = dir_ + "/outside";
    ASSERT_THAT(syscalls::mkdir(outside_, 0755), IsOk());
  }

  void TearDown() override {
    // Root removes a tree whose directories have no write bits.
    testonly::RemoveAll(dir_);
  }

  // Writes the tar and its .sha256 (of `claimed` if given) and the options.
  Options Make(const std::string &tar, std::string_view claimed = "") {
    const std::string tar_path = dir_ + "/in.tar";
    const std::string sha_path = dir_ + "/in.tar.sha256";
    EXPECT_THAT(WriteFile(tar_path, tar), IsOk());
    const std::string hash =
        claimed.empty() ? sha256::Hex(tar) : std::string(claimed);
    EXPECT_THAT(WriteFile(sha_path, absl::StrCat(hash, "  in.tar\n")), IsOk());
    hash_ = sha256::Hex(tar);
    return {
        .tar_path = tar_path, .sha256_path = sha_path, .cache_root = cache_};
  }

  std::string Key() const { return absl::StrCat(cache_, "/", hash_, "-v1"); }

  // What is in the cache root: the key and any temporary directory.
  std::vector<std::string> CacheNames() const {
    return testonly::ListDirectory(cache_).value_or(std::vector<std::string>());
  }

  static absl::StatusOr<struct stat> Lstat(const std::string &path) {
    return syscalls::fstatat(DirFd::Cwd(), path, AT_SYMLINK_NOFOLLOW);
  }

  std::string dir_;
  std::string cache_;
  std::string outside_;
  std::string hash_;
};

TEST_F(ExtractTest, ExtractsEachKindOfMember) {
  const std::string tar = TarBuilder()
                              .Mode(0755)
                              .Mtime(1000000)
                              .Dir("usr/")
                              .File("usr/run.sh", "#!/bin/sh\necho hi\n")
                              .Mode(0644)
                              .File("usr/data.txt", "data")
                              .Symlink("usr/rel", "data.txt")
                              .Hardlink("usr/hard", "usr/data.txt")
                              .Finish();
  const Options options = Make(tar);
  absl::StatusOr<std::string> root = Ensure(options);
  ASSERT_THAT(root, IsOkAndHolds(Key()));

  EXPECT_THAT(testonly::ReadFileToString(*root + "/usr/data.txt"),
              IsOkAndHolds("data"));
  EXPECT_THAT(testonly::ReadFileToString(*root + "/usr/run.sh"),
              IsOkAndHolds("#!/bin/sh\necho hi\n"));
  EXPECT_THAT(syscalls::readlink(*root + "/usr/rel"), IsOkAndHolds("data.txt"));

  absl::StatusOr<struct stat> run = Lstat(*root + "/usr/run.sh");
  ASSERT_THAT(run, IsOk());
  EXPECT_EQ(run->st_mode & 0777, 0555u);  // 0755 less the write bits
  EXPECT_EQ(run->st_mtime, 1000000);
  absl::StatusOr<struct stat> data = Lstat(*root + "/usr/data.txt");
  ASSERT_THAT(data, IsOk());
  EXPECT_EQ(data->st_mode & 0777, 0444u);
  absl::StatusOr<struct stat> hard = Lstat(*root + "/usr/hard");
  ASSERT_THAT(hard, IsOk());
  EXPECT_EQ(hard->st_ino, data->st_ino);
  EXPECT_EQ(hard->st_nlink, 2u);
  absl::StatusOr<struct stat> usr = Lstat(*root + "/usr");
  ASSERT_THAT(usr, IsOk());
  EXPECT_TRUE(S_ISDIR(usr->st_mode));
  EXPECT_EQ(usr->st_mode & 0777, 0555u);
}

TEST_F(ExtractTest, MembersWithoutDirectoryEntriesGetTheirParents) {
  const std::string tar = TarBuilder().File("a/b/c", "x").Finish();
  absl::StatusOr<std::string> root = Ensure(Make(tar));
  ASSERT_THAT(root, IsOk());
  EXPECT_THAT(testonly::ReadFileToString(*root + "/a/b/c"), IsOkAndHolds("x"));
}

TEST_F(ExtractTest, ARepeatedMemberReplacesTheEarlier) {
  const std::string tar = TarBuilder()
                              .Dir("d")
                              .Dir("d")
                              .File("f", "one")
                              .File("f", "two")
                              .Symlink("g", "f")
                              .File("g", "three")
                              .Finish();
  absl::StatusOr<std::string> root = Ensure(Make(tar));
  ASSERT_THAT(root, IsOk());
  EXPECT_THAT(testonly::ReadFileToString(*root + "/f"), IsOkAndHolds("two"));
  absl::StatusOr<struct stat> g = Lstat(*root + "/g");
  ASSERT_THAT(g, IsOk());
  EXPECT_TRUE(S_ISREG(g->st_mode));
}

TEST_F(ExtractTest, AnAbsoluteSymlinkStartsAtTheExtractionRoot) {
  // The link names a directory of the host that exists; a member below it must
  // land below the root, not there.
  const std::string tar =
      TarBuilder().Symlink("link", outside_).File("link/f", "inside").Finish();
  absl::StatusOr<std::string> root = Ensure(Make(tar));
  ASSERT_THAT(root, IsOk());
  EXPECT_THAT(testonly::ReadFileToString(*root + outside_ + "/f"),
              IsOkAndHolds("inside"));
  EXPECT_THAT(testonly::ListDirectory(outside_), IsOkAndHolds(IsEmpty()));
  EXPECT_THAT(syscalls::readlink(*root + "/link"), IsOkAndHolds(outside_));
}

TEST_F(ExtractTest, ARelativeSymlinkToADirectoryIsFollowedInTheTree) {
  const std::string tar = TarBuilder()
                              .Dir("real")
                              .Symlink("alias", "real")
                              .File("alias/f", "via")
                              .Finish();
  absl::StatusOr<std::string> root = Ensure(Make(tar));
  ASSERT_THAT(root, IsOk());
  EXPECT_THAT(testonly::ReadFileToString(*root + "/real/f"),
              IsOkAndHolds("via"));
}

TEST_F(ExtractTest, RefusesAMemberThatClimbsAboveTheRoot) {
  for (const char *name : {"../evil", "a/../../evil", "a/../../../evil"}) {
    const Options options = Make(TarBuilder().File(name, "x").Finish());
    EXPECT_THAT(Ensure(options), StatusIs(absl::StatusCode::kInvalidArgument,
                                          HasSubstr("escape")))
        << name;
    EXPECT_THAT(CacheNames(), IsEmpty()) << name;
    EXPECT_THAT(testonly::ListDirectory(dir_ + "/outside"),
                IsOkAndHolds(IsEmpty()));
    EXPECT_THAT(Lstat(dir_ + "/evil"), Not(IsOk()));
    EXPECT_THAT(Lstat(cache_ + "/evil"), Not(IsOk()));
  }
}

TEST_F(ExtractTest, RefusesAnAbsoluteMemberName) {
  const Options options =
      Make(TarBuilder().File(outside_ + "/evil", "x").Finish());
  EXPECT_THAT(Ensure(options), StatusIs(absl::StatusCode::kInvalidArgument,
                                        HasSubstr("absolute")));
  EXPECT_THAT(testonly::ListDirectory(outside_), IsOkAndHolds(IsEmpty()));
  EXPECT_THAT(CacheNames(), IsEmpty());
}

TEST_F(ExtractTest, RefusesAMemberBelowASymlinkThatPointsOut) {
  const Options options = Make(TarBuilder()
                                   .Dir("d")
                                   .Symlink("d/out", "../..")
                                   .File("d/out/evil", "x")
                                   .Finish());
  EXPECT_THAT(Ensure(options), StatusIs(absl::StatusCode::kInvalidArgument,
                                        HasSubstr("escape")));
  EXPECT_THAT(CacheNames(), IsEmpty());
  EXPECT_THAT(Lstat(dir_ + "/evil"), Not(IsOk()));
}

TEST_F(ExtractTest, RefusesADeviceNodeAndOtherUnplaceableMembers) {
  for (char type : {'3', '4', '6'}) {
    const Options options = Make(TarBuilder().Typed(type, "dev/x").Finish());
    EXPECT_THAT(Ensure(options), StatusIs(absl::StatusCode::kInvalidArgument,
                                          HasSubstr("dev/x")))
        << type;
    EXPECT_THAT(CacheNames(), IsEmpty()) << type;
  }
}

TEST_F(ExtractTest, RefusesAHardLinkOutOfTheTree) {
  const Options options =
      Make(TarBuilder().Hardlink("h", "../../etc/passwd").Finish());
  EXPECT_THAT(Ensure(options), StatusIs(absl::StatusCode::kInvalidArgument,
                                        HasSubstr("hard link")));
  EXPECT_THAT(CacheNames(), IsEmpty());
}

TEST_F(ExtractTest, TheKeyIsTheHashAndAFoundKeyReadsNoTar) {
  Options options = Make(TarBuilder().File("f", "x").Finish());
  absl::StatusOr<std::string> first = Ensure(options);
  ASSERT_THAT(first, IsOkAndHolds(cache_ + "/" + hash_ + "-v1"));

  options.tar_path = dir_ + "/missing.tar";
  EXPECT_THAT(Ensure(options), IsOkAndHolds(*first));
  // The tar is not read at all: a file that is not a tar passes too.
  ASSERT_THAT(WriteFile(dir_ + "/junk.tar", "not a tar"), IsOk());
  options.tar_path = dir_ + "/junk.tar";
  EXPECT_THAT(Ensure(options), IsOkAndHolds(*first));
}

TEST_F(ExtractTest, TheFormatVersionIsPartOfTheKey) {
  Options options = Make(TarBuilder().File("f", "x").Finish());
  options.format_version = 7;
  EXPECT_THAT(Ensure(options), IsOkAndHolds(cache_ + "/" + hash_ + "-v7"));
}

TEST_F(ExtractTest, ATarWhoseHashDiffersFromItsFileIsRefused) {
  const Options options =
      Make(TarBuilder().File("f", "x").Finish(), sha256::Hex("some other tar"));
  EXPECT_THAT(Ensure(options), StatusIs(absl::StatusCode::kInvalidArgument,
                                        HasSubstr("differs")));
  EXPECT_THAT(CacheNames(), IsEmpty());
}

TEST_F(ExtractTest, AMalformedHashFileIsRefused) {
  Options options = Make(TarBuilder().File("f", "x").Finish());
  for (const char *text : {"", "abc", "../../etc/passwd  x\n",
                           "E3B0C44298FC1C149AFBF4C8996FB92427AE41E4649B934CA4"
                           "95991B7852B855"}) {
    ASSERT_THAT(WriteFile(options.sha256_path, text), IsOk());
    EXPECT_THAT(Ensure(options), StatusIs(absl::StatusCode::kInvalidArgument))
        << text;
    EXPECT_THAT(CacheNames(), IsEmpty()) << text;
  }
}

TEST_F(ExtractTest, ANotTarFileIsRefused) {
  const Options options = Make("this is not a tar");
  EXPECT_THAT(Ensure(options), StatusIs(absl::StatusCode::kInvalidArgument));
  EXPECT_THAT(CacheNames(), IsEmpty());
}

TEST_F(ExtractTest, ALostRaceIsSuccessAndLeavesNoTemporaryDirectory) {
  Options options = Make(TarBuilder().File("f", "mine").Finish());
  options.before_rename = [&] {
    // Another extractor finishes first.
    ASSERT_THAT(syscalls::mkdir(Key(), 0555), IsOk());
    ASSERT_THAT(WriteFile(Key() + "/theirs", "theirs"), IsOk());
  };
  EXPECT_THAT(Ensure(options), IsOkAndHolds(Key()));
  EXPECT_THAT(CacheNames(), ElementsAre(absl::StrCat(hash_, "-v1")));
  EXPECT_THAT(testonly::ReadFileToString(Key() + "/theirs"),
              IsOkAndHolds("theirs"));
  EXPECT_THAT(Lstat(Key() + "/f"), Not(IsOk()));
}

TEST_F(ExtractTest, AHalfExtractedTreeDoesNotAppearUnderTheKey) {
  // "a" is a file, so "a/b" cannot be placed: the failure comes after "a".
  const Options options =
      Make(TarBuilder().File("a", "x").File("a/b", "y").Finish());
  EXPECT_THAT(Ensure(options), Not(IsOk()));
  EXPECT_THAT(Lstat(Key()), Not(IsOk()));
  EXPECT_THAT(CacheNames(), IsEmpty());
}

TEST_F(ExtractTest, ATemporaryDirectoryOfACrashedExtractorIsNotTheKey) {
  const Options options = Make(TarBuilder().File("f", "x").Finish());
  const std::string stale =
      absl::StrCat(cache_, "/", hash_, "-v1.tmp.", syscalls::getpid());
  ASSERT_THAT(syscalls::mkdir(cache_, 0755), IsOk());
  ASSERT_THAT(syscalls::mkdir(stale, 0755), IsOk());
  ASSERT_THAT(WriteFile(stale + "/junk", "junk"), IsOk());
  absl::StatusOr<std::string> root = Ensure(options);
  ASSERT_THAT(root, IsOkAndHolds(Key()));
  EXPECT_THAT(Lstat(Key() + "/junk"), Not(IsOk()));
  // The extractor's own pid names the leftover: it is removed first.
  EXPECT_THAT(CacheNames(), ElementsAre(absl::StrCat(hash_, "-v1")));
  EXPECT_THAT(testonly::ReadFileToString(Key() + "/f"), IsOkAndHolds("x"));
}

TEST_F(ExtractTest, TheTreeIsReadOnlyAfterwards) {
  const Options options = Make(TarBuilder()
                                   .Mode(0777)
                                   .Dir("d")
                                   .Dir("d/e")
                                   .File("d/e/f", "x")
                                   .Mode(0755)
                                   .Symlink("d/l", "e/f")
                                   .Finish());
  absl::StatusOr<std::string> root = Ensure(options);
  ASSERT_THAT(root, IsOk());
  std::vector<std::string> all = {*root};
  absl::StatusOr<std::vector<std::string>> tree = testonly::ListTree(*root);
  ASSERT_THAT(tree, IsOk());
  all.insert(all.end(), tree->begin(), tree->end());
  EXPECT_GE(all.size(), 5u);
  for (const std::string &path : all) {
    absl::StatusOr<struct stat> st = Lstat(path);
    ASSERT_THAT(st, IsOk()) << path;
    if (S_ISLNK(st->st_mode)) continue;
    EXPECT_EQ(st->st_mode & kWriteBits, 0u) << path;
    EXPECT_NE(st->st_mode & S_IRUSR, 0u) << path;
  }
}

}  // namespace
}  // namespace dcfs::lane_rootfs
