// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
// The requests the kernel sends over /dev/fuse, as bytes, decoded by
// @fusewire//fusewire:fuse_wire (the server is fusewire/testonly/raw_fuse.h).
// Each test makes the syscalls that send some opcodes and checks that
// DecodeDeviceMessage gives back the fields the syscalls named. Linux
// v7.3-rc7, and v6.18 and v6.12 where a test says so.
#include <fcntl.h>
#include <linux/fs.h>
#include <linux/fuse.h>
#include <linux/xattr.h>
#include <sched.h>
#include <sys/poll.h>
#include <sys/stat.h>
#include <sys/sysmacros.h>
#include <sys/utsname.h>

#include <array>
#include <cerrno>
#include <cstddef>
#include <cstdint>
#include <cstdio>
#include <ctime>
#include <future>
#include <memory>
#include <optional>
#include <span>
#include <string>
#include <string_view>
#include <utility>
#include <variant>
#include <vector>

#include "absl/cleanup/cleanup.h"
#include "absl/container/btree_map.h"
#include "absl/status/status.h"
#include "absl/status/status_macros.h"
#include "absl/status/status_matchers.h"
#include "absl/status/statusor.h"
#include "absl/strings/match.h"
#include "absl/strings/str_cat.h"
#include "absl/strings/str_format.h"
#include "absl/strings/str_split.h"
#include "bedrock/backing_syscalls.h"
#include "bedrock/dirents.h"
#include "bedrock/fd.h"
#include "bedrock/ioctl_requests.h"  // IWYU pragma: keep
#include "bedrock/span_of.h"
#include "bedrock/status.h"
#include "bedrock/syscalls.h"
#include "bedrock/syscalls_process.h"
#include "bedrock/testonly/assert_ok_and_assign.h"
#include "bedrock/testonly/files.h"
#include "dcfs/testonly/fuse_init_offers.h"
#include "fusewire/fuse_wire.h"
#include "fusewire/testonly/observed.h"
#include "fusewire/testonly/raw_fuse.h"
#include "gmock/gmock.h"
#include "gtest/gtest.h"

