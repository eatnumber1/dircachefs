// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
// open_by_handle_at(2) through dcfs gives what it gives natively after the
// handle's file is removed, renamed, or removed with its inode number reused:
// a handle reaches its object by nodeid and generation, not by name (plan
// 12.20, "Handle opens go by identity, not names"). The kernel evicts a
// removed file's inode at the unlink, so it asks dcfs (FUSE_LOOKUP of "." on
// the nodeid; fs/fuse/inode.c:fuse_get_dentry, Linux v7.3-rc7 and v6.12).
// A renamed one's, and a reused number's new file, it may still hold, where
// it checks the generation itself; those cases also run after dropping
// dentries and inodes, so that dcfs is asked.
#include <asm-generic/errno.h>
#include <fcntl.h>
#include <sys/stat.h>

#include <cerrno>
#include <cstddef>
#include <memory>
#include <ostream>
#include <string>
#include <string_view>

#include "absl/container/fixed_array.h"
#include "absl/functional/function_ref.h"
#include "absl/status/status.h"
#include "absl/status/status_macros.h"
#include "absl/status/status_matchers.h"
#include "absl/status/statusor.h"
#include "absl/strings/str_cat.h"
#include "bedrock/backing_syscalls.h"
#include "bedrock/fd.h"
#include "bedrock/status.h"
#include "bedrock/testonly/case_name.h"
#include "bedrock/testonly/files.h"
#include "bedrock/testonly/process.h"
#include "gmock/gmock.h"
#include "gtest/gtest.h"
#include "test/qemu/guest/daemon_costs.h"
#include "test/qemu/guest/dcfs_mount.h"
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
// chosen: a regular file's mode; any would do.
constexpr mode_t kFileMode = S_IFREG | 0644;

enum class Change {
  kRemoval,
  kRename,
  // The file removed, then a new one made that the backing filesystem gives
  // the same inode number (ext4 with a journal takes the lowest free bit of
  // the group, fs/ext4/ialloc.c:find_inode_bit, and skips none as recently
  // deleted: check_recently_deleted is for a filesystem without a journal),
  // and a generation drawn anew (get_random_u32 in
  // fs/ext4/ialloc.c:__ext4_new_inode).
  kInodeNumberReuse,
};

enum class KernelCaches { kKept, kDropped };

struct Case {
  Change change;
  KernelCaches caches;
};

// The case's own name, so that the cases share no file.
std::string CaseName(const Case &c) {
  return absl::StrCat("c", static_cast<int>(c.change), "k",
                      static_cast<int>(c.caches));
}

// What open_by_handle_at gave: its errno, 0 if it opened, and then whether
// the descriptor is the file the handle was taken of (its st_ino as seen at
// the handle's path before the change).
struct HandleOpen {
  int error = 0;
  bool same_object = false;
  friend bool operator==(const HandleOpen &, const HandleOpen &) = default;
  friend void PrintTo(const HandleOpen &open, std::ostream *os) {
    *os << "{error " << open.error << ", same object " << open.same_object
        << "}";
  }
};

// Where a case runs: the client's directory; the same one on the backing,
// where inode numbers are read; a descriptor on the filesystem of `dir`; and
// `freed`, which returns once the backing has freed a removed file's inode.
// Through dcfs that is at the kernel's FORGET of it: until then dcfs holds
// an O_PATH descriptor on it (DirCacheFS::HoldForRemoval), and the FORGET,
// queued when unlink(2) returns (fs/fuse/inode.c:fuse_evict_inode), may
// reach dcfs after the next request.
struct Where {
  std::string dir;
  std::string backing_dir;
  const FileDescriptor *mount_fd = nullptr;
  absl::FunctionRef<absl::Status()> freed;
};

absl::StatusOr<ino_t> InodeNumber(std::string_view path) {
  ASSIGN_OR_RETURN(struct stat st, BackingFstatat(DirFd::kCwd, path));
  return st.st_ino;
}

