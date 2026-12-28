// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
// Two kernel facts the daemon's exact waits rest on. A directory opened by
// file handle after a restart makes the kernel LOOKUP "." and ".." (the root,
// which it never forgets while mounted): the daemon holds nodeid 1's lookup
// until the unmount, so a wait for `lookup_nodes` 0 hangs (crash_test.cc, with
// Main's next landing, waits for 1). And the kernel sends one RELEASE per
// OPEN or CREATE the daemon replied OK to, RELEASEDIR per OPENDIR, none for a
// refused one. Linux v7.3-rc7, fs/fuse: inode.c fuse_get_parent, file.c
// fuse_open, fuse_sync_release.
#include <fcntl.h>
// include-cleaner looks for setenv in <stdlib.h>, not <cstdlib>.
// NOLINTNEXTLINE(modernize-deprecated-headers): the function's header
#include <stdlib.h>

#include <cstddef>
#include <cstdint>
#include <memory>
#include <string>
#include <string_view>
#include <utility>

#include "absl/container/fixed_array.h"
#include "absl/status/status.h"
#include "absl/status/status_macros.h"
#include "absl/status/status_matchers.h"
#include "absl/status/statusor.h"
#include "absl/strings/numbers.h"
#include "absl/strings/str_cat.h"
#include "absl/strings/str_split.h"
#include "bedrock/backing_syscalls.h"
#include "bedrock/fd.h"
#include "bedrock/testonly/assert_ok_and_assign.h"
#include "bedrock/testonly/files.h"
#include "bedrock/testonly/process.h"
#include "gmock/gmock.h"
#include "gtest/gtest.h"
#include "test/qemu/guest/dcfs_mount.h"
#include "test/qemu/guest/guest.h"

