// SPDX-License-Identifier: MIT
// Tests of lane_rootfs_extract over tars made by hand (tar_builder.h). They run
// in the QEMU guest like every test (docs/rules/style/tests-in-qemu.md), as
// root, which no permission bit stops: "read-only" is checked on the modes.
#include "third_party/debian/lane_rootfs_extract.h"

#include <fcntl.h>
#include <sys/file.h>
#include <sys/mount.h>
#include <sys/stat.h>

#include <cstdlib>
#include <initializer_list>
#include <string>
#include <string_view>
#include <thread>
#include <utility>
#include <vector>

#include "absl/cleanup/cleanup.h"
#include "absl/status/status.h"
#include "absl/status/status_matchers.h"
#include "absl/status/statusor.h"
#include "absl/strings/str_cat.h"
#include "absl/synchronization/notification.h"
#include "dcfs/fd.h"
#include "dcfs/syscalls.h"
#include "dcfs/syscalls_flock.h"
#include "dcfs/testonly/files.h"
#include "gmock/gmock.h"
#include "gtest/gtest.h"
#include "third_party/debian/lane_rootfs_events.h"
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
    // The mounts first: RemoveAll must not reach through into them.
    for (auto it = mounts_.rbegin(); it != mounts_.rend(); ++it) {
      EXPECT_THAT(syscalls::umount2(*it, MNT_DETACH), IsOk());
    }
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

  // A tmpfs of `size` at `path` (made if missing), unmounted in TearDown;
  // read-only if `read_only`. Root can mount in the guest.
  void MountTmpfs(const std::string &path, const char *size,
                  bool read_only = false) {
    testonly::RemoveAll(path);
    ASSERT_THAT(syscalls::mkdir(path, 0755), IsOk());
    ASSERT_THAT(syscalls::mount("tmpfs", path, "tmpfs", 0, size), IsOk());
    mounts_.push_back(path);
    if (read_only) {
      ASSERT_THAT(
          syscalls::mount(nullptr, path, nullptr, MS_REMOUNT | MS_RDONLY, size),
          IsOk());
    }
  }

  std::string Key() const { return absl::StrCat(cache_, "/", hash_, "-v1"); }

  // What is in the cache root but the keys' lock files, which Ensure makes
  // before it looks for the tree and never removes: the key and any
  // temporary directory.
  std::vector<std::string> CacheNames() const {
    std::vector<std::string> names =
        testonly::ListDirectory(cache_).value_or(std::vector<std::string>());
    std::erase_if(
        names, [](const std::string &name) { return name.ends_with(".lock"); });
    return names;
  }

  static absl::StatusOr<struct stat> Lstat(const std::string &path) {
    return syscalls::fstatat(DirFd::Cwd(), path, AT_SYMLINK_NOFOLLOW);
  }

  std::string dir_;
  std::string cache_;
  std::string outside_;
  std::string hash_;
  std::vector<std::string> mounts_;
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
  const std::string tar = TarBuilder().File("f", "mine").Finish();
  Options options = Make(tar);
  // The tar is a FIFO: the extractor has passed its check for the key and
  // blocks in open(2) until a writer comes, as it does when another extractor
  // is busy with the same tar.
  ASSERT_THAT(syscalls::unlinkat(DirFd::Cwd(), options.tar_path, 0), IsOk());
  ASSERT_THAT(
      syscalls::mknodat(DirFd::Cwd(), options.tar_path, S_IFIFO | 0644, 0),
      IsOk());
  absl::StatusOr<std::string> result = absl::InternalError("not run");
  absl::Notification writer_open;
  std::thread thread([&] {
    result = Ensure(options);
    // An extractor that failed before it opened the FIFO leaves the test
    // blocked in its open for writing. A reader opened here (O_NONBLOCK, so
    // that this open does not itself wait for a writer) lets that open return,
    // so the failure is reported by the assertions on `result` and not as a
    // hang. It is held until the test has opened the FIFO.
    const absl::StatusOr<FileDescriptor> reader =
        syscalls::open(options.tar_path, O_RDONLY | O_NONBLOCK);
    writer_open.WaitForNotification();
  });
  absl::StatusOr<FileDescriptor> writer = absl::InternalError("not opened");
  // Joins on every exit, early returns of the assertions below included: a
  // joinable std::thread destroyed would call std::terminate.
  const absl::Cleanup join = [&] {
    if (!writer.ok()) {
      // The test's open for writing failed, so nothing will open the FIFO's
      // write end and the extractor stays blocked opening its read end. Open
      // the FIFO for reading and writing (that open does not wait), then put
      // an empty regular file in its place: an extractor already blocked in
      // open(2) is woken by this open, one that has not reached open(2) yet
      // opens the regular file. Either way it reads an empty tar, fails on the
      // hash and returns, so the join below ends and the test fails on the
      // assertion on `writer`.
      const absl::StatusOr<FileDescriptor> wake =
          syscalls::open(options.tar_path, O_RDWR);
      const std::string empty = options.tar_path + ".empty";
      if (WriteFile(empty, "").ok()) {
        (void)syscalls::renameat2(DirFd::Cwd(), empty, DirFd::Cwd(),
                                  options.tar_path, 0);
      }
    }
    if (!writer_open.HasBeenNotified()) writer_open.Notify();
    if (thread.joinable()) thread.join();
  };
  // open(2) for writing returns only when a reader has opened the FIFO.
  writer = syscalls::open(options.tar_path, O_WRONLY);
  writer_open.Notify();
  ASSERT_THAT(writer, IsOk());
  // Another extractor finishes first (the cache root is there: Ensure made
  // it to take its lock).
  ASSERT_THAT(syscalls::mkdir(Key(), 0555), IsOk());
  ASSERT_THAT(WriteFile(Key() + "/theirs", "theirs"), IsOk());
  std::string_view rest = tar;
  while (!rest.empty()) {
    absl::StatusOr<size_t> n =
        syscalls::write(*writer, rest.data(), rest.size());
    ASSERT_THAT(n, IsOk());
    // A return of 0 for a nonzero count would make this loop spin forever
    // (as Unpacker::PlaceFile refuses).
    ASSERT_GT(*n, 0u);
    rest.remove_prefix(*n);
  }
  ASSERT_THAT(writer->Close(), IsOk());
  thread.join();
  EXPECT_THAT(result, IsOkAndHolds(Key()));
  EXPECT_THAT(CacheNames(), ElementsAre(absl::StrCat(hash_, "-v1")));
  EXPECT_THAT(testonly::ReadFileToString(Key() + "/theirs"),
              IsOkAndHolds("theirs"));
  EXPECT_THAT(Lstat(Key() + "/f"), Not(IsOk()));
}