// Makes a file, takes its handle, makes `change`, maybe drops the kernel's
// caches, and opens the handle.
absl::StatusOr<HandleOpen> OpenByHandleAfter(Change change, KernelCaches caches,
                                             const Where &where) {
  std::string a = absl::StrCat(where.dir, "/a");
  RETURN_IF_ERROR(BackingMknodat(DirFd::kCwd, a, kFileMode, 0));
  ASSIGN_OR_RETURN(ino_t seen, InodeNumber(a));
  ASSIGN_OR_RETURN(ino_t on_backing,
                   InodeNumber(absl::StrCat(where.backing_dir, "/a")));
  absl::FixedArray<unsigned char> storage(sizeof(file_handle) +
                                          kMaxHandleBytes);
  auto *handle = reinterpret_cast<file_handle *>(storage.data());
  handle->handle_bytes = kMaxHandleBytes;
  int mount_id = 0;
  RETURN_IF_ERROR(BackingNameToHandleAt(DirFd::kCwd, a, *handle, mount_id));
  switch (change) {
    case Change::kRemoval:
      RETURN_IF_ERROR(BackingUnlinkat(DirFd::kCwd, a, 0));
      break;
    case Change::kRename:
      RETURN_IF_ERROR(BackingRenameat2(DirFd::kCwd, a, DirFd::kCwd,
                                       absl::StrCat(where.dir, "/c"), 0));
      break;
    case Change::kInodeNumberReuse: {
      RETURN_IF_ERROR(BackingUnlinkat(DirFd::kCwd, a, 0));
      RETURN_IF_ERROR(where.freed());
      std::string b = absl::StrCat(where.dir, "/b");
      RETURN_IF_ERROR(BackingMknodat(DirFd::kCwd, b, kFileMode, 0));
      ASSIGN_OR_RETURN(ino_t reused,
                       InodeNumber(absl::StrCat(where.backing_dir, "/b")));
      // The case is about a reused number: without one it shows nothing.
      if (reused != on_backing) {
        return absl::FailedPreconditionError(
            absl::StrCat(b, " has inode number ", reused, ", not ", on_backing,
                         " as a had"));
      }
      break;
    }
  }
  if (caches == KernelCaches::kDropped) {
    RETURN_IF_ERROR(WriteStringToFile(kDropCaches, kDropDentriesAndInodes));
  }
  absl::StatusOr<FileDescriptor> opened =
      BackingOpenByHandleAt(*where.mount_fd, *handle, O_RDONLY);
  if (!opened.ok()) return HandleOpen{.error = StatusToErrno(opened.status())};
  ASSIGN_OR_RETURN(struct stat st, BackingFstat(*opened));
  return HandleOpen{.error = 0, .same_object = st.st_ino == seen};
}

// What open_by_handle_at gives through a dcfs mount of a new source, in the
// case `c` named `name`.
absl::StatusOr<HandleOpen> ThroughDcfs(const Case &c, const std::string &name) {
  MountSpec spec{.source = absl::StrCat(TestTmp(), "/", name, "-src"),
                 .mountpoint = absl::StrCat("/mnt/", name),
                 .cache_db = absl::StrCat("/tmp/", name, "-cache/db")};
  RETURN_IF_ERROR(Mkdir(spec.source));
  RETURN_IF_ERROR(Mkdir(absl::StrCat(spec.source, "/d")));
  RETURN_IF_ERROR(Mkdir(spec.mountpoint));
  RETURN_IF_ERROR(Mkdir(absl::StrCat("/tmp/", name, "-cache")));
  std::string counters = absl::StrCat("/tmp/", name, "-counters");
  RETURN_IF_ERROR(CountInto(counters));
  ASSIGN_OR_RETURN(std::unique_ptr<DaemonMount> mount, StartDcfsMount(spec));
  // The daemon holds a lookup of d alone: the case's walks look up d and a,
  // and a's last FORGET has come (testutil waitcount waits with no timer,
  // and fails if the daemon dies).
  auto forgotten = [&]() -> absl::Status {
    ASSIGN_OR_RETURN(pid_t pid, mount->Running());
    return RunCommand({std::string(kTestutil), "waitcount", counters,
                       "lookup_nodes==1", "--", absl::StrCat(pid)});
  };
  HandleOpen opened;
  {
    ASSIGN_OR_RETURN(
        FileDescriptor mount_fd,
        BackingOpenat(DirFd::kCwd, spec.mountpoint, O_RDONLY | O_DIRECTORY));
    ASSIGN_OR_RETURN(
        opened,
        OpenByHandleAfter(c.change, c.caches,
                          {.dir = absl::StrCat(spec.mountpoint, "/d"),
                           .backing_dir = absl::StrCat(spec.source, "/d"),
                           .mount_fd = &mount_fd,
                           .freed = forgotten}));
  }
  RETURN_IF_ERROR(mount->Unmount());
  return opened;
}