namespace dcfs {
namespace {

using ::absl_testing::IsOk;
using ::testing::Not;

constexpr std::string_view kTestutil = "/test/data/testutil";
constexpr std::string_view kDropCaches = "/proc/sys/vm/drop_caches";
// echo 2 > drop_caches: free reclaimable slab objects (dentries and inodes),
// not the page cache (Documentation/admin-guide/sysctl/vm.rst).
constexpr std::string_view kDropDentriesAndInodes = "2";
// The handle's size is at most MAX_HANDLE_SZ (name_to_handle_at(2)).
constexpr size_t kMaxHandleBytes = 128;

// One mount of a source directory with a directory `d` in it, and the file
// the checking daemon writes its counters to.
struct Scenario {
  MountSpec spec;
  std::string counters;
};

// The value of `key` in the counters file `text`; NotFound if it has no such
// line, which a guest that reads a 0 into an expectation must not take for 0.
absl::StatusOr<uint64_t> Counter(std::string_view text, std::string_view key) {
  for (std::string_view line : absl::StrSplit(text, '\n')) {
    std::pair<std::string_view, std::string_view> kv =
        absl::StrSplit(line, ' ');
    uint64_t value = 0;
    if (kv.first == key && absl::SimpleAtoi(kv.second, &value)) return value;
  }
  return absl::NotFoundError(absl::StrCat("no counter ", key));
}

absl::StatusOr<uint64_t> CounterOf(const Scenario &s, std::string_view key) {
  ASSIGN_OR_RETURN(std::string text, ReadFileToString(s.counters));
  return Counter(text, key);
}

absl::StatusOr<Scenario> NewScenario(std::string_view name) {
  Scenario s;
  s.spec = {.source = absl::StrCat(TestTmp(), "/", name, "-src"),
            .mountpoint = absl::StrCat("/mnt/", name),
            .cache_db = absl::StrCat("/tmp/", name, "-cache/db")};
  RETURN_IF_ERROR(Mkdir(s.spec.source));
  RETURN_IF_ERROR(Mkdir(s.spec.mountpoint));
  RETURN_IF_ERROR(Mkdir(absl::StrCat("/tmp/", name, "-cache")));
  RETURN_IF_ERROR(Mkdir(absl::StrCat(s.spec.source, "/d")));
  s.counters = absl::StrCat("/tmp/", name, "-counters");
  // The daemons the test starts inherit the name of their counters file.
  // NOLINTBEGIN(concurrency-mt-unsafe): single-threaded here
  if (::setenv("DCFS_COUNTERS_FILE", s.counters.c_str(), 1) != 0) {
    return absl::InternalError("setenv DCFS_COUNTERS_FILE");
  }
  // NOLINTEND(concurrency-mt-unsafe)
  return s;
}

// Waits, with no timer, until the daemon's counters file says `predicate`; an
// error at once if `daemon` ends first.
absl::Status WaitForCounters(const Scenario &s, const DaemonMount &daemon,
                             std::string_view predicate) {
  ASSIGN_OR_RETURN(pid_t pid, daemon.Running());
  return RunCommand({std::string(kTestutil), "waitcount", s.counters,
                     std::string(predicate), "--", absl::StrCat(pid)});
}

// A mount of `s`, d's handle taken, the daemon killed and a new one started
// over the same cache: every dentry the kernel had is gone with the old mount.
struct Restarted {
  // Parentheses: braces would be the initializer list of one byte.
  absl::FixedArray<unsigned char> handle =
      absl::FixedArray<unsigned char>(sizeof(file_handle) + kMaxHandleBytes);
  std::unique_ptr<DaemonMount> mount;
};

absl::StatusOr<std::unique_ptr<Restarted>> RestartWithHandleOfD(
    const Scenario &s) {
  auto restarted = std::make_unique<Restarted>();
  ASSIGN_OR_RETURN(std::unique_ptr<DaemonMount> first, StartDcfsMount(s.spec));
  auto *handle = reinterpret_cast<file_handle *>(restarted->handle.data());
  handle->handle_bytes = kMaxHandleBytes;
  int mount_id = 0;
  RETURN_IF_ERROR(BackingNameToHandleAt(
      DirFd::kCwd, absl::StrCat(s.spec.mountpoint, "/d"), *handle, mount_id));
  RETURN_IF_ERROR(first->Crash());
  ASSIGN_OR_RETURN(restarted->mount, StartDcfsMount(s.spec));
  return restarted;
}

// The daemon has had no LOOKUP and no STATFS (the barrier below counts the
// first), and holds a lookup of no inode.
absl::Status ExpectFreshDaemon(const Scenario &s) {
  ASSIGN_OR_RETURN(uint64_t lookups, CounterOf(s, "request.LOOKUP"));
  ASSIGN_OR_RETURN(uint64_t nodes, CounterOf(s, "lookup_nodes"));
  ASSIGN_OR_RETURN(uint64_t statfs, CounterOf(s, "ended.STATFS"));
  if (lookups != 0 || nodes != 0 || statfs != 0) {
    return absl::FailedPreconditionError(
        absl::StrCat("a new daemon already has LOOKUP ", lookups,
                     ", lookup_nodes ", nodes, " and STATFS ", statfs));
  }
  return absl::OkStatus();
}

TEST(KernelFactsFuseRootTest,
     OpeningADirectoryByHandleLooksUpTheRootAndNeverForgetsIt) {
  ASSERT_OK_AND_ASSIGN(Scenario s, NewScenario("byhandle"));
  ASSERT_OK_AND_ASSIGN(std::unique_ptr<Restarted> restarted,
                       RestartWithHandleOfD(s));
  ASSERT_THAT(ExpectFreshDaemon(s), IsOk());
  auto *handle = reinterpret_cast<file_handle *>(restarted->handle.data());

  uint64_t lookups_after_open = 0;
  uint64_t nodes_with_fd_open = 0;
  uint64_t root_with_fd_open = 0;
  {
    ASSERT_OK_AND_ASSIGN(
        FileDescriptor mount_fd,
        BackingOpenat(DirFd::kCwd, s.spec.mountpoint, O_RDONLY | O_DIRECTORY));
    ASSERT_OK_AND_ASSIGN(
        FileDescriptor by_handle,
        BackingOpenByHandleAt(mount_fd, *handle, O_RDONLY | O_DIRECTORY));
    // The daemon writes its counters after it replies, so the open returns
    // before the file has the last LOOKUP. A FORGET does not come before the
    // descriptors are closed.
    // The daemon is single-threaded, so its counter writes come in request
    // order: a STATFS (never cached by the kernel) is the barrier after
    // which the file has every LOOKUP the open made, and no wait depends on
    // how many that was.
    ASSERT_THAT(BackingFstatfs(by_handle), IsOk());
    ASSERT_THAT(WaitForCounters(s, *restarted->mount, "ended.STATFS>=1"),
                IsOk());
    ASSERT_OK_AND_ASSIGN(lookups_after_open, CounterOf(s, "request.LOOKUP"));
    ASSERT_OK_AND_ASSIGN(nodes_with_fd_open, CounterOf(s, "lookup_nodes"));
    ASSERT_OK_AND_ASSIGN(root_with_fd_open, CounterOf(s, "root_lookups"));
  }
  // Fact 1: the kernel sent LOOKUPs to reconnect: the directory's own
  // (fuse_fh_to_dentry, "." of its nodeid) and its parent's (fuse_get_parent,
  // ".." of it, the root). The daemon holds a lookup of each.
  EXPECT_EQ(lookups_after_open, 2u);
  EXPECT_EQ(nodes_with_fd_open, 2u);
  // One of them is the root (nodeid 1): the ".." reply counted it.
  EXPECT_EQ(root_with_fd_open, 1u);

  ASSERT_THAT(WriteStringToFile(kDropCaches, kDropDentriesAndInodes), IsOk());
  // The directory's inode is evicted and forgotten; the root is not. Every
  // lookup the daemon still holds is the root's once d's FORGET is done, also
  // if the root were forgotten with it (0 is 0: the EXPECT_EQ below fails at
  // once instead of the wait hanging). The race left is a kernel that sends
  // the FORGETs one by one, d's first: forgets are not read in order with
  // requests (fs/fuse/dev.c, fuse_dev_do_read), so a root FORGET after d's
  // can arrive after this read.
  ASSERT_THAT(
      WaitForCounters(s, *restarted->mount, "lookup_nodes-0==root_lookups-0"),
      IsOk());
  // Fact 2: every descriptor is closed and the caches are dropped, and the
  // daemon still holds the root's lookup (root_lookups, its nodeid 1's count
  // in the daemon): a FORGET of nodeid 1 never came.
  ASSERT_OK_AND_ASSIGN(uint64_t nodes, CounterOf(s, "lookup_nodes"));
  EXPECT_EQ(nodes, 1u);
  ASSERT_OK_AND_ASSIGN(uint64_t root, CounterOf(s, "root_lookups"));
  EXPECT_EQ(root, 1u);
  ASSERT_THAT(restarted->mount->Unmount(), IsOk());
  // The unmount ends the lookup (DESTROY empties them).
  ASSERT_OK_AND_ASSIGN(nodes, CounterOf(s, "lookup_nodes"));
  EXPECT_EQ(nodes, 0u);
  ASSERT_OK_AND_ASSIGN(root, CounterOf(s, "root_lookups"));
  EXPECT_EQ(root, 0u);
}

TEST(KernelFactsFuseRootTest, WithNoHandleTheSameDropLeavesNoLookup) {
  ASSERT_OK_AND_ASSIGN(Scenario s, NewScenario("control"));
  ASSERT_OK_AND_ASSIGN(std::unique_ptr<Restarted> restarted,
                       RestartWithHandleOfD(s));
  ASSERT_THAT(ExpectFreshDaemon(s), IsOk());
  // The kernel reaches d by name: a LOOKUP of d in the root, which the kernel
  // already holds, with no LOOKUP of "..".
  ASSERT_THAT(BackingFstatat(DirFd::kCwd, absl::StrCat(s.spec.mountpoint, "/d"))
                  .status(),
              IsOk());
  {
    ASSERT_OK_AND_ASSIGN(
        FileDescriptor root_fd,
        BackingOpenat(DirFd::kCwd, s.spec.mountpoint, O_RDONLY | O_DIRECTORY));
    ASSERT_THAT(BackingFstatfs(root_fd), IsOk());
  }
  ASSERT_THAT(WaitForCounters(s, *restarted->mount, "ended.STATFS>=1"), IsOk());
  ASSERT_OK_AND_ASSIGN(uint64_t lookups, CounterOf(s, "request.LOOKUP"));
  EXPECT_EQ(lookups, 1u);
  ASSERT_OK_AND_ASSIGN(uint64_t nodes, CounterOf(s, "lookup_nodes"));
  EXPECT_EQ(nodes, 1u);
  ASSERT_THAT(WriteStringToFile(kDropCaches, kDropDentriesAndInodes), IsOk());
  ASSERT_THAT(
      WaitForCounters(s, *restarted->mount, "lookup_nodes-0==root_lookups-0"),
      IsOk());
  ASSERT_OK_AND_ASSIGN(uint64_t root, CounterOf(s, "root_lookups"));
  EXPECT_EQ(root, 0u);
  ASSERT_THAT(restarted->mount->Unmount(), IsOk());
}

// Closes the files and directories of a mount of `s`, then a STATFS (a request
// the kernel never caches, queued after the RELEASEs of the closes) is waited
// for: the counters file then has every RELEASE and RELEASEDIR of them, while
// fewer than max_background (12, dcfs sets none) RELEASEs are in flight.
absl::Status WaitForTheReleases(const Scenario &s, const DaemonMount &daemon) {
  // O_PATH: no OPENDIR, whose RELEASEDIR would come after the barrier.
  ASSIGN_OR_RETURN(
      FileDescriptor root,
      BackingOpenat(DirFd::kCwd, s.spec.mountpoint, O_PATH | O_DIRECTORY));
  RETURN_IF_ERROR(BackingFstatfs(root).status());
  return WaitForCounters(s, daemon, "ended.STATFS>=1");
}

absl::Status Open(std::string_view path, int flags) {
  // chosen: rw-r--r--, as a file a test creates for others to read.
  constexpr mode_t kMode = 0644;
  return BackingOpenat(DirFd::kCwd, path, flags, kMode).status();
}

// A file opened, one created and one that is gone from the backing (the
// daemon refuses its OPEN), and a directory opened: the daemon's RELEASE and
// RELEASEDIR counts are the OKs it replied to, no more. (A removed directory
// is still opened, from dcfs's cache: no refused OPENDIR is made here.)
// An OK the kernel then fails is unreached: fuse_finish_open's failure still
// sends a RELEASE, and needs a passthrough mix dcfs never makes (iomode.c);
// fuse_create_open drops an OK CREATE of no regular file or of nodeid 0 or 1
// with no RELEASE (fs/fuse/dir.c:fuse_create_open, Linux v7.3-rc7), and dcfs
// creates regular files.
TEST(KernelFactsFuseReleaseTest, OneReleaseForEachOkOpenAndNoneForARefusedOne) {
  ASSERT_OK_AND_ASSIGN(Scenario s, NewScenario("release"));
  std::string src = s.spec.source;
  std::string mnt = s.spec.mountpoint;
  ASSERT_THAT(WriteFile(absl::StrCat(src, "/f")), IsOk());
  ASSERT_THAT(WriteFile(absl::StrCat(src, "/gone")), IsOk());
  ASSERT_OK_AND_ASSIGN(std::unique_ptr<DaemonMount> mount,
                       StartDcfsMount(s.spec));
  ASSERT_THAT(ExpectFreshDaemon(s), IsOk());
  // The kernel knows the names, so the opens below reach the daemon.
  for (std::string_view name : {"f", "gone", "d"}) {
    ASSERT_THAT(
        BackingFstatat(DirFd::kCwd, absl::StrCat(mnt, "/", name)).status(),
        IsOk());
  }
  ASSERT_THAT(BackingUnlinkat(DirFd::kCwd, absl::StrCat(src, "/gone"), 0),
              IsOk());
  ASSERT_THAT(Open(absl::StrCat(mnt, "/f"), O_RDONLY), IsOk());
  // Before /new is made, which can get the inode number of /gone, and with it
  // the nodeid: the kernel then fails an open of /gone itself.
  EXPECT_THAT(Open(absl::StrCat(mnt, "/gone"), O_RDONLY), Not(IsOk()));
  ASSERT_THAT(Open(absl::StrCat(mnt, "/new"), O_WRONLY | O_CREAT | O_EXCL),
              IsOk());
  ASSERT_THAT(Open(absl::StrCat(mnt, "/d"), O_RDONLY | O_DIRECTORY), IsOk());
  ASSERT_THAT(WaitForTheReleases(s, *mount), IsOk());
  auto counter = [&s](std::string_view key) {
    absl::StatusOr<uint64_t> value = CounterOf(s, key);
    EXPECT_THAT(value, IsOk()) << key;
    return value.value_or(0);
  };
  // The refused ones were asked for (request.) and not granted (ok.).
  EXPECT_EQ(counter("request.OPEN"), 2u);
  EXPECT_EQ(counter("ok.OPEN"), 1u);
  EXPECT_EQ(counter("request.CREATE"), 1u);
  EXPECT_EQ(counter("ok.CREATE"), 1u);
  EXPECT_EQ(counter("request.OPENDIR"), 1u);
  EXPECT_EQ(counter("ok.OPENDIR"), 1u);
  EXPECT_EQ(counter("ended.RELEASE"),
            counter("ok.OPEN") + counter("ok.CREATE"));
  EXPECT_EQ(counter("ended.RELEASEDIR"), counter("ok.OPENDIR"));
  EXPECT_EQ(counter("ended.RELEASE"), 2u);
  EXPECT_EQ(counter("ended.RELEASEDIR"), 1u);
  ASSERT_THAT(mount->Unmount(), IsOk());
}

}  // namespace
}  // namespace dcfs