// The lock file of a key (README-lane-rootfs-sweep-lock.md, "Protocol and
// action map": persistent, O_CREAT, never unlinked) is there after Ensure,
// also when the tar is refused, and free again once Ensure has returned.
TEST_F(ExtractTest, EnsureLeavesTheKeysLockFileUnlocked) {
  const Options good = Make(TarBuilder().File("f", "x").Finish());
  ASSERT_THAT(Ensure(good), IsOk());
  const std::string lock = Key() + ".lock";
  absl::StatusOr<struct stat> st = Lstat(lock);
  ASSERT_THAT(st, IsOk());
  EXPECT_TRUE(S_ISREG(st->st_mode));
  absl::StatusOr<FileDescriptor> fd = syscalls::open(lock, O_RDONLY);
  ASSERT_THAT(fd, IsOk());
  EXPECT_THAT(syscalls::flock(*fd, LOCK_EX | LOCK_NB), IsOk());

  const Options refused =
      Make(TarBuilder().File("g", "y").Finish(), sha256::Hex("some other tar"));
  EXPECT_THAT(Ensure(refused), Not(IsOk()));
  EXPECT_THAT(Lstat(absl::StrCat(cache_, "/", sha256::Hex("some other tar"),
                                 "-v1.lock")),
              IsOk());
}

