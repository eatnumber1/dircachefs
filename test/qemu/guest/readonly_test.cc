// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
// Metadata is served from the cache: names, attributes and link targets are the
// backing filesystem's, inode numbers included, and a listing of the tree that
// was made before reads nothing from the backing disk, also after a restart
// with the same cache. And a filesystem mounted below SOURCE while dcfs runs is
// not seen: dcfs reads SOURCE through a clone of its mount without the mounts
// below it. (One mounted before the start: deployment_test.cc.)
// The comments name the checks of the shell script this replaced.
#include <fcntl.h>
#include <sys/stat.h>  // IWYU pragma: keep (struct stat)

#include <array>
#include <cstddef>
#include <cstdint>
#include <memory>
#include <string>
#include <string_view>
#include <vector>

#include "absl/base/nullability.h"
#include "absl/status/status.h"
#include "absl/status/status_macros.h"
#include "absl/status/status_matchers.h"
#include "absl/status/statusor.h"
#include "absl/strings/str_cat.h"
#include "bedrock/backing_syscalls.h"
#include "bedrock/fd.h"
#include "bedrock/syscalls.h"
#include "bedrock/testonly/assert_ok_and_assign.h"
#include "bedrock/testonly/files.h"
#include "gmock/gmock.h"
#include "gtest/gtest.h"
#include "test/qemu/guest/daemon_costs.h"
#include "test/qemu/guest/dcfs_mount.h"
#include "test/qemu/guest/error_lines.h"
#include "test/qemu/guest/guest.h"

namespace dcfs {
namespace {

using ::absl_testing::IsOk;
using ::absl_testing::IsOkAndHolds;
using ::absl_testing::StatusIs;
using ::testing::ElementsAre;
using ::testing::Gt;
using ::testing::IsEmpty;

constexpr std::string_view kMnt = "/mnt";
constexpr size_t kFiles = 50;

// What find(1) and stat(1) show of the tree at `root`: a line for each entry,
// the root's first, with its path below the root.
absl::StatusOr<std::vector<std::string>> Listing(std::string_view root) {
  ASSIGN_OR_RETURN(std::vector<std::string> paths, ListTree(root));
  paths.insert(paths.begin(), std::string(root));
  std::vector<std::string> lines;
  lines.reserve(paths.size());
  for (const std::string &path : paths) {
    ASSIGN_OR_RETURN(struct stat st,
                     BackingFstatat(DirFd::kCwd, path, AT_SYMLINK_NOFOLLOW));
    std::string target;
    if (S_ISLNK(st.st_mode)) {
      ASSIGN_OR_RETURN(target, syscalls::readlink(path));
    }
    lines.push_back(absl::StrCat(path.substr(root.size()), " ino=", st.st_ino,
                                 " mode=", absl::Hex(st.st_mode),
                                 " nlink=", st.st_nlink, " uid=", st.st_uid,
                                 " gid=", st.st_gid, " size=", st.st_size, " ",
                                 target));
  }
  return lines;
}

class ReadonlyTest : public ::testing::Test {
 protected:
  void SetUp() override {
    ASSERT_THAT(Mkdir(source_), IsOk());
    ASSERT_THAT(CountInto(daemon_.counters), IsOk());
  }

  void TearDown() override {
    if (mount_ != nullptr) EXPECT_THAT(mount_->Unmount(), IsOk());
  }

  // mount, restart-mount.
  absl::Status Start() {
    ASSIGN_OR_RETURN(
        mount_, StartDcfsMount({.source = source_,
                                .mountpoint = std::string(kMnt),
                                .cache_db = absl::StrCat("/cache/", name_)}));
    ASSIGN_OR_RETURN(daemon_.pid, mount_->Running());
    return absl::OkStatus();
  }

  std::string Src(std::string_view name) const {
    return absl::StrCat(source_, "/", name);
  }
  static std::string Mnt(std::string_view name) {
    return absl::StrCat(kMnt, "/", name);
  }

