// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
// A directory opened by file handle after a restart makes the kernel LOOKUP
// "." and ".." (the root, which it never forgets while mounted): the daemon
// holds one lookup, nodeid 1's, until the unmount, so a wait for `lookup_nodes`
// 0 hangs (fault_recover.sh, fault_freeze.sh; crash.sh with Main's next
// landing). Linux v7.3-rc7, fs/fuse/inode.c: fuse_get_dentry, fuse_get_parent,
// fuse_fill_super (d_make_root).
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
#include "dcfs/backing_syscalls.h"
#include "dcfs/fd.h"
#include "dcfs/testonly/assert_ok_and_assign.h"
#include "dcfs/testonly/files.h"
#include "dcfs/testonly/process.h"
#include "gmock/gmock.h"
#include "gtest/gtest.h"
#include "test/qemu/guest/guest.h"

namespace dcfs {
namespace {

using ::absl_testing::IsOk;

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
  ASSIGN_OR_RETURN(std::string text, testonly::ReadFileToString(s.counters));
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

// Waits, with no timer, until the daemon's counters file says `predicate`.
absl::Status WaitForCounters(const Scenario &s, std::string_view predicate) {
  return testonly::RunCommand({std::string(kTestutil), "waitcount", s.counters,
                               std::string(predicate)});
}

// A mount of `s`, d's handle taken, the daemon killed and a new one started
// over the same cache: every dentry the kernel had is gone with the old mount.
struct Restarted {
  absl::FixedArray<unsigned char> handle{sizeof(file_handle) + kMaxHandleBytes};
  std::unique_ptr<DcfsMount> mount;
};

absl::StatusOr<std::unique_ptr<Restarted>> RestartWithHandleOfD(
    const Scenario &s) {
  auto restarted = std::make_unique<Restarted>();
  ASSIGN_OR_RETURN(std::unique_ptr<DcfsMount> first, DcfsMount::Start(s.spec));
  auto *handle = reinterpret_cast<file_handle *>(restarted->handle.data());
  handle->handle_bytes = kMaxHandleBytes;
  int mount_id = 0;
  RETURN_IF_ERROR(backing::NameToHandleAt(
      DirFd::Cwd(), absl::StrCat(s.spec.mountpoint, "/d"), *handle, mount_id));
  RETURN_IF_ERROR(first->Crash());
  ASSIGN_OR_RETURN(restarted->mount, DcfsMount::Start(s.spec));
  return restarted;
}

// The daemon holds a lookup of no inode yet: nothing has asked it for one.
absl::Status ExpectFreshDaemon(const Scenario &s) {
  ASSIGN_OR_RETURN(uint64_t lookups, CounterOf(s, "request.LOOKUP"));
  ASSIGN_OR_RETURN(uint64_t nodes, CounterOf(s, "lookup_nodes"));
  if (lookups != 0 || nodes != 0) {
    return absl::FailedPreconditionError(
        absl::StrCat("a new daemon already has LOOKUP ", lookups,
                     " and lookup_nodes ", nodes));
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
    ASSERT_OK_AND_ASSIGN(FileDescriptor mount_fd,
                         backing::Openat(DirFd::Cwd(), s.spec.mountpoint,
                                         O_RDONLY | O_DIRECTORY));
    ASSERT_OK_AND_ASSIGN(
        FileDescriptor by_handle,
        backing::OpenByHandleAt(mount_fd, *handle, O_RDONLY | O_DIRECTORY));
    // The daemon writes its counters after it replies, so the open returns
    // before the file has the last LOOKUP. A FORGET does not come before the
    // descriptors are closed.
    // The daemon is single-threaded, so its counter writes come in request
    // order: a STATFS (never cached by the kernel) is the barrier after
    // which the file has every LOOKUP the open made, and no wait depends on
    // how many that was.
    ASSERT_THAT(backing::Fstatfs(by_handle), IsOk());
    ASSERT_THAT(WaitForCounters(s, "ended.STATFS>=1"), IsOk());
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

  ASSERT_THAT(testonly::WriteStringToFile(kDropCaches, kDropDentriesAndInodes),
              IsOk());
  // The directory's inode is evicted and forgotten; the root is not. Every
  // lookup the daemon still holds is the root's once d's FORGET is done, also
  // if the root were forgotten with it (0 is 0: the EXPECT_EQ below fails at
  // once instead of the wait hanging). The race left is a kernel that sends
  // the FORGETs one by one, d's first: forgets are not read in order with
  // requests (fs/fuse/dev.c, fuse_dev_do_read), so a root FORGET after d's
  // can arrive after this read.
  ASSERT_THAT(WaitForCounters(s, "lookup_nodes-0==root_lookups-0"), IsOk());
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
  ASSERT_THAT(
      backing::Fstatat(DirFd::Cwd(), absl::StrCat(s.spec.mountpoint, "/d"))
          .status(),
      IsOk());
  {
    ASSERT_OK_AND_ASSIGN(FileDescriptor root_fd,
                         backing::Openat(DirFd::Cwd(), s.spec.mountpoint,
                                         O_RDONLY | O_DIRECTORY));
    ASSERT_THAT(backing::Fstatfs(root_fd), IsOk());
  }
  ASSERT_THAT(WaitForCounters(s, "ended.STATFS>=1"), IsOk());
  ASSERT_OK_AND_ASSIGN(uint64_t lookups, CounterOf(s, "request.LOOKUP"));
  EXPECT_EQ(lookups, 1u);
  ASSERT_OK_AND_ASSIGN(uint64_t nodes, CounterOf(s, "lookup_nodes"));
  EXPECT_EQ(nodes, 1u);
  ASSERT_THAT(testonly::WriteStringToFile(kDropCaches, kDropDentriesAndInodes),
              IsOk());
  ASSERT_THAT(WaitForCounters(s, "lookup_nodes-0==root_lookups-0"), IsOk());
  ASSERT_OK_AND_ASSIGN(uint64_t root, CounterOf(s, "root_lookups"));
  EXPECT_EQ(root, 0u);
  ASSERT_THAT(restarted->mount->Unmount(), IsOk());
}

}  // namespace
}  // namespace dcfs