// What it gives natively, on the disk the source is on too.
absl::StatusOr<HandleOpen> Natively(const Case &c, const std::string &name) {
  std::string dir = absl::StrCat(TestTmp(), "/", name, "-native");
  RETURN_IF_ERROR(Mkdir(dir));
  ASSIGN_OR_RETURN(
      FileDescriptor mount_fd,
      BackingOpenat(DirFd::kCwd, TestTmp(), O_RDONLY | O_DIRECTORY));
  return OpenByHandleAfter(
      c.change, c.caches,
      {.dir = dir, .backing_dir = dir, .mount_fd = &mount_fd, .freed = [] {
         return absl::OkStatus();
       }});
}

// Checks the case `c`: through dcfs as natively, and natively what the
// kernel promises (open_by_handle_at(2), ESTALE): a removed object's handle
// is stale, a renamed one's still opens it.
void Check(const Case &c) {
  std::string name = CaseName(c);
  absl::StatusOr<HandleOpen> natively = Natively(c, name);
  // Status, not ASSERT_OK_AND_ASSIGN: a failed check prints its message.
  ASSERT_THAT(natively.status(), IsOk());
  absl::StatusOr<HandleOpen> through_dcfs = ThroughDcfs(c, name);
  ASSERT_THAT(through_dcfs.status(), IsOk());
  EXPECT_EQ(*through_dcfs, *natively);
  HandleOpen expected = c.change == Change::kRename
                            ? HandleOpen{.error = 0, .same_object = true}
                            : HandleOpen{.error = ESTALE};
  EXPECT_EQ(*natively, expected);
}

struct ChangedObject {
  std::string_view name;
  Change change;
  KernelCaches caches;
};

class HandleOpenChangeTest : public testing::TestWithParam<ChangedObject> {};

// NOLINTNEXTLINE(misc-override-with-different-visibility): gtest macro code
TEST_P(HandleOpenChangeTest, OpensAsNatively) {
  Check({.change = GetParam().change, .caches = GetParam().caches});
}

// NOLINTNEXTLINE(modernize-type-traits): gtest macro expansion.
INSTANTIATE_TEST_SUITE_P(
    Cases, HandleOpenChangeTest,
    testing::Values(
        ChangedObject{"AfterARemoval", Change::kRemoval, KernelCaches::kKept},
        ChangedObject{"AfterARename", Change::kRename, KernelCaches::kKept},
        ChangedObject{"AfterARenameAndDroppedCaches", Change::kRename,
                      KernelCaches::kDropped},
        ChangedObject{"AfterAnInodeNumberReuse", Change::kInodeNumberReuse,
                      KernelCaches::kKept},
        ChangedObject{"AfterAnInodeNumberReuseAndDroppedCaches",
                      Change::kInodeNumberReuse, KernelCaches::kDropped}),
    bedrock::CaseName());

}  // namespace
}  // namespace dcfs
