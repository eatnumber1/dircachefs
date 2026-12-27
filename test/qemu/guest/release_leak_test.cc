// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
// A written file's last close and last FORGET leak no descriptor (the backing
// file, its passthrough registration, the O_PATH one held until the FORGET)
// when the writes they make to the cache database fail. They fail because the
// test holds the database's one writer lock, and dcfs sets no busy timeout
// (sqlite.cc). The release's own read of the attributes cannot be made to fail
// from here: dir_cache_fs_test.cc's
// AFailedReadAtTheLastWritableReleaseLeaksNothing has that case.
// The comments name the checks of the shell script this replaced.
#include <fcntl.h>

#include <memory>
#include <string>
#include <string_view>
#include <vector>

#include "absl/status/status_macros.h"
#include "absl/status/status_matchers.h"
#include "absl/status/statusor.h"
#include "absl/strings/match.h"
#include "absl/strings/str_cat.h"
#include "bedrock/backing_syscalls.h"
#include "bedrock/fd.h"
#include "bedrock/syscalls.h"
#include "bedrock/testonly/assert_ok_and_assign.h"
#include "bedrock/testonly/files.h"
#include "dcfs/sqlite.h"
#include "gmock/gmock.h"
#include "gtest/gtest.h"
#include "test/qemu/guest/daemon_costs.h"
#include "test/qemu/guest/guest.h"
#include "test/qemu/guest/reclaim.h"

namespace dcfs {
namespace {

using ::absl_testing::IsOk;
using ::absl_testing::IsOkAndHolds;
using ::testing::ContainsRegex;
using ::testing::Gt;
using ::testing::SizeIs;

constexpr std::string_view kCache = "/cache/dcfs.db";
constexpr std::string_view kCounters = "/tmp/counters";
constexpr std::string_view kFile = "/mnt/leak-test";
constexpr std::string_view kContents = "sixteen bytes...";

// What the open descriptors of the process `pid` are, but for its counters
// file, which the checking daemon has open now and then.
absl::StatusOr<std::vector<std::string>> Descriptors(pid_t pid) {
  std::string directory = absl::StrCat("/proc/", pid, "/fd");
  ASSIGN_OR_RETURN(std::vector<std::string> numbers, ListDirectory(directory));
  std::vector<std::string> targets;
  targets.reserve(numbers.size());
  for (std::string_view number : numbers) {
    ASSIGN_OR_RETURN(std::string target,
                     syscalls::readlink(absl::StrCat(directory, "/", number)));
    if (!absl::StartsWith(target, kCounters)) targets.push_back(target);
  }
  return targets;
}

TEST(ReleaseLeakTest, AFailedRecordOfAWrittenFileLeaksNoDescriptor) {
  std::string source = absl::StrCat(TestTmp(), "/src");
  ASSERT_THAT(Mkdir(source), IsOk());
  // No sync point of dcfs's own competes for the lock.
  ASSERT_OK_AND_ASSIGN(QuietWriteback quiet, QuietWriteback::Pin());
  ASSERT_THAT(CountInto(std::string(kCounters)), IsOk());
  // mount.
  ASSERT_OK_AND_ASSIGN(std::unique_ptr<DcfsMount> mount,
                       DcfsMount::Start({.source = source,
                                         .mountpoint = "/mnt",
                                         .cache_db = std::string(kCache)}));
  ASSERT_OK_AND_ASSIGN(pid_t pid, mount->Running());
  // Answered only once the daemon's loop runs: the count is the steady state's.
  ASSERT_THAT(ListDirectory("/mnt"), IsOk());
  ASSERT_OK_AND_ASSIGN(std::vector<std::string> before, Descriptors(pid));

  // writehold-ready, open-allocates-fd.
  {
    ASSERT_OK_AND_ASSIGN(
        FileDescriptor file,
        BackingOpenat(DirFd::kCwd, kFile, O_WRONLY | O_CREAT | O_EXCL, 0644));
    ASSERT_THAT(BackingWrite(file, kContents.data(), kContents.size()),
                IsOkAndHolds(kContents.size()));
    EXPECT_THAT(Descriptors(pid), IsOkAndHolds(SizeIs(Gt(before.size()))));

    // sqlite-lock-ready.
    sqlite3::ConnectionFactory factory = {.path = std::string(kCache),
                                          .vfs_name = ""};
    ASSERT_OK_AND_ASSIGN(sqlite3::Connection lock, factory.Open());
    ASSERT_THAT(lock.Exec("BEGIN IMMEDIATE"), IsOk());

    // The last close, then the last FORGET, under the lock. The dentry LRU
    // gives a name a second chance, so the caches are dropped twice. Nothing
    // holds an inode of the mount now, so the kernel forgets every one.
    file = FileDescriptor();
    ASSERT_THAT(DropKernelCaches(), IsOk());
    ASSERT_THAT(DropKernelCaches(), IsOk());
    ASSERT_THAT(
        WaitForForgets(
            {.counters = std::string(kCounters), .mount = "/mnt", .pid = pid}),
        IsOk());
    ASSERT_THAT(lock.Exec("ROLLBACK"), IsOk());
  }

  // forget-record-failed-as-forced. The checking daemon counts a request at its
  // end, so the line is in the log by now.
  EXPECT_THAT(
      mount->Log(),
      IsOkAndHolds(ContainsRegex(
          "could not (record|begin reconciling) the attributes of [^\n]*"
          "written inode[^\n]*leaving them")))
      << "no write of the FORGET failed: the lock was not in its way";
  // no-fd-leak.
  EXPECT_THAT(Descriptors(pid), IsOkAndHolds(SizeIs(before.size())))
      << "before the open: " << ::testing::PrintToString(before);
  // daemon-still-alive.
  EXPECT_THAT(mount->Alive(), IsOk());
  // attrs-repopulate-after-forced-failure.
  EXPECT_THAT(FileSize(kFile), IsOkAndHolds(kContents.size()));
  EXPECT_THAT(mount->Unmount(), IsOk());

  // no-reclaim: the FORGETs were the test's own, not those of a kernel short of
  // memory.
  EXPECT_THAT(NothingReclaimed(), IsOk());
}

}  // namespace
}  // namespace dcfs