namespace dcfs {
namespace {

using ::absl_testing::IsOk;
using ::absl_testing::IsOkAndHolds;
using ::absl_testing::StatusIs;
using ::testing::ElementsAre;
using ::testing::IsEmpty;
using ::testing::Not;
using ::testing::Pair;

// The modes the tests ask for, and the values they set.
constexpr mode_t kMknodMode = 0640;
// A mode the umask changes: the kernel masks it itself (fs/fuse/dir.c:
// fuse_mkdir, `mode &= ~current_umask()` unless FUSE_DONT_MASK is granted,
// which this server never does), and sends the umask too.
constexpr mode_t kMkdirAsked = 0770;
constexpr mode_t kMkdirSent = 0750;
constexpr mode_t kPrivateMode = 0600;
constexpr mode_t kUmask = 022;
// The sizes the tests read, write and name: bytes of a pread and the length a
// file is truncated to, the buffer of a getxattr and a readlink, and
// sizeof(struct fsxattr), which FS_IOC_FSGETXATTR copies out.
constexpr size_t kSmall = 100;
constexpr size_t kXattrBuffer = 16;
constexpr size_t kLinkBuffer = 8;
constexpr uint32_t kFsxattrSize = 28;
// The values of the times and ids a test sets.
constexpr time_t kAtimeSeconds = 1700000000;
constexpr int64_t kAtimeNanoseconds = 5;
constexpr time_t kMtimeSeconds = 1700000001;
constexpr int64_t kMtimeNanoseconds = 7;
constexpr uint32_t kNewUid = 5;
constexpr uint32_t kNewGid = 6;
// 1:3 is /dev/null's number (Documentation/admin-guide/devices.txt), as the
// kernel encodes it: (major << 8) | minor, include/linux/kdev_t.h:
// new_encode_dev.
constexpr uint32_t kNullMajor = 1;
constexpr uint32_t kNullMinor = 3;
constexpr uint32_t kNullDevice = 0x103;
// RENAME_NOREPLACE, include/uapi/linux/fs.h.
constexpr unsigned int kRenameNoreplace = 1;
// MAY_EXEC, which is what chdir asks of a directory.
constexpr uint32_t kMayExec = 1;

// "major.minor" of a uname release such as 6.12.122.
std::string SeriesOf(std::string_view release) {
  std::vector<std::string_view> parts =
      absl::StrSplit(release, absl::MaxSplits(absl::ByAnyChar(".-"), 2));
  return parts.size() < 2 ? std::string(release)
                          : absl::StrCat(parts[0], ".", parts[1]);
}

// The header names the calling thread (its id, not the process's:
// pid_nr_ns(task_pid(current)) in fs/fuse/req.c:fuse_fill_creds at Linux
// v7.3-rc7, fs/fuse/dev.c at v6.12), and its owner.
void ExpectCaller(const RequestHeader &header, pid_t thread) {
  EXPECT_EQ(header.uid, 0u);
  EXPECT_EQ(header.gid, 0u);
  EXPECT_EQ(header.pid, static_cast<uint32_t>(thread));
  EXPECT_NE(header.unique, 0u);
}

// ---------------------------------------------------------------------------
// INIT, DESTROY and the requests on a file
// ---------------------------------------------------------------------------

TEST(KernelFactsFuseRequestsTest, InitIsDecodedAndNoDestroyIsSent) {
  ASSERT_OK_AND_ASSIGN(std::unique_ptr<RawFuse> fuse,
                       RawFuse::Mount("init_destroy", {}));
  ASSERT_THAT(fuse->Serve([&] { return Barrier(*fuse); }), IsOk());
  ASSERT_THAT(fuse->Unmount(), IsOk());
  std::vector<DecodedRequest> all = fuse->Decoded();
  ASSERT_FALSE(all.empty());

  // The first request is the mount's INIT, with what the kernel offers
  // (kernel_facts_fuse_init_test pins that for each kernel; the decoder must
  // read the same flags out of the bytes, flags2 included).
  const auto *init = std::get_if<InitRequest>(&all.front().body);
  ASSERT_NE(init, nullptr);
  EXPECT_EQ(all.front().header.opcode, FUSE_INIT);
  ASSERT_OK_AND_ASSIGN(struct utsname uts, syscalls::uname());
  std::optional<InitOfferFacts> recorded =
      RecordedInitOffer(SeriesOf(uts.release));
  if (!recorded.has_value()) FAIL() << uts.release;
  InitOfferFacts expected = *recorded;
  EXPECT_EQ(init->offer.major, uint32_t{FUSE_KERNEL_VERSION});
  EXPECT_EQ(init->offer.minor, expected.minor);
  EXPECT_EQ(init->offer.max_readahead, expected.max_readahead);
  EXPECT_EQ(init->offer.flags, expected.flags);
  // The oldest kernel tested (6.12) is the least dcfs speaks with.
  EXPECT_GE(init->offer.minor, kMinor612);

  // An unmount of a "fuse" mount sends no DESTROY: the kernel sends it only
  // for a "fuseblk" mount, where fuse_fs_context sets `destroy`
  // (fs/fuse/inode.c:fuse_init_fs_context and fuse_conn_destroy, Linux
  // v7.3-rc7 and v6.12). The end of the connection is the device's read
  // failing with ENODEV, which libfuse turns into its destroy op; a server of
  // its own must do the same.
  for (const DecodedRequest &request : all) {
    EXPECT_NE(request.header.opcode, uint32_t{FUSE_DESTROY});
  }
}

TEST(KernelFactsFuseRequestsTest, TheRequestsOfAFileAreDecodedAsSent) {
  ASSERT_OK_AND_ASSIGN(std::unique_ptr<RawFuse> fuse,
                       RawFuse::Mount("file_requests", {}));
  std::string file = fuse->In("f");
  constexpr std::string_view kWritten = "hello";
  constexpr uint64_t kWriteAt = 8;
  constexpr off_t kTruncateTo = kSmall;
  struct timespec times[2] = {
      {.tv_sec = kAtimeSeconds, .tv_nsec = kAtimeNanoseconds},
      {.tv_sec = kMtimeSeconds, .tv_nsec = kMtimeNanoseconds}};
  std::array<char, kSmall> buffer = {};
  ASSERT_OK_AND_ASSIGN(
      FileDescriptor fd, fuse->Serve([&]() -> absl::StatusOr<FileDescriptor> {
        RETURN_IF_ERROR(BackingFstatat(DirFd::kCwd, file).status());
        ASSIGN_OR_RETURN(FileDescriptor opened,
                         BackingOpenat(DirFd::kCwd, file, O_RDWR));
        RETURN_IF_ERROR(Barrier(*fuse));
        return opened;
      }));
  // Each Serve runs its action on a thread of its own: this one made the
  // LOOKUP.
  pid_t lookup_thread = fuse->caller_thread();

  // fstat of an open file asks no differently from a path's: fs/fuse/dir.c:
  // fuse_getattr passes no file to fuse_update_get_attr, so no GETATTR of
  // the slice has FUSE_GETATTR_FH.
  size_t before_fstat = fuse->LogSize();
  ASSERT_THAT(fuse->Serve([&]() -> absl::Status {
    RETURN_IF_ERROR(BackingFstat(fd).status());
    return Barrier(*fuse);
  }),
              IsOk());
  std::vector<std::pair<RequestHeader, GetattrRequest>> fstat_getattrs =
      FindAll<GetattrRequest>(fuse->Decoded(before_fstat));
  EXPECT_FALSE(fstat_getattrs.empty()) << "fstat sent no GETATTR";
  for (const auto &[header, getattr] : fstat_getattrs) {
    EXPECT_EQ(header.nodeid, kFile);
    EXPECT_FALSE(getattr.fh.has_value());
  }

  // A GETATTR with a handle is what fuse_update_attributes sends for a read
  // that ends past the size the kernel knows (fs/fuse/file.c:
  // fuse_file_read_iter), which a read at the end of the file is: every
  // GETATTR of this slice has FUSE_GETATTR_FH and the file's handle.
  size_t before_read_at_end = fuse->LogSize();
  ASSERT_THAT(fuse->Serve([&]() -> absl::Status {
    RETURN_IF_ERROR(
        BackingPread(fd, buffer.data(), buffer.size(), kFileSize).status());
    return Barrier(*fuse);
  }),
              IsOk());
  std::vector<std::pair<RequestHeader, GetattrRequest>> end_getattrs =
      FindAll<GetattrRequest>(fuse->Decoded(before_read_at_end));
  EXPECT_FALSE(end_getattrs.empty()) << "a read at the end sent no GETATTR";
  for (const auto &[header, getattr] : end_getattrs) {
    EXPECT_EQ(header.opcode, uint32_t{FUSE_GETATTR});
    EXPECT_EQ(header.nodeid, kFile);
    EXPECT_THAT(getattr.fh, ::testing::Optional(kFileHandle + kFile));
  }

  ASSERT_THAT(fuse->Serve([&]() -> absl::Status {
    {
      // Closed at the end of the block, which the server answers.
      FileDescriptor owned = std::move(fd);
      RETURN_IF_ERROR(
          BackingPread(owned, buffer.data(), buffer.size(), 0).status());
      RETURN_IF_ERROR(
          BackingPwrite(owned, kWritten.data(), kWritten.size(), kWriteAt)
              .status());
      RETURN_IF_ERROR(BackingFsync(owned));
      RETURN_IF_ERROR(BackingFdatasync(owned));
      RETURN_IF_ERROR(BackingFallocate(owned, 0, 0, kFusePage));
      RETURN_IF_ERROR(BackingLseek(owned, 0, kSeekData).status());
      RETURN_IF_ERROR(BackingFtruncate(owned, kTruncateTo));
    }
    RETURN_IF_ERROR(BackingFchmodat(DirFd::kCwd, file, kPrivateMode, 0));
    RETURN_IF_ERROR(BackingUtimensat(DirFd::kCwd, file, times, 0));
    RETURN_IF_ERROR(BackingFchownat(DirFd::kCwd, file, kNewUid, kNewGid, 0));
    return Barrier(*fuse);
  }),
              IsOk());
  std::vector<DecodedRequest> all = fuse->Decoded();

  auto [lookup_header, lookup] = Find<LookupRequest>(
      all, "LOOKUP f", [](const RequestHeader &, const LookupRequest &r) {
        return r.name == "f";
      });
  ExpectCaller(lookup_header, lookup_thread);
  EXPECT_EQ(lookup_header.opcode, uint32_t{FUSE_LOOKUP});
  EXPECT_EQ(lookup_header.nodeid, kRoot);

  auto [open_header, open] = Find<OpenRequest>(all, "OPEN");
  EXPECT_EQ(open_header.nodeid, kFile);
  EXPECT_EQ(open.flags & O_ACCMODE, uint32_t{O_RDWR});

  auto [read_header, read] = Find<ReadRequest>(all, "READ");
  EXPECT_EQ(read_header.nodeid, kFile);
  EXPECT_EQ(read.fh, kFileHandle + kFile);
  EXPECT_EQ(read.offset, 0u);
  EXPECT_GE(read.size, kSmall);
  EXPECT_EQ(read.flags & O_ACCMODE, uint32_t{O_RDWR});

  auto [write_header, write] = Find<WriteRequest>(all, "WRITE");
  EXPECT_EQ(write_header.nodeid, kFile);
  EXPECT_EQ(write.fh, kFileHandle + kFile);
  EXPECT_EQ(write.offset, kWriteAt);
  EXPECT_EQ(std::string_view(write.data.data(), write.data.size()), kWritten);
  EXPECT_FALSE(write.cache);
  EXPECT_EQ(write.flags & O_ACCMODE, uint32_t{O_RDWR});

  auto [fsync_header, fsync] = Find<FsyncRequest>(
      all, "FSYNC",
      [](const RequestHeader &, const FsyncRequest &r) { return !r.datasync; });
  EXPECT_EQ(fsync.fh, kFileHandle + kFile);
  auto [fdatasync_header, fdatasync] = Find<FsyncRequest>(
      all, "FSYNC of the data",
      [](const RequestHeader &, const FsyncRequest &r) { return r.datasync; });
  EXPECT_EQ(fdatasync.fh, kFileHandle + kFile);

  auto [fallocate_header, fallocate] = Find<FallocateRequest>(all, "FALLOCATE");
  EXPECT_EQ(fallocate.fh, kFileHandle + kFile);
  EXPECT_EQ(fallocate.offset, 0u);
  EXPECT_EQ(fallocate.length, kFusePage);
  EXPECT_EQ(fallocate.mode, 0u);

  auto [lseek_header, lseek] = Find<LseekRequest>(all, "LSEEK");
  EXPECT_EQ(lseek.fh, kFileHandle + kFile);
  EXPECT_EQ(lseek.offset, 0);
  EXPECT_EQ(lseek.whence, uint32_t{kSeekData});

  auto [truncate_header, truncate] =
      Find<SetattrRequest>(all, "SETATTR of the size",
                           [](const RequestHeader &, const SetattrRequest &r) {
                             return r.changes.size;
                           });
  EXPECT_EQ(truncate_header.nodeid, kFile);
  EXPECT_EQ(truncate.size, static_cast<uint64_t>(kTruncateTo));
  EXPECT_THAT(truncate.fh, ::testing::Optional(kFileHandle + kFile));

  auto [chmod_header, chmod] =
      Find<SetattrRequest>(all, "SETATTR of the mode",
                           [](const RequestHeader &, const SetattrRequest &r) {
                             return r.changes.mode;
                           });
  EXPECT_EQ(chmod.mode & kPermissionBits, uint32_t{kPrivateMode});
  EXPECT_FALSE(chmod.fh.has_value());

  auto [utimes_header, utimes] =
      Find<SetattrRequest>(all, "SETATTR of the times",
                           [](const RequestHeader &, const SetattrRequest &r) {
                             return r.changes.atime;
                           });
  EXPECT_TRUE(utimes.changes.mtime);
  EXPECT_FALSE(utimes.changes.atime_now);
  EXPECT_FALSE(utimes.changes.mtime_now);
  EXPECT_EQ(utimes.atime, uint64_t{kAtimeSeconds});
  EXPECT_EQ(utimes.atimensec, uint32_t{kAtimeNanoseconds});
  EXPECT_EQ(utimes.mtime, uint64_t{kMtimeSeconds});
  EXPECT_EQ(utimes.mtimensec, uint32_t{kMtimeNanoseconds});

  auto [chown_header, chown] =
      Find<SetattrRequest>(all, "SETATTR of the owner",
                           [](const RequestHeader &, const SetattrRequest &r) {
                             return r.changes.uid;
                           });
  EXPECT_TRUE(chown.changes.gid);
  EXPECT_EQ(chown.uid, kNewUid);
  EXPECT_EQ(chown.gid, uint32_t{kNewGid});

  auto [flush_header, flush] = Find<FlushRequest>(all, "FLUSH");
  EXPECT_EQ(flush_header.nodeid, kFile);
  EXPECT_EQ(flush.fh, kFileHandle + kFile);
  auto [release_header, release] = Find<ReleaseRequest>(all, "RELEASE");
  EXPECT_EQ(release_header.nodeid, kFile);
  EXPECT_EQ(release.fh, kFileHandle + kFile);
  EXPECT_EQ(release.flags & O_ACCMODE, uint32_t{O_RDWR});
  EXPECT_FALSE(release.flock_unlock);

  auto [statfs_header, statfs] = Find<StatfsRequest>(all, "STATFS");
  EXPECT_EQ(statfs_header.nodeid, kRoot);
}

// ---------------------------------------------------------------------------
// The requests that make or change names
// ---------------------------------------------------------------------------

// A server that grants FUSE_CACHE_SYMLINKS is asked for a symlink's target
// once, and then the kernel answers from its page cache; one that doesn't is
// asked by each readlink(2), and once for each symlink that a walk follows
// (fs/fuse/dir.c:fuse_get_link). What only looks at a symlink asks for no
// target.
TEST(KernelFactsFuseRequestsTest, ATargetIsAskedForAgainUnlessKept) {
  for (bool keeps : {false, true}) {
    SCOPED_TRACE(keeps);
    ASSERT_OK_AND_ASSIGN(
        std::unique_ptr<RawFuse> fuse,
        RawFuse::Mount(absl::StrCat("symlinks_", keeps),
                       {.dcfs_policy = true, .cache_symlinks = keeps}));
    // How many targets the kernel asks for while `action` runs.
    auto asked = [&](auto action) -> absl::StatusOr<size_t> {
      size_t before = fuse->LogSize();
      RETURN_IF_ERROR(fuse->Serve([&]() -> absl::Status {
        RETURN_IF_ERROR(action());
        return Barrier(*fuse);
      }));
      return FindAll<ReadlinkRequest>(fuse->Decoded(before)).size();
    };
    auto look = [&]() -> absl::Status {
      RETURN_IF_ERROR(
          BackingFstatat(DirFd::kCwd, fuse->In("l"), AT_SYMLINK_NOFOLLOW)
              .status());
      return BackingOpenat(DirFd::kCwd, fuse->In("l"), O_PATH | O_NOFOLLOW)
          .status();
    };
    auto read = [&]() -> absl::Status {
      std::array<char, kLinkBuffer> target = {};
      return BackingReadlinkat(DirFd::kCwd, fuse->In("l"), target.data(),
                               target.size())
          .status();
    };
    // Through two symlinks: one to the directory, and one in it to a name that
    // isn't there.
    auto walk = [&]() -> absl::Status {
      EXPECT_EQ(
          StatusToErrno(BackingFstatat(DirFd::kCwd, fuse->In("to_d/to_none"), 0)
                            .status()),
          ENOENT);
      return absl::OkStatus();
    };
    ASSERT_THAT(
        asked([&]() -> absl::Status {
          RETURN_IF_ERROR(BackingSymlinkat("d", DirFd::kCwd, fuse->In("to_d")));
          return BackingSymlinkat("none", DirFd::kCwd, fuse->In("d/to_none"));
        }),
        IsOkAndHolds(0));
    EXPECT_THAT(asked(look), IsOkAndHolds(0));
    EXPECT_THAT(asked(read), IsOkAndHolds(1));
    EXPECT_THAT(asked(read), IsOkAndHolds(keeps ? 0 : 1));
    EXPECT_THAT(asked(look), IsOkAndHolds(0));
    EXPECT_THAT(asked(walk), IsOkAndHolds(2));
    EXPECT_THAT(asked(walk), IsOkAndHolds(keeps ? 0 : 2));
  }
}

// The OPEN of an execve(2) carries the kernel's own flag for it
// (include/linux/fs.h:__FMODE_EXEC), which an open(2) that asks for it does not
// (fs/open.c:build_open_how).
TEST(KernelFactsFuseRequestsTest, OnlyTheOpenOfAnExecSaysThatItIsOne) {
  constexpr int kForExec = 1 << 5;
  ASSERT_OK_AND_ASSIGN(std::unique_ptr<RawFuse> fuse,
                       RawFuse::Mount("exec_open", {}));
  std::string file = fuse->In("f");
  size_t before = fuse->LogSize();
  // The file is no program: the execve fails once it has read it.
  EXPECT_THAT(fuse->Serve([&]() -> absl::Status {
    RETURN_IF_ERROR(BackingFchmodat(DirFd::kCwd, file, kDirMode, 0));
    RETURN_IF_ERROR(
        BackingOpenat(DirFd::kCwd, file, O_RDONLY | kForExec).status());
    std::vector<std::string> argv = {file};
    EXPECT_EQ(StatusToErrno(syscalls::execve(file, argv, {})), ENOEXEC);
    return Barrier(*fuse);
  }),
              IsOk());
  std::vector<bool> for_exec;
  for (const auto &[header, open] :
       FindAll<OpenRequest>(fuse->Decoded(before))) {
    for_exec.push_back((open.flags & kForExec) != 0);
  }
  EXPECT_THAT(for_exec, testing::ElementsAre(false, true));
}

TEST(KernelFactsFuseRequestsTest, TheRequestsOnNamesAreDecodedAsSent) {
  ASSERT_OK_AND_ASSIGN(std::unique_ptr<RawFuse> fuse,
                       RawFuse::Mount("name_requests", {}));
  // The process's umask is the test's to set and give back.
  mode_t previous_umask = syscalls::umask(kUmask);
  absl::Cleanup restore_umask = [previous_umask] {
    syscalls::umask(previous_umask);
  };
  std::array<char, kLinkBuffer> target_buffer = {};
  ASSERT_THAT(fuse->Serve([&]() -> absl::Status {
    RETURN_IF_ERROR(BackingMknodat(DirFd::kCwd, fuse->In("n1"),
                                   S_IFCHR | kMknodMode,
                                   makedev(kNullMajor, kNullMinor)));
    RETURN_IF_ERROR(BackingMkdirat(DirFd::kCwd, fuse->In("dd"), kMkdirAsked));
    RETURN_IF_ERROR(BackingSymlinkat("tt", DirFd::kCwd, fuse->In("ln")));
    RETURN_IF_ERROR(BackingLinkat(DirFd::kCwd, fuse->In("f"), DirFd::kCwd,
                                  fuse->In("h"), 0));
    RETURN_IF_ERROR(BackingRenameat2(DirFd::kCwd, fuse->In("n1"), DirFd::kCwd,
                                     fuse->In("n2"), 0));
    RETURN_IF_ERROR(BackingRenameat2(DirFd::kCwd, fuse->In("n2"), DirFd::kCwd,
                                     fuse->In("n3"), kRenameNoreplace));
    RETURN_IF_ERROR(BackingReadlinkat(DirFd::kCwd, fuse->In("l"),
                                      target_buffer.data(),
                                      target_buffer.size())
                        .status());
    RETURN_IF_ERROR(BackingUnlinkat(DirFd::kCwd, fuse->In("n3"), 0));
    RETURN_IF_ERROR(BackingUnlinkat(DirFd::kCwd, fuse->In("dd"), AT_REMOVEDIR));
    {
      ASSIGN_OR_RETURN(FileDescriptor created,
                       BackingOpenat(DirFd::kCwd, fuse->In("c1"),
                                     O_WRONLY | O_CREAT | O_EXCL, kFileMode));
    }
    {
      ASSIGN_OR_RETURN(FileDescriptor unnamed,
                       BackingOpenat(DirFd::kCwd, fuse->mountpoint(),
                                     O_TMPFILE | O_RDWR, kPrivateMode));
    }
    // chdir asks for permission to search the directory: ACCESS. The
    // working directory is given back.
    ASSIGN_OR_RETURN(std::string working_directory, syscalls::getcwd());
    RETURN_IF_ERROR(syscalls::chdir(fuse->In("d")));
    RETURN_IF_ERROR(syscalls::chdir(working_directory));
    return Barrier(*fuse);
  }),
              IsOk());
  std::vector<DecodedRequest> all = fuse->Decoded();

  auto [mknod_header, mknod] = Find<MknodRequest>(all, "MKNOD");
  ExpectCaller(mknod_header, fuse->caller_thread());
  EXPECT_EQ(mknod_header.nodeid, kRoot);
  EXPECT_EQ(mknod.name, "n1");
  EXPECT_EQ(mknod.mode, uint32_t{S_IFCHR | kMknodMode});
  EXPECT_EQ(mknod.rdev, kNullDevice);
  EXPECT_EQ(mknod.umask, uint32_t{kUmask});

  auto [mkdir_header, mkdir] = Find<MkdirRequest>(all, "MKDIR");
  EXPECT_EQ(mkdir_header.nodeid, kRoot);
  EXPECT_EQ(mkdir.name, "dd");
  EXPECT_EQ(mkdir.mode & kPermissionBits, uint32_t{kMkdirSent});
  EXPECT_EQ(mkdir.umask, uint32_t{kUmask});

  auto [symlink_header, symlink] = Find<SymlinkRequest>(all, "SYMLINK");
  EXPECT_EQ(symlink_header.nodeid, kRoot);
  EXPECT_EQ(symlink.name, "ln");
  EXPECT_EQ(symlink.target, "tt");

  auto [link_header, link] = Find<LinkRequest>(all, "LINK");
  EXPECT_EQ(link_header.nodeid, kRoot);
  EXPECT_EQ(link.oldnodeid, kFile);
  EXPECT_EQ(link.newname, "h");

  // A rename with no flags is RENAME, with flags RENAME2
  // (fs/fuse/dir.c:fuse_rename2).
  auto [rename_header, rename] = Find<RenameRequest>(
      all, "RENAME", [](const RequestHeader &h, const RenameRequest &) {
        return h.opcode == FUSE_RENAME;
      });
  EXPECT_EQ(rename_header.nodeid, kRoot);
  EXPECT_EQ(rename.newdir, kRoot);
  EXPECT_EQ(rename.flags, 0u);
  EXPECT_EQ(rename.oldname, "n1");
  EXPECT_EQ(rename.newname, "n2");
  auto [rename2_header, rename2] = Find<RenameRequest>(
      all, "RENAME2", [](const RequestHeader &h, const RenameRequest &) {
        return h.opcode == FUSE_RENAME2;
      });
  EXPECT_EQ(rename2.flags, kRenameNoreplace);
  EXPECT_EQ(rename2.oldname, "n2");
  EXPECT_EQ(rename2.newname, "n3");

  auto [readlink_header, readlink] = Find<ReadlinkRequest>(all, "READLINK");
  EXPECT_EQ(readlink_header.nodeid, kLink);

  auto [unlink_header, unlink] = Find<UnlinkRequest>(all, "UNLINK");
  EXPECT_EQ(unlink_header.nodeid, kRoot);
  EXPECT_EQ(unlink.name, "n3");
  auto [rmdir_header, rmdir] = Find<RmdirRequest>(all, "RMDIR");
  EXPECT_EQ(rmdir.name, "dd");

  auto [create_header, create] = Find<CreateRequest>(all, "CREATE");
  EXPECT_EQ(create_header.nodeid, kRoot);
  EXPECT_EQ(create.name, "c1");
  EXPECT_EQ(create.flags & O_ACCMODE, uint32_t{O_WRONLY});
  EXPECT_EQ(create.mode & kPermissionBits, uint32_t{kFileMode});
  EXPECT_EQ(create.umask, uint32_t{kUmask});

  auto [tmpfile_header, tmpfile] = Find<TmpfileRequest>(all, "TMPFILE");
  EXPECT_EQ(tmpfile_header.nodeid, kRoot);
  EXPECT_EQ(tmpfile.flags & O_ACCMODE, uint32_t{O_RDWR});
  EXPECT_EQ(tmpfile.mode & kPermissionBits, uint32_t{kPrivateMode});
  EXPECT_TRUE(S_ISREG(tmpfile.mode));
  EXPECT_EQ(tmpfile.umask, uint32_t{kUmask});

  auto [access_header, access] = Find<AccessRequest>(all, "ACCESS");
  EXPECT_EQ(access_header.nodeid, kDir);
  EXPECT_EQ(access.mask, kMayExec);
}

// An O_TMPFILE file can get its first name with no open left that the server
// knows: an O_PATH open of /proc/self/fd/N sends no OPEN (fs/open.c:
// do_dentry_open returns before ->open), and the link of it is a LINK alone.
TEST(KernelFactsFuseRequestsTest, ATmpfileIsLinkedByAnOpenTheServerNeverSaw) {
  ASSERT_OK_AND_ASSIGN(auto fuse, RawFuse::Mount("tmpfile_link", {}));
  EXPECT_THAT(fuse->Serve([&]() -> absl::Status {
    ASSIGN_OR_RETURN(FileDescriptor file,
                     BackingOpenat(DirFd::kCwd, fuse->mountpoint(),
                                   O_TMPFILE | O_RDWR, kPrivateMode));
    ASSIGN_OR_RETURN(FileDescriptor path,
                     BackingOpenat(DirFd::kCwd, ProcFdPath(file), O_PATH));
    RETURN_IF_ERROR(file.Close());
    // The RELEASE is read before the link is asked for.
    RETURN_IF_ERROR(Barrier(*fuse));
    RETURN_IF_ERROR(BackingLinkat(DirFd::kCwd, ProcFdPath(path), DirFd::kCwd,
                                  fuse->In("named"), AT_SYMLINK_FOLLOW));
    return Barrier(*fuse);
  }),
              IsOk());
  std::vector<DecodedRequest> all = fuse->Decoded();
  EXPECT_THAT(FindAll<OpenRequest>(all), IsEmpty());
  EXPECT_EQ(FindAll<ReleaseRequest>(all).size(), 1u);
  EXPECT_EQ(Find<LinkRequest>(all, "LINK").second.newname, "named");
}

// ---------------------------------------------------------------------------
// Directories
// ---------------------------------------------------------------------------

// What a directory's reads send, with and without FUSE_DO_READDIRPLUS.
absl::Status ReadADirectory(RawFuse &fuse) {
  {
    ASSIGN_OR_RETURN(
        FileDescriptor dir,
        BackingOpenat(DirFd::kCwd, fuse.In("d"), O_RDONLY | O_DIRECTORY));
    std::array<char, kFusePage> buffer = {};
    while (true) {
      ASSIGN_OR_RETURN(auto n,
                       BackingGetdents64(dir, buffer.data(), buffer.size()));
      if (n == 0) break;
    }
    RETURN_IF_ERROR(BackingFsync(dir));
  }
  return Barrier(fuse);
}

TEST(KernelFactsFuseRequestsTest, ADirectoryIsReadByReaddir) {
  ASSERT_OK_AND_ASSIGN(std::unique_ptr<RawFuse> fuse,
                       RawFuse::Mount("readdir", {}));
  ASSERT_THAT(fuse->Serve([&] { return ReadADirectory(*fuse); }), IsOk());
  std::vector<DecodedRequest> all = fuse->Decoded();
  EXPECT_TRUE(FindAll<ReaddirplusRequest>(all).empty());

  auto [open_header, open] = Find<OpendirRequest>(all, "OPENDIR");
  EXPECT_EQ(open_header.nodeid, kDir);
  EXPECT_EQ(open.flags & O_ACCMODE, uint32_t{O_RDONLY});
  std::vector<std::pair<RequestHeader, ReaddirRequest>> reads =
      FindAll<ReaddirRequest>(all);
  ASSERT_GE(reads.size(), 2u);
  EXPECT_EQ(reads.front().first.nodeid, kDir);
  EXPECT_EQ(reads.front().second.fh, kDirHandle + kDir);
  EXPECT_EQ(reads.front().second.offset, 0u);
  EXPECT_GT(reads.front().second.size, 0u);
  // The second asks from where the first reply's last entry ended.
  EXPECT_EQ(reads[1].second.offset, 2u);
  auto [fsync_header, fsync] = Find<FsyncdirRequest>(all, "FSYNCDIR");
  EXPECT_EQ(fsync.fh, kDirHandle + kDir);
  EXPECT_FALSE(fsync.datasync);
  auto [release_header, release] = Find<ReleasedirRequest>(all, "RELEASEDIR");
  EXPECT_EQ(release_header.nodeid, kDir);
  EXPECT_EQ(release.fh, kDirHandle + kDir);
}

TEST(KernelFactsFuseRequestsTest, ADirectoryIsReadByReaddirplusWhenGranted) {
  ASSERT_OK_AND_ASSIGN(std::unique_ptr<RawFuse> fuse,
                       RawFuse::Mount("readdirplus", {.readdirplus = true}));
  ASSERT_THAT(fuse->Serve([&] { return ReadADirectory(*fuse); }), IsOk());
  std::vector<DecodedRequest> all = fuse->Decoded();
  EXPECT_TRUE(FindAll<ReaddirRequest>(all).empty());

  std::vector<std::pair<RequestHeader, ReaddirplusRequest>> reads =
      FindAll<ReaddirplusRequest>(all);
  ASSERT_GE(reads.size(), 2u);
  EXPECT_EQ(reads.front().first.nodeid, kDir);
  EXPECT_EQ(reads.front().second.fh, kDirHandle + kDir);
  EXPECT_EQ(reads.front().second.offset, 0u);
  EXPECT_GT(reads.front().second.size, 0u);
  EXPECT_EQ(reads[1].second.offset, 2u);
}

// The size of one record of a name of one byte: 19 bytes before the name, its
// NUL, rounded up to 8 (fs/readdir.c:filldir64).
constexpr size_t kOneByteNameRecord = 24;

// Where a directory is read from next is the offset of the last entry that the
// program got, not of the last one in the reply (which had both), and the
// offset the program sets with lseek: the server is asked from there.
TEST(KernelFactsFuseRequestsTest, ADirectoryIsReadFromWhereTheProgramIs) {
  ASSERT_OK_AND_ASSIGN(std::unique_ptr<RawFuse> fuse,
                       RawFuse::Mount("offsets", {}));
  std::array<char, kOneByteNameRecord> buffer = {};
  ASSERT_THAT(fuse->Serve([&]() -> absl::Status {
    ASSIGN_OR_RETURN(
        FileDescriptor dir,
        BackingOpenat(DirFd::kCwd, fuse->In("d"), O_RDONLY | O_DIRECTORY));
    auto read = [&] {
      return BackingGetdents64(dir, buffer.data(), buffer.size()).status();
    };
    RETURN_IF_ERROR(read());
    RETURN_IF_ERROR(read());
    RETURN_IF_ERROR(BackingLseek(dir, 0, SEEK_SET).status());
    RETURN_IF_ERROR(read());
    RETURN_IF_ERROR(BackingLseek(dir, 2, SEEK_SET).status());
    return read();
  }),
              IsOk());
  std::vector<uint64_t> offsets;
  for (const auto &[header, read] : FindAll<ReaddirRequest>(fuse->Decoded())) {
    offsets.push_back(read.offset);
  }
  EXPECT_THAT(offsets, ElementsAre(0, 1, 0, 2));
}

// A READDIRPLUS entry with node id 0 (which the server gives a and b) is listed
// with its inode number and type, and nothing is known of it after that: its
// first use is a LOOKUP, whose answer the program gets. No FORGET is sent of
// it: the entry is no lookup.
TEST(KernelFactsFuseRequestsTest, AnEntryWithNoNodeIdIsAskedForWhenUsed) {
  ASSERT_OK_AND_ASSIGN(std::unique_ptr<RawFuse> fuse,
                       RawFuse::Mount("no_node_id", {.readdirplus = true}));
  std::array<char, kFusePage> buffer = {};
  absl::btree_map<std::string, uint64_t> listed;
  ASSERT_THAT(fuse->Serve([&]() -> absl::Status {
    ASSIGN_OR_RETURN(
        FileDescriptor dir,
        BackingOpenat(DirFd::kCwd, fuse->In("d"), O_RDONLY | O_DIRECTORY));
    ASSIGN_OR_RETURN(auto n,
                     BackingGetdents64(dir, buffer.data(), buffer.size()));
    return ForEachDirent(
        std::span<const char>(buffer).first(static_cast<size_t>(n)),
        [&](uint64_t ino, std::string_view name) { listed[name] = ino; });
  }),
              IsOk());
  EXPECT_THAT(listed, ElementsAre(Pair("a", kFirstEntryIno),
                                  Pair("b", kFirstEntryIno + 1)));
  EXPECT_THAT(FindAll<ReaddirplusRequest>(fuse->Decoded()), Not(IsEmpty()));
  // A DT_* value is the S_IFMT bits of the mode, shifted
  // (fusewire/fuse_wire.cc).
  constexpr int kTypeShift = 12;
  constexpr size_t kTypeAt = offsetof(syscalls::linux_dirent64, d_type);
  EXPECT_EQ(buffer[kTypeAt], S_IFREG >> kTypeShift);
  EXPECT_EQ(buffer[kOneByteNameRecord + kTypeAt], S_IFREG >> kTypeShift);
  auto lookups_of_a = [&] {
    std::vector<uint64_t> parents;
    for (const auto &[header, lookup] :
         FindAll<LookupRequest>(fuse->Decoded())) {
      if (lookup.name == "a") parents.push_back(header.nodeid);
    }
    return parents;
  };
  EXPECT_THAT(lookups_of_a(), IsEmpty());

  EXPECT_THAT(fuse->Serve([&] {
    return BackingFstatat(DirFd::kCwd, fuse->In("d/a"), 0).status();
  }),
              StatusIs(absl::StatusCode::kNotFound));
  EXPECT_THAT(lookups_of_a(), ElementsAre(kDir));
  EXPECT_THAT(FindAll<ForgetRequest>(fuse->Decoded()), IsEmpty());
  EXPECT_THAT(FindAll<BatchForgetRequest>(fuse->Decoded()), IsEmpty());
}

// ---------------------------------------------------------------------------
// Extended attributes, ioctls and copies
// ---------------------------------------------------------------------------

TEST(KernelFactsFuseRequestsTest, TheXattrRequestsAreDecodedAsSent) {
  ASSERT_OK_AND_ASSIGN(std::unique_ptr<RawFuse> fuse,
                       RawFuse::Mount("xattr_requests", {}));
  std::string file = fuse->In("f");
  constexpr std::string_view kName = "user.k";
  constexpr std::array<uint8_t, 1> kValue = {'v'};
  std::array<char, kXattrBuffer> buffer = {};
  ASSERT_THAT(fuse->Serve([&]() -> absl::Status {
    RETURN_IF_ERROR(BackingSetxattr(
        file, kName, std::span<const uint8_t>(kValue), XATTR_CREATE));
    RETURN_IF_ERROR(BackingGetxattr(file, kName, nullptr, 0).status());
    RETURN_IF_ERROR(
        BackingGetxattr(file, kName, buffer.data(), buffer.size()).status());
    RETURN_IF_ERROR(BackingListxattr(file, nullptr, 0).status());
    RETURN_IF_ERROR(
        BackingListxattr(file, buffer.data(), buffer.size()).status());
    RETURN_IF_ERROR(BackingRemovexattr(file, kName));
    return Barrier(*fuse);
  }),
              IsOk());
  std::vector<DecodedRequest> all = fuse->Decoded();

  // The long fuse_setxattr_in is sent only after FUSE_SETXATTR_EXT is
  // granted (fs/fuse/xattr.c:fuse_setxattr); this server never grants it,
  // so the 8-byte header is what the decoder must read.
  auto [set_header, set] = Find<SetxattrRequest>(all, "SETXATTR");
  EXPECT_EQ(set_header.nodeid, kFile);
  EXPECT_EQ(set.name, kName);
  EXPECT_EQ(std::string_view(set.value.data(), set.value.size()), kXattrValue);
  EXPECT_EQ(set.flags, uint32_t{XATTR_CREATE});

  auto [size_header, size_query] = Find<GetxattrRequest>(
      all, "GETXATTR of the size",
      [](const RequestHeader &, const GetxattrRequest &r) {
        return r.name == "user.k" && r.size == 0;
      });
  EXPECT_EQ(size_header.nodeid, kFile);
  auto [get_header, get] = Find<GetxattrRequest>(
      all, "GETXATTR of the value",
      [](const RequestHeader &, const GetxattrRequest &r) {
        return r.name == "user.k" && r.size != 0;
      });
  EXPECT_EQ(get.size, buffer.size());

  auto [list_size_header, list_size] = Find<ListxattrRequest>(
      all, "LISTXATTR of the size",
      [](const RequestHeader &, const ListxattrRequest &r) {
        return r.size == 0;
      });
  EXPECT_EQ(list_size_header.nodeid, kFile);
  auto [list_header, list] = Find<ListxattrRequest>(
      all, "LISTXATTR of the list",
      [](const RequestHeader &, const ListxattrRequest &r) {
        return r.size != 0;
      });
  EXPECT_EQ(list.size, buffer.size());

  auto [remove_header, remove] = Find<RemovexattrRequest>(all, "REMOVEXATTR");
  EXPECT_EQ(remove_header.nodeid, kFile);
  EXPECT_EQ(remove.name, kName);
}

// FS_IOC_SETFLAGS of a file is two ioctls: fuse_fileattr_set asks the file's
// attributes first with FS_IOC_FSGETXATTR (an _IOR: no input, 28 bytes of
// output), then sets them with FS_IOC_SETFLAGS (an _IOW: 4 bytes of input,
// none out): fs/fuse/ioctl.c:fuse_fileattr_set and fuse_priv_ioctl.
TEST(KernelFactsFuseRequestsTest, AnIoctlWithAndWithoutInputIsDecodedAsSent) {
  ASSERT_OK_AND_ASSIGN(std::unique_ptr<RawFuse> fuse,
                       RawFuse::Mount("ioctl_requests", {}));
  std::string file = fuse->In("f");
  ASSERT_THAT(fuse->Serve([&]() -> absl::Status {
    {
      ASSIGN_OR_RETURN(FileDescriptor fd,
                       BackingOpenat(DirFd::kCwd, file, O_RDONLY));
      int flags = FS_NOATIME_FL;
      RETURN_IF_ERROR(BackingIoctl<FS_IOC_SETFLAGS>(fd, &flags).status());
    }
    return Barrier(*fuse);
  }),
              IsOk());
  std::vector<DecodedRequest> all = fuse->Decoded();

  auto [get_header, get] = Find<FuseIoctlRequest>(
      all, "IOCTL FS_IOC_FSGETXATTR",
      [](const RequestHeader &, const FuseIoctlRequest &r) {
        return r.cmd == FS_IOC_FSGETXATTR;
      });
  EXPECT_EQ(get_header.nodeid, kFile);
  EXPECT_EQ(get.fh, kFileHandle + kFile);
  EXPECT_TRUE(get.in.empty());
  EXPECT_EQ(get.out_size, kFsxattrSize);
  auto [set_header, set] = Find<FuseIoctlRequest>(
      all, "IOCTL FS_IOC_SETFLAGS",
      [](const RequestHeader &, const FuseIoctlRequest &r) {
        return r.cmd == FS_IOC_SETFLAGS;
      });
  EXPECT_EQ(set.fh, kFileHandle + kFile);
  ASSERT_EQ(set.in.size(), sizeof(uint32_t));
  auto sent = Load<uint32_t>(std::span<const char>(set.in));
  EXPECT_EQ(sent, uint32_t{FS_NOATIME_FL});
  EXPECT_EQ(set.out_size, 0u);
}

// What the kernel sends for copy_file_range(2): since Linux 6.18 (protocol
// 7.45) COPY_FILE_RANGE_64, and if the server answers it ENOSYS, once, the
// COPY_FILE_RANGE it has always sent
// (fs/fuse/file.c:__fuse_copy_file_range, v7.3-rc7).
TEST(KernelFactsFuseRequestsTest, ACopyIsDecodedWhicheverWidthTheKernelSends) {
  ASSERT_OK_AND_ASSIGN(std::unique_ptr<RawFuse> fuse,
                       RawFuse::Mount("copy_requests", {}));
  constexpr off_t kFrom = 0;
  constexpr off_t kTo = kFusePage;
  constexpr size_t kLength = 1000;
  auto copy = [&]() -> absl::Status {
    ASSIGN_OR_RETURN(FileDescriptor from,
                     BackingOpenat(DirFd::kCwd, fuse->In("f"), O_RDONLY));
    ASSIGN_OR_RETURN(FileDescriptor to,
                     BackingOpenat(DirFd::kCwd, fuse->In("g"), O_RDWR));
    ASSIGN_OR_RETURN(size_t copied,
                     BackingCopyFileRange(from, kFrom, to, kTo, kLength, 0));
    if (copied != kLength) return absl::DataLossError("a short copy");
    return absl::OkStatus();
  };
  ASSERT_THAT(fuse->Serve(copy), IsOk());
  fuse->RefuseWideCopyOnce();
  ASSERT_THAT(fuse->Serve(copy), IsOk());
  std::vector<DecodedRequest> all = fuse->Decoded();

  const auto *init = std::get_if<InitRequest>(&all.front().body);
  ASSERT_NE(init, nullptr);
  std::vector<std::pair<RequestHeader, CopyFileRangeRequest>> copies =
      FindAll<CopyFileRangeRequest>(all);
  std::vector<CopyWidth> widths;
  for (const auto &[header, request] : copies) {
    widths.push_back(request.width);
    EXPECT_EQ(header.opcode, request.width == CopyWidth::kWide
                                 ? uint32_t{FUSE_COPY_FILE_RANGE_64}
                                 : uint32_t{FUSE_COPY_FILE_RANGE});
    EXPECT_EQ(header.nodeid, kFile);
    EXPECT_EQ(request.fh_in, kFileHandle + kFile);
    EXPECT_EQ(request.off_in, kFrom);
    EXPECT_EQ(request.nodeid_out, kOtherFile);
    EXPECT_EQ(request.fh_out, kFileHandle + kOtherFile);
    EXPECT_EQ(request.off_out, kTo);
    EXPECT_EQ(request.length, kLength);
    EXPECT_EQ(request.flags, 0u);
  }
  // Linux 6.18 is protocol 7.45, where COPY_FILE_RANGE_64 starts.
  constexpr uint32_t kFirstWideMinor = 45;
  if (init->offer.minor >= kFirstWideMinor) {
    EXPECT_THAT(widths,
                ::testing::ElementsAre(CopyWidth::kWide, CopyWidth::kWide,
                                       CopyWidth::kNarrow));
  } else {
    EXPECT_THAT(widths,
                ::testing::ElementsAre(CopyWidth::kNarrow, CopyWidth::kNarrow));
  }
}

// A copy answered EOPNOTSUPP is made by the kernel, with WRITEs, and the next
// copy is asked for again: only ENOSYS turns the request off for the mount
// (fs/fuse/file.c:fuse_copy_file_range and __fuse_copy_file_range, Linux
// v7.3-rc7).
TEST(KernelFactsFuseRequestsTest, ADeclinedCopyIsTheKernels) {
  ASSERT_OK_AND_ASSIGN(std::unique_ptr<RawFuse> fuse,
                       RawFuse::Mount("declined_copies", {}));
  constexpr size_t kLength = 1000;
  constexpr int kCopies = 2;
  fuse->DeclineCopies();
  auto copy = [&]() -> absl::Status {
    ASSIGN_OR_RETURN(FileDescriptor from,
                     BackingOpenat(DirFd::kCwd, fuse->In("f"), O_RDONLY));
    ASSIGN_OR_RETURN(FileDescriptor to,
                     BackingOpenat(DirFd::kCwd, fuse->In("g"), O_RDWR));
    for (int i = 0; i < kCopies; ++i) {
      ASSIGN_OR_RETURN(size_t copied, BackingCopyFileRange(
                                          from, 0, to, kFusePage, kLength, 0));
      if (copied != kLength) return InternalErrorBuilder() << "a short copy";
    }
    return absl::OkStatus();
  };
  ASSERT_THAT(fuse->Serve(copy), IsOk());
  std::vector<DecodedRequest> all = fuse->Decoded();
  EXPECT_THAT(FindAll<CopyFileRangeRequest>(all), ::testing::SizeIs(kCopies));
  size_t written = 0;
  for (const auto &[header, write] : FindAll<WriteRequest>(all)) {
    EXPECT_EQ(header.nodeid, kOtherFile);
    written += write.data.size();
  }
  EXPECT_EQ(written, kCopies * kLength);
}

// ---------------------------------------------------------------------------
// FORGET and BATCH_FORGET
// ---------------------------------------------------------------------------

// Drops the dentries and inodes nothing holds, which makes the kernel queue
// a FORGET of each node it looked up.
absl::Status DropDentriesAndInodes() {
  return WriteStringToFile("/proc/sys/vm/drop_caches", "2");
}

// fs/fuse/dev.c:fuse_read_forget sends one FORGET if one is queued, and
// BATCH_FORGET if more (`fuse_dev_do_read`: `forget_list_head.next->next ==
// NULL`, and `fc->minor < 16`). The server reads only after the forgets are
// all queued, so that their number does not depend on its speed.
TEST(KernelFactsFuseRequestsTest, OneForgetIsAForgetAndSeveralAreABatch) {
  ASSERT_OK_AND_ASSIGN(std::unique_ptr<RawFuse> fuse,
                       RawFuse::Mount("forget_requests", {}));
  ASSERT_THAT(fuse->Serve([&]() -> absl::Status {
    RETURN_IF_ERROR(BackingFstatat(DirFd::kCwd, fuse->In("g")).status());
    return Barrier(*fuse);
  }),
              IsOk());
  ASSERT_THAT(fuse->Serve(DropDentriesAndInodes, /*read_after=*/true), IsOk());
  std::vector<DecodedRequest> all = fuse->Decoded();
  auto [forget_header, forget] = Find<ForgetRequest>(all, "FORGET");
  EXPECT_EQ(forget_header.opcode, uint32_t{FUSE_FORGET});
  EXPECT_EQ(forget_header.nodeid, kOtherFile);
  EXPECT_EQ(forget.nlookup, 1u);
  EXPECT_TRUE(FindAll<BatchForgetRequest>(all).empty());

  ASSERT_THAT(fuse->Serve([&]() -> absl::Status {
    for (std::string_view name : {"f", "d", "l"}) {
      // lstat: the symlink's target names nothing.
      RETURN_IF_ERROR(
          BackingFstatat(DirFd::kCwd, fuse->In(name), AT_SYMLINK_NOFOLLOW)
              .status());
    }
    return Barrier(*fuse);
  }),
              IsOk());
  size_t before_drop = fuse->LogSize();
  ASSERT_THAT(fuse->Serve(DropDentriesAndInodes, /*read_after=*/true), IsOk());
  auto [batch_header, batch] =
      Find<BatchForgetRequest>(fuse->Decoded(before_drop), "BATCH_FORGET");
  EXPECT_EQ(batch_header.opcode, uint32_t{FUSE_BATCH_FORGET});
  ASSERT_GE(batch.forgets.size(), 2u);
  for (const ForgetOne &one : batch.forgets) {
    EXPECT_TRUE(one.nodeid == kFile || one.nodeid == kDir ||
                one.nodeid == kLink)
        << one.nodeid;
    EXPECT_EQ(one.nlookup, 1u);
  }
}

// A request can reach the server before a FORGET that was queued before it:
// fs/fuse/dev.c:fuse_dev_do_read hands out the FORGET first only while
// `forget_batch` is above 0, and it starts at 0. A server that reads on until
// the device is empty has every FORGET queued before the request, for a
// FORGET is held back only for a pending request. One thread queues both
// here: a RELEASEDIR waits for no reply. Linux v7.3, v6.18 and v6.12.
TEST(KernelFactsFuseRequestsTest, ARequestOvertakesAForgetQueuedBeforeIt) {
  ASSERT_OK_AND_ASSIGN(std::unique_ptr<RawFuse> fuse,
                       RawFuse::Mount("overtaken_forget", {}));
  ASSERT_OK_AND_ASSIGN(
      FileDescriptor held, fuse->Serve([&]() -> absl::StatusOr<FileDescriptor> {
        RETURN_IF_ERROR(BackingFstatat(DirFd::kCwd, fuse->In("g")).status());
        return BackingOpenat(DirFd::kCwd, fuse->In("d"),
                             O_RDONLY | O_DIRECTORY);
      }));
  size_t before = fuse->LogSize();
  ASSERT_THAT(DropDentriesAndInodes(), IsOk());
  ASSERT_THAT(held.Close(), IsOk());
  auto nothing = [] { return absl::OkStatus(); };
  ASSERT_THAT(fuse->Serve(nothing), IsOk());
  std::vector<uint32_t> opcodes;
  for (const DecodedRequest &request : fuse->Decoded(before)) {
    opcodes.push_back(request.header.opcode);
  }
  EXPECT_THAT(opcodes, testing::ElementsAre(uint32_t{FUSE_RELEASEDIR},
                                            uint32_t{FUSE_FORGET}));
}

// How many FORGETs of `node` came from the `from`th message on.
size_t ForgetsOf(const RawFuse &fuse, uint64_t node, size_t from) {
  size_t count = 0;
  std::vector<DecodedRequest> all = fuse.Decoded(from);
  for (const auto &[header, forget] : FindAll<ForgetRequest>(all)) {
    count += header.nodeid == node ? 1 : 0;
  }
  for (const auto &[header, batch] : FindAll<BatchForgetRequest>(all)) {
    for (const ForgetOne &one : batch.forgets) {
      count += one.nodeid == node ? 1 : 0;
    }
  }
  return count;
}

// The FORGET of a removed file that no program has is queued before its
// unlink returns (fs/namei.c:do_unlinkat ends with the iput of the inode), and
// while a program has it, by an O_PATH descriptor too, at that one's close.
TEST(KernelFactsFuseRequestsTest, ARemovedFileIsForgottenOnceNoProgramHasIt) {
  ASSERT_OK_AND_ASSIGN(std::unique_ptr<RawFuse> fuse,
                       RawFuse::Mount("forget_of_removed", {}));
  auto unlink = [&](std::string_view name) {
    return BackingUnlinkat(DirFd::kCwd, fuse->In(name), 0);
  };
  ASSERT_THAT(fuse->Serve([&] { return unlink("f"); }), IsOk());
  EXPECT_EQ(ForgetsOf(*fuse, kFile, 0), 1u);

  ASSERT_OK_AND_ASSIGN(FileDescriptor held, fuse->Serve([&] {
    return BackingOpenat(DirFd::kCwd, fuse->In("g"), O_PATH);
  }));
  ASSERT_THAT(fuse->Serve([&] { return unlink("g"); }), IsOk());
  EXPECT_EQ(ForgetsOf(*fuse, kOtherFile, 0), 0u);
  ASSERT_THAT(fuse->Serve([&] { return held.Close(); }), IsOk());
  EXPECT_EQ(ForgetsOf(*fuse, kOtherFile, 0), 1u);
}

// An rmdir can reach the server after it was told to remove a directory's last
// file, and before the FORGET of that file is queued: the unlink gives the
// directory free before it drops the inode (fs/namei.c:do_unlinkat). Three
// threads on the guest's one CPU show it. The rmdir's waits for the directory's
// lock as the server's answers the UNLINK; the unlink's gives up the CPU with
// that lock, and gets it back after the server has seen what the rmdir's sent.
// That takes a kernel that preempts itself, as the tested 7.3 does; on another
// the unlink's thread keeps the CPU until it has queued the FORGET, and only a
// second CPU would show it.
TEST(KernelFactsFuseRequestsTest, AnRmdirComesBeforeTheForgetOfTheLastFile) {
  // All real-time, so that each is stopped only by one of a higher priority: to
  // ordinary threads the kernel gives some time beside real-time ones
  // (kernel/sched/deadline.c, the fair server).
  constexpr int kUnlinkPriority = 1;
  constexpr int kServerPriority = 2;
  constexpr int kRmdirPriority = 3;
  ASSERT_THAT(ReadFileToString("/sys/devices/system/cpu/online"),
              IsOkAndHolds("0\n"));
  ASSERT_OK_AND_ASSIGN(
      std::unique_ptr<RawFuse> fuse,
      RawFuse::Mount("rmdir_before_forget", {.dcfs_policy = true}));
  fuse->AddFiles(kDir, 1, "x");
  std::string file = fuse->In("d/x000");
  ASSERT_OK_AND_ASSIGN(struct stat removed, fuse->Serve([&] {
    return BackingFstatat(DirFd::kCwd, file);
  }));

  size_t before = fuse->LogSize();
  std::future<absl::Status> unlinked =
      std::async(std::launch::async, [&]() -> absl::Status {
        RETURN_IF_ERROR(
            syscalls::sched_setscheduler(0, SCHED_FIFO, kUnlinkPriority));
        return BackingUnlinkat(DirFd::kCwd, file, 0);
      });
  std::optional<std::string> unlink = fuse->Next();
  if (!unlink.has_value()) FAIL() << "the connection ended before the UNLINK";

  ASSERT_THAT(syscalls::sched_setscheduler(0, SCHED_FIFO, kServerPriority),
              IsOk());
  std::promise<absl::Status> raised;
  std::future<absl::Status> rmdir = std::async(std::launch::async, [&] {
    raised.set_value(
        syscalls::sched_setscheduler(0, SCHED_FIFO, kRmdirPriority));
    return BackingUnlinkat(DirFd::kCwd, fuse->In("d"), AT_REMOVEDIR);
  });
  // The other thread goes on to its lock before this one runs again.
  EXPECT_THAT(raised.get_future().get(), IsOk());
  fuse->Take(*std::move(unlink));
  std::optional<std::string> next = fuse->Next();
  absl::StatusOr<int> more = syscalls::poll(fuse->device(), POLLIN, 0);
  if (next.has_value()) fuse->Take(*std::move(next));
  EXPECT_THAT(rmdir.get(), IsOk());
  EXPECT_THAT(syscalls::sched_setscheduler(0, SCHED_OTHER, 0), IsOk());
  EXPECT_THAT(unlinked.get(), IsOk());

  std::vector<uint32_t> opcodes;
  for (const DecodedRequest &request : fuse->Decoded(before)) {
    opcodes.push_back(request.header.opcode);
  }
  EXPECT_THAT(opcodes, testing::ElementsAre(uint32_t{FUSE_UNLINK},
                                            uint32_t{FUSE_RMDIR}));
  ASSERT_OK_AND_ASSIGN(struct utsname uts, syscalls::uname());
  bool preempts = absl::StrContains(uts.version, "PREEMPT");
  // Whether something is queued behind the RMDIR: the FORGET.
  EXPECT_THAT(more, IsOkAndHolds(preempts ? 0 : 1)) << uts.version;
  ASSERT_THAT(fuse->Serve([] { return absl::OkStatus(); }), IsOk());
  EXPECT_EQ(ForgetsOf(*fuse, removed.st_ino, before), 1u);
}

// A node id that comes again with another generation is another inode to the
// kernel (fs/fuse/inode.c:fuse_iget, fuse_stale_inode): the one it held turns
// bad, so its holder gets EIO, and no name of it moves to the new one
// (fs/dcache.c:__d_unalias is only for one inode). With the same generation it
// is the same inode. Linux v7.3, v6.18 and v6.12.
TEST(KernelFactsFuseRequestsTest, AGenerationTellsTwoInodesApart) {
  ASSERT_OK_AND_ASSIGN(std::unique_ptr<RawFuse> fuse,
                       RawFuse::Mount("generations", {}));
  ASSERT_OK_AND_ASSIGN(FileDescriptor held, fuse->Serve([&] {
    return BackingOpenat(DirFd::kCwd, fuse->In("d"), O_PATH | O_DIRECTORY);
  }));
  auto stat_held = [&] { return BackingFstat(held).status(); };
  ASSERT_THAT(fuse->Serve(stat_held), IsOk());

  constexpr uint64_t kAnotherGeneration = 2;
  fuse->ReuseNode(kDir, kAnotherGeneration, "e");
  auto stat_new = [&] { return BackingFstatat(DirFd::kCwd, fuse->In("e")); };
  ASSERT_OK_AND_ASSIGN(struct stat made, fuse->Serve(stat_new));
  EXPECT_EQ(made.st_ino, kDir);
  absl::Status old = fuse->Serve(stat_held);
  EXPECT_EQ(StatusToErrno(old), EIO) << old;
  EXPECT_THAT(fuse->Serve(stat_new), IsOk());
}

// The same node id and generation under a second name: a directory has one
// dentry, so the kernel moves it to the name looked up last (fs/dcache.c:
// d_splice_alias_ops, __d_unalias, Linux v7.3-rc7), and what holds it open is
// then under that name.
TEST(KernelFactsFuseRequestsTest, ADirectoryOfTwoNamesMovesToTheLastOne) {
  ASSERT_OK_AND_ASSIGN(std::unique_ptr<RawFuse> fuse,
                       RawFuse::Mount("two_names", {}));
  ASSERT_OK_AND_ASSIGN(FileDescriptor held, fuse->Serve([&] {
    return BackingOpenat(DirFd::kCwd, fuse->In("d"), O_PATH | O_DIRECTORY);
  }));
  EXPECT_THAT(syscalls::readlink(ProcFdPath(held)),
              IsOkAndHolds(fuse->In("d")));

  constexpr uint64_t kSameGeneration = 1;  // Every node's first.
  fuse->ReuseNode(kDir, kSameGeneration, "e");
  ASSERT_THAT(fuse->Serve([&] {
    return BackingFstatat(DirFd::kCwd, fuse->In("e")).status();
  }),
              IsOk());
  EXPECT_THAT(syscalls::readlink(ProcFdPath(held)),
              IsOkAndHolds(fuse->In("e")));
}

// ---------------------------------------------------------------------------
// The shapes of every request of this binary, against the checked-in table
// ---------------------------------------------------------------------------

constexpr std::string_view kShapesTable = "/test/data/observed_shapes.txt";

// At the end of the binary (the tests make requests of every opcode dcfs
// serves, and the INTERRUPT test its own), the shapes
// (fusewire/testonly/observed.h) of everything this kernel sent must be exactly
// the table's block for it. The table is regenerated from the pinned kernels,
// never edited: a shape that is new is a fact about a kernel, to be seen in the
// diff of the table. A `--gtest_filter` that runs fewer tests sees fewer shapes
// and fails here, and its block is marked `partial`.
class ObservedShapesEnvironment : public ::testing::Environment {
 public:
  void TearDown() override {
    absl::StatusOr<struct utsname> uts = syscalls::uname();
    if (!uts.ok()) {
      ADD_FAILURE() << uts.status();
      return;
    }
    std::string release = uts->release;
    const ShapeSet &observed = ObservedShapes();
    // The keys' struct sizes and string counts hold only for what this
    // server told the kernel in INIT, which is part of the verdict.
    const InitRepliesSent &replies = ObservedInitReplies();
    std::string init_problem =
        InitReplyProblem(replies.lowest_minor, replies.granted_flags);
    // That recording is wired: the readdirplus mount granted its flag, and
    // every reply was of the protocol minor dcfs speaks.
    if (init_problem.empty() &&
        (replies.lowest_minor != kFuseProtocolMinor ||
         (replies.granted_flags & FUSE_DO_READDIRPLUS) == 0)) {
      init_problem = "the INIT replies were not recorded as sent";
    }
    // What the regeneration reads out of the log, with the verdict of the
    // run: a run that failed, or ran only some of the tests, may have sent
    // fewer requests, and its block must not become the table.
    const ::testing::UnitTest &unit = *::testing::UnitTest::GetInstance();
    absl::PrintF("%s %s %s\n", kBlockBegin, release,
                 Verdict(unit.Failed(),
                         unit.test_to_run_count() - unit.skipped_test_count(),
                         unit.total_test_count(), init_problem));
    for (const std::string &key : observed) absl::PrintF("%s\n", key);
    absl::PrintF("%s\n", kBlockEnd);
    EXPECT_TRUE(init_problem.empty()) << init_problem;
    absl::StatusOr<std::string> text = ReadFileToString(kShapesTable);
    if (!text.ok()) {
      ADD_FAILURE() << text.status();
      return;
    }
    absl::StatusOr<ShapeTable> table = ParseShapeTable(*text);
    if (!table.ok()) {
      ADD_FAILURE() << kShapesTable << ": " << table.status();
      return;
    }
    std::string diff = CompareToTable(release, observed, *table);
    EXPECT_TRUE(diff.empty()) << diff;
  }
};

[[maybe_unused]] ::testing::Environment *const kObservedShapesEnvironment =
    ::testing::AddGlobalTestEnvironment(new ObservedShapesEnvironment);

}  // namespace
}  // namespace dcfs