  // Three levels of directories, one of them empty, with files, a symlink and
  // two names of one file.
  absl::Status MakeTree() const {
    for (std::string_view name : {"d1", "d1/d2", "d1/d2/d3", "empty"}) {
      RETURN_IF_ERROR(Mkdir(Src(name)));
    }
    constexpr auto kDirectories =
        std::to_array<std::string_view>({"", "d1/", "d1/d2/"});
    for (size_t i = 0; i < kFiles; ++i) {
      RETURN_IF_ERROR(
          WriteFile(Src(absl::StrCat(kDirectories.at(i % kDirectories.size()),
                                     "file_", i, ".txt")),
                    absl::StrCat("content ", i, "\n")));
    }
    RETURN_IF_ERROR(WriteFile(Src("d1/d2/d3/deep.txt"), "deep content\n"));
    RETURN_IF_ERROR(
        BackingSymlinkat("d1/file_1.txt", DirFd::kCwd, Src("link_to_file")));
    RETURN_IF_ERROR(WriteFile(Src("hardlink1"), "hardlinked content\n"));
    return BackingLinkat(DirFd::kCwd, Src("hardlink1"), DirFd::kCwd,
                         Src("hardlink2"), 0);
  }

  // warm-metadata-vdb, warm-after-restart-vdb: a listing of the mount, listed
  // before, after the caches are dropped.
  void ExpectListedFromTheCache(const std::vector<std::string> &listing) const {
    ASSERT_THAT(DropCachesQuiesced(source_), IsOk());
    ASSERT_THAT(WaitForForgets(daemon_), IsOk());
    ASSERT_OK_AND_ASSIGN(uint64_t before, CostCgroupReadRequests("vdb"));
    EXPECT_THAT(Listing(kMnt), IsOkAndHolds(listing));
    EXPECT_THAT(CostCgroupReadRequests("vdb"), IsOkAndHolds(before));
    // counter-sanity: the drop left neither the file's metadata nor its few
    // bytes in memory, and the counter sees a read.
    EXPECT_THAT(ReadFileToString(Src("file_0.txt")),
                IsOkAndHolds("content 0\n"));
    EXPECT_THAT(CostCgroupReadRequests("vdb"), IsOkAndHolds(Gt(before)));
  }

  std::string name_ =
      ::testing::UnitTest::GetInstance()->current_test_info()->name();
  std::string source_ = absl::StrCat(TestTmp(), "/", name_);
  DaemonCounters daemon_ = {.counters = absl::StrCat("/tmp/", name_),
                            .mount = std::string(kMnt)};
  std::unique_ptr<DaemonMount> absl_nullable mount_;
};

// st-ino-backing, listing-matches, lookup-enoent.
TEST_F(ReadonlyTest, AListedTreeIsServedFromTheCacheAlsoAfterARestart) {
  ASSERT_THAT(MakeTree(), IsOk());
  ASSERT_THAT(Start(), IsOk());
  ASSERT_OK_AND_ASSIGN(std::vector<std::string> listing, Listing(kMnt));
  EXPECT_THAT(Listing(source_), IsOkAndHolds(listing));
  EXPECT_THAT(BackingFstatat(DirFd::kCwd, Mnt("nope")),
              StatusIs(absl::StatusCode::kNotFound));
  ExpectListedFromTheCache(listing);

  ASSERT_THAT(mount_->Unmount(), IsOk());
  ASSERT_THAT(Start(), IsOk());
  ExpectListedFromTheCache(listing);
}

// covered-listed, covered-writable, covered-no-error.
TEST_F(ReadonlyTest, AFilesystemMountedBelowTheSourceIsNotSeen) {
  ASSERT_THAT(Start(), IsOk());
  ASSERT_THAT(Mkdir(Src("mp")), IsOk());
  ASSERT_THAT(WriteFile(Src("mp/covered"), "covered\n"), IsOk());
  ASSERT_THAT(BackingMount("/dev/vdc", Src("mp"), "ext4", 0, nullptr), IsOk());
  EXPECT_THAT(WriteFile(Src("mp/on-vdc"), "on-vdc\n"), IsOk());

  EXPECT_THAT(ListDirectory(Mnt("mp")), IsOkAndHolds(ElementsAre("covered")));
  EXPECT_THAT(WriteFile(Mnt("mp/new"), "new\n"), IsOk());
  ASSERT_OK_AND_ASSIGN(std::string log, mount_->Log());
  EXPECT_THAT(ErrorLines(log), IsEmpty());

  // The new file is in the directory that vdc covered.
  ASSERT_THAT(BackingUmount2(Src("mp"), 0), IsOk());
  EXPECT_THAT(ListDirectory(Src("mp")),
              IsOkAndHolds(ElementsAre("covered", "new")));
}

}  // namespace
}  // namespace dcfs