// Ensure holds the key's lock shared from before it looks for the tree until
// it returns (the model's AcquireSH before Probe, lane_rootfs_sweep_lock.tla):
// while it waits for its tar, which is a FIFO here, an exclusive try of
// another open of the lock file is busy.
TEST_F(ExtractTest, EnsureHoldsTheKeySharedWhileItWorks) {
  const std::string tar = TarBuilder().File("f", "x").Finish();
  const Options options = Make(tar);
  ASSERT_THAT(syscalls::unlinkat(DirFd::Cwd(), options.tar_path, 0), IsOk());
  ASSERT_THAT(
      syscalls::mknodat(DirFd::Cwd(), options.tar_path, S_IFIFO | 0644, 0),
      IsOk());
  absl::StatusOr<std::string> result = absl::InternalError("not run");
  std::thread thread([&] {
    result = Ensure(options);
    // As in ALostRaceIsSuccessAndLeavesNoTemporaryDirectory: an extractor
    // that failed before it opened the FIFO would leave the open below
    // blocked; this reader lets it return.
    const absl::StatusOr<FileDescriptor> reader =
        syscalls::open(options.tar_path, O_RDONLY | O_NONBLOCK);
  });
  // open(2) for writing returns when the extractor has opened the FIFO: it
  // has taken the lock and found no tree.
  absl::StatusOr<FileDescriptor> writer =
      syscalls::open(options.tar_path, O_WRONLY);
  absl::StatusOr<FileDescriptor> lock =
      syscalls::open(Key() + ".lock", O_RDONLY);
  const absl::Status busy =
      lock.ok() ? syscalls::flock(*lock, LOCK_EX | LOCK_NB) : lock.status();
  if (writer.ok()) {
    std::string_view rest = tar;
    while (!rest.empty()) {
      absl::StatusOr<size_t> n =
          syscalls::write(*writer, rest.data(), rest.size());
      if (!n.ok() || *n == 0) break;  // the assertion on `result` reports it
      rest.remove_prefix(*n);
    }
    EXPECT_THAT(writer->Close(), IsOk());
  }
  thread.join();
  ASSERT_THAT(writer, IsOk());
  ASSERT_THAT(lock, IsOk());
  EXPECT_THAT(busy, StatusIs(absl::StatusCode::kUnavailable));
  EXPECT_THAT(result, IsOkAndHolds(Key()));
  EXPECT_THAT(syscalls::flock(*lock, LOCK_EX | LOCK_NB), IsOk());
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

// The tests below make the failures of the syscalls with causes that exist:
// a read-only or full filesystem, a name over NAME_MAX, a file where a
// directory is needed, a directory where a file is, a mount point that
// cannot be removed.

// The status of a failed extraction, with the strerror(3) text of its errno.
auto FailsWith(std::string_view why) {
  return StatusIs(::testing::_, HasSubstr(why));
}

TEST_F(ExtractTest, ATarPathThatIsADirectoryFailsToRead) {
  Options options = Make(TarBuilder().File("f").Finish());
  options.tar_path = dir_;  // read(2) on a directory: EISDIR.
  EXPECT_THAT(Ensure(options), FailsWith("Is a directory"));
}

TEST_F(ExtractTest, AMissingTarOrHashFileIsAnError) {
  Options options = Make(TarBuilder().File("f").Finish());
  options.tar_path = dir_ + "/missing.tar";
  EXPECT_THAT(Ensure(options), StatusIs(absl::StatusCode::kNotFound));
  options = Make(TarBuilder().File("f").Finish());
  options.sha256_path = dir_ + "/missing.sha256";
  EXPECT_THAT(Ensure(options), StatusIs(absl::StatusCode::kNotFound));
}

TEST_F(ExtractTest, AKeyThatIsAFileIsRefused) {
  const Options options = Make(TarBuilder().File("f").Finish());
  ASSERT_THAT(syscalls::mkdir(cache_, 0755), IsOk());
  ASSERT_THAT(WriteFile(Key(), "not a directory"), IsOk());
  EXPECT_THAT(Ensure(options), StatusIs(absl::StatusCode::kInvalidArgument,
                                        HasSubstr("is not a directory")));
}

TEST_F(ExtractTest, ACacheRootBelowAFileIsAnError) {
  Options options = Make(TarBuilder().File("f").Finish());
  ASSERT_THAT(WriteFile(dir_ + "/afile", "x"), IsOk());
  options.cache_root = dir_ + "/afile/cache";  // fstatat(2): ENOTDIR.
  EXPECT_THAT(Ensure(options), FailsWith("Not a directory"));
}

TEST_F(ExtractTest, ACacheRootThatCannotBeMadeIsAnError) {
  Options options = Make(TarBuilder().File("f").Finish());
  MountTmpfs(dir_ + "/ro", "size=64k", true);
  options.cache_root = dir_ + "/ro/cache";  // mkdir(2): EROFS.
  EXPECT_THAT(Ensure(options), FailsWith("Read-only file system"));
}

TEST_F(ExtractTest, AReadOnlyCacheRootFailsAndLeavesNothing) {
  const Options options = Make(TarBuilder().File("f").Finish());
  MountTmpfs(cache_, "size=64k", true);  // mkdir of the tmp tree: EROFS.
  EXPECT_THAT(Ensure(options), FailsWith("Read-only file system"));
  EXPECT_THAT(CacheNames(), IsEmpty());
}

TEST_F(ExtractTest, AFullCacheRootFailsTheWriteAndRemovesTheTree) {
  const Options options = Make(TarBuilder()
                                   .File("small", "x")
                                   .File("big", std::string(1 << 20, 'b'))
                                   .Finish());
  MountTmpfs(cache_, "size=64k");  // write(2): ENOSPC.
  EXPECT_THAT(Ensure(options), FailsWith("No space left"));
  EXPECT_THAT(CacheNames(), IsEmpty());
}

TEST_F(ExtractTest, AStaleTreeThatCannotBeRemovedFailsTheExtraction) {
  const Options options = Make(TarBuilder().File("f", "x").Finish());
  const std::string stale =
      absl::StrCat(cache_, "/", hash_, "-v1.tmp.", syscalls::getpid());
  ASSERT_THAT(syscalls::mkdir(cache_, 0755), IsOk());
  ASSERT_THAT(syscalls::mkdir(stale, 0755), IsOk());
  // A mount point cannot be unlinked or removed (rmdir(2), EBUSY): a
  // directory that is one, and a file that is one (a bind mount).
  MountTmpfs(stale + "/m", "size=64k");
  ASSERT_THAT(WriteFile(stale + "/file", "x"), IsOk());
  ASSERT_THAT(WriteFile(dir_ + "/source", "x"), IsOk());
  ASSERT_THAT(syscalls::mount((dir_ + "/source").c_str(), stale + "/file",
                              nullptr, MS_BIND, nullptr),
              IsOk());
  mounts_.push_back(stale + "/file");
  // The removal is best effort, so the failure shows at the mkdir of the
  // tmp tree that is still there.
  EXPECT_THAT(Ensure(options), FailsWith("File exists"));
  EXPECT_THAT(Lstat(Key()), Not(IsOk()));
}

TEST_F(ExtractTest, AStaleTreeWithAReadOnlyMountPointFailsTheExtraction) {
  const Options options = Make(TarBuilder().File("f", "x").Finish());
  const std::string stale =
      absl::StrCat(cache_, "/", hash_, "-v1.tmp.", syscalls::getpid());
  ASSERT_THAT(syscalls::mkdir(cache_, 0755), IsOk());
  ASSERT_THAT(syscalls::mkdir(stale, 0755), IsOk());
  // The mount point makes the stale tree unremovable (rmdir(2): EBUSY, which
  // RemoveTree ignores), so mkdir of the tmp tree returns EEXIST.
  MountTmpfs(stale + "/ro", "size=64k", true);
  EXPECT_THAT(Ensure(options), FailsWith("File exists"));
}

TEST_F(ExtractTest, ANameOverNameMaxFailsEachKindOfMember) {
  const std::string name(300, 'n');  // NAME_MAX is 255 (path_resolution(7)).
  const auto fails = [&](TarBuilder tar) {
    testonly::RemoveAll(cache_);
    EXPECT_THAT(Ensure(Make(tar.Finish())), FailsWith("File name too long"));
    EXPECT_THAT(CacheNames(), IsEmpty());
  };
  fails(TarBuilder(true).GnuLong('L', name).File("x", "f"));
  fails(TarBuilder(true).GnuLong('L', name).Dir("x"));
  fails(TarBuilder(true).GnuLong('L', name + "/f").File("x", "f"));
  fails(TarBuilder(true).GnuLong('L', name).Symlink("x", "t"));
  fails(TarBuilder(true).File("f").GnuLong('L', name).Hardlink("x", "f"));
}

TEST_F(ExtractTest, ADirectoryOverAFileIsRefused) {
  const Options options = Make(TarBuilder().File("a", "x").Dir("a").Finish());
  EXPECT_THAT(Ensure(options),
              FailsWith("Not a directory"));  // openat O_DIRECTORY: ENOTDIR.
  EXPECT_THAT(CacheNames(), IsEmpty());
}

TEST_F(ExtractTest, AFileSymlinkOrLinkOverADirectoryIsRefused) {
  // unlink(2) on a directory: EISDIR.
  for (TarBuilder tar : {TarBuilder().Dir("d").File("d", "x"),
                         TarBuilder().Dir("d").Symlink("d", "t"),
                         TarBuilder().File("f").Dir("d").Hardlink("d", "f")}) {
    testonly::RemoveAll(cache_);
    EXPECT_THAT(Ensure(Make(tar.Finish())), FailsWith("Is a directory"));
    EXPECT_THAT(CacheNames(), IsEmpty());
  }
}

TEST_F(ExtractTest, AHardLinkBeforeItsTargetOrToADirectoryFails) {
  // linkat(2): ENOENT for a target not placed yet, EPERM for a directory.
  const Options before =
      Make(TarBuilder().Hardlink("h", "f").File("f").Finish());
  EXPECT_THAT(Ensure(before), FailsWith("No such file"));
  testonly::RemoveAll(cache_);
  const Options dir = Make(TarBuilder().Dir("d").Hardlink("h", "d").Finish());
  EXPECT_THAT(Ensure(dir), FailsWith("not permitted"));
  EXPECT_THAT(CacheNames(), IsEmpty());
}

TEST_F(ExtractTest, ASymlinkOrLinkNamedAsTheRootIsRefused) {
  const Options symlink = Make(TarBuilder().Symlink(".", "x").Finish());
  EXPECT_THAT(Ensure(symlink), FailsWith("a symlink cannot be the root"));
  testonly::RemoveAll(cache_);
  const Options link = Make(TarBuilder().File("f").Hardlink(".", "f").Finish());
  EXPECT_THAT(Ensure(link), FailsWith("a link cannot be the root"));
  testonly::RemoveAll(cache_);
  const Options dot = Make(TarBuilder().File("f").Hardlink("h", ".").Finish());
  EXPECT_THAT(Ensure(dot), FailsWith("leave the tree"));
  testonly::RemoveAll(cache_);
  const Options file = Make(TarBuilder().File(".", "x").Finish());
  EXPECT_THAT(Ensure(file), FailsWith("a file cannot be the root"));
}

// The events of a run, in process: each line its event's name, then its
// fields as name=value.
class Lines : public Events {
 public:
  bool Recording() const override { return true; }
  void Emit(std::string_view ev, std::initializer_list<Field> fields) override {
    std::string line(ev);
    for (const Field &field : fields) {
      absl::StrAppend(&line, " ", field.name, "=", field.value);
    }
    lines.push_back(std::move(line));
  }
  std::vector<std::string> Events() const {
    std::vector<std::string> events;
    for (const std::string &line : lines) {
      events.push_back(line.substr(0, line.find(' ')));
    }
    return events;
  }
  std::vector<std::string> lines;
};

TEST_F(ExtractTest, ASweepComesAfterAnEnsure) {
  Options options = Make(TarBuilder().File("f", "x").Finish());
  absl::StatusOr<Lease> lease = Lease::Take(options);
  ASSERT_THAT(lease, IsOk());
  EXPECT_THAT(lease->Sweep(), StatusIs(absl::StatusCode::kFailedPrecondition));
}

// The model's CreateTrashFail: a sweep whose mkdtemp fails (here the cache
// root is a read-only tmpfs, mkdir(2) EROFS) ends there, lets the sweep lock
// go, and returns the error; the lease is let go once, when the last owner
// goes.
TEST_F(ExtractTest, ASweepWhoseTrashCannotBeMadeEndsAndReportsIt) {
  MountTmpfs(cache_, "size=1m");
  Lines events;
  Options options = Make(TarBuilder().File("f", "x").Finish());
  options.events = &events;
  {
    absl::StatusOr<Lease> taken = Lease::Take(options);
    ASSERT_THAT(taken, IsOk());
    Lease lease = *std::move(taken);
    ASSERT_THAT(lease.Ensure(), IsOkAndHolds(Key()));
    // The first sweep makes the sweep lock's file.
    ASSERT_THAT(lease.Sweep(), IsOk());
    ASSERT_THAT(syscalls::mount(nullptr, cache_, nullptr,
                                MS_REMOUNT | MS_RDONLY, "size=1m"),
                IsOk());
    events.lines.clear();
    EXPECT_THAT(lease.Sweep(), FailsWith("Read-only file system"));
    EXPECT_THAT(events.Events(), ElementsAre("lock_ex_try", "old_trash_done",
                                             "mkdtemp", "release_ex"));
    ASSERT_EQ(events.lines.size(), 4u);
    EXPECT_EQ(events.lines[2], "mkdtemp res=error_return");
    events.lines.clear();
  }
  EXPECT_THAT(events.lines, ElementsAre("release_sh"));
  EXPECT_THAT(Ensure(options), IsOkAndHolds(Key()));
}

}  // namespace
}  // namespace dcfs::lane_rootfs
