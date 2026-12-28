// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
// SnapRAID v15.2, built from its pinned source (third_party/snapraid), runs in
// the guest (row F1613): it prints its version line and syncs one data disk
// to one parity file, and its `snapshot` option makes a read-only snapshot of
// the btrfs data disk in the disk's `.snapraid/`. This is the base of the
// test that runs it over a pool dcfs serves.

#include <sys/stat.h>
#include <sys/wait.h>

#include <string>
#include <string_view>
#include <vector>

#include "absl/status/status.h"
#include "absl/status/status_macros.h"
#include "absl/status/status_matchers.h"
#include "absl/status/statusor.h"
#include "absl/strings/str_cat.h"
#include "bedrock/subprocess.h"
#include "bedrock/syscalls.h"
#include "bedrock/testonly/assert_ok_and_assign.h"
#include "bedrock/testonly/process.h"
#include "gmock/gmock.h"
#include "gtest/gtest.h"
#include "test/qemu/guest/guest.h"

namespace dcfs {
namespace {

using ::absl_testing::IsOk;

// Where qemu_cc_test's `snapraid` puts it.
constexpr std::string_view kSnapraid = "/test/data/snapraid";

// The first inode number of a btrfs subvolume (BTRFS_FIRST_FREE_OBJECTID, 256):
// the root of a subvolume, which a snapshot is, is the directory with it.
constexpr ino_t kBtrfsSubvolumeRootInode = 256;

// What a run printed and how it exited.
struct Result {
  int exit_code;
  std::string output;
};

absl::StatusOr<Result> RunSnapraid(std::vector<std::string> args) {
  args.insert(args.begin(), std::string(kSnapraid));
  ASSIGN_OR_RETURN(ProgramRun run,
                   RunProgram(kSnapraid, args, Capture::kOutput));
  if (!WIFEXITED(run.wait_status)) {
    return absl::InternalError(
        absl::StrCat(kSnapraid, ": ", DescribeWaitStatus(run.wait_status)));
  }
  return Result{.exit_code = WEXITSTATUS(run.wait_status),
                .output = run.output};
}

TEST(SnapraidSmokeTest, PrintsTheVersionOfTheTag) {
  ASSERT_OK_AND_ASSIGN(Result result, RunSnapraid({"-V"}));
  EXPECT_EQ(result.exit_code, 0) << result.output;
  // An upstream build, not Debian's, whose package prints "vnone": the 15.2
  // is config.h's, the version autover.sh reads from the tag.
  EXPECT_EQ(
      result.output,
      "SnapRAID CLI v15.2 by Andrea Mazzoleni, https://www.snapraid.it\n");
}

// vdb, a btrfs, holds everything: the data disk is a directory of it, and the
// parity and content files are beside that. The test's directory is the
// btrfs's top-level subvolume, where `.snapraid/` goes. SnapRAID refuses a
// parity or a second content file on the data disk's device, so every run is
// given its hidden --test-skip-device, which turns those checks off; the
// layout of the file server (a disk of its own for each) is the later test's.
class SnapraidSyncTest : public testing::Test {
 protected:
  void SetUp() override {
    data_ = absl::StrCat(TestTmp(), "/data");
    meta_ = absl::StrCat(TestTmp(), "/meta");
    ASSERT_THAT(Mkdir(data_), IsOk());
    ASSERT_THAT(Mkdir(meta_), IsOk());
    config_ = absl::StrCat(meta_, "/snapraid.conf");
    ASSERT_THAT(
        WriteFile(config_,
                  absl::StrCat("parity ", meta_, "/snapraid.parity\ncontent ",
                               meta_, "/snapraid.content\ndata d1 ", data_,
                               "/\nsnapshot\n")),
        IsOk());
  }

  std::string data_;
  std::string meta_;
  std::string config_;
};

TEST_F(SnapraidSyncTest, SyncsAndSnapshotsTheBtrfsDataDisk) {
  ASSERT_THAT(WriteFile(absl::StrCat(data_, "/file"), "some data\n"), IsOk());

  ASSERT_OK_AND_ASSIGN(
      Result sync, RunSnapraid({"--test-skip-device", "-c", config_, "sync"}));
  EXPECT_EQ(sync.exit_code, 0) << sync.output;

  EXPECT_THAT(syscalls::stat(absl::StrCat(meta_, "/snapraid.parity")), IsOk());
  EXPECT_THAT(syscalls::stat(absl::StrCat(meta_, "/snapraid.content")), IsOk());
  // A sync leaves the `stable` snapshot of the disk in `.snapraid/`.
  ASSERT_OK_AND_ASSIGN(
      struct stat stable,
      syscalls::stat(absl::StrCat(TestTmp(), "/.snapraid/stable")));
  EXPECT_TRUE(S_ISDIR(stable.st_mode));
  EXPECT_EQ(stable.st_ino, kBtrfsSubvolumeRootInode);
  EXPECT_THAT(
      syscalls::stat(absl::StrCat(TestTmp(), "/.snapraid/stable/data/file")),
      IsOk());
}

}  // namespace
}  // namespace dcfs
