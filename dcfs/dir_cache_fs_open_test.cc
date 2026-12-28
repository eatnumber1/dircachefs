// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
// How DirCacheFS opens, creates and releases files: the descriptors that it
// holds, passthrough, and the flags that decide whether a file may be written.

#include <asm-generic/errno.h>
#include <bits/types/struct_iovec.h>  // struct iovec, for include-cleaner
#include <endian.h>
#include <fcntl.h>
#include <linux/fs.h>
#include <linux/fuse.h>

// include-cleaner looks for WIFEXITED in <stdlib.h>, not <cstdlib>.
// NOLINTNEXTLINE(modernize-deprecated-headers): the macro's header
#include <stdlib.h>

// SIGXFSZ and SIG_IGN: misc-include-cleaner attributes the POSIX macros to
// this C header (docs/style.md, "A POSIX macro").
// NOLINTNEXTLINE(modernize-deprecated-headers): the macros are defined here.
#include <signal.h>
#include <sys/ioctl.h>  // IWYU pragma: keep (FS_IOC_* macros)
#include <sys/mman.h>
#include <sys/resource.h>
#include <sys/stat.h>
#include <sys/types.h>
#include <sys/uio.h>  // RWF_NOAPPEND

#include <array>
#include <cerrno>
#include <cstdarg>
#include <cstddef>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <ctime>
#include <limits>
#include <memory>
#include <optional>
#include <ranges>
#include <span>
#include <string>
#include <string_view>
#include <tuple>
#include <utility>
#include <vector>

#include "absl/algorithm/container.h"
#include "absl/base/log_severity.h"
#include "absl/cleanup/cleanup.h"
#include "absl/container/btree_map.h"
#include "absl/container/btree_set.h"
#include "absl/container/flat_hash_map.h"
#include "absl/container/flat_hash_set.h"
#include "absl/functional/any_invocable.h"
#include "absl/functional/function_ref.h"
#include "absl/log/check.h"
#include "absl/log/log_entry.h"
#include "absl/log/log_sink.h"
#include "absl/log/log_sink_registry.h"
#include "absl/status/status.h"
#include "absl/status/status_macros.h"
#include "absl/status/status_matchers.h"
#include "absl/status/statusor.h"
#include "absl/strings/match.h"
#include "absl/strings/str_cat.h"
#include "absl/strings/str_join.h"
#include "absl/strings/string_view.h"
#include "bedrock/backing_syscalls.h"
#include "bedrock/fd.h"
#include "bedrock/ioctl_requests.h"  // IWYU pragma: keep
#include "bedrock/status.h"
#include "bedrock/syscalls.h"
#include "bedrock/termination_signals.h"
#include "bedrock/testonly/assert_ok_and_assign.h"
#include "bedrock/testonly/files.h"
#include "bedrock/testonly/process.h"
#include "dcfs/backing.h"
#include "dcfs/backing_filesystem.h"
#include "dcfs/context.h"
#include "dcfs/dir_cache_fs.h"
#include "dcfs/metadata_cache.h"
#include "dcfs/protocol_events.h"
#include "dcfs/sqlite.h"
#include "dcfs/testonly/cost_counter.h"
#include "dcfs/testonly/dir_cache_fs_test_fixture.h"
#include "dcfs/testonly/fs_faults.h"
#include "dcfs/testonly/invariant_checker.h"
#include "dcfs/testonly/observers.h"
#include "dcfs/testonly/program_file.h"
#include "gmock/gmock.h"
#include "gtest/gtest.h"

namespace dcfs {
namespace {

using ::absl_testing::IsOk;
using ::absl_testing::IsOkAndHolds;
using ::absl_testing::StatusIs;
using ::testing::AllOf;
using ::testing::Contains;
using ::testing::ElementsAre;
using ::testing::HasSubstr;
using ::testing::IsEmpty;
using ::testing::Ne;
using ::testing::Not;
using ::testing::UnorderedElementsAre;

// What musl's pwrite(2) does (a pwritev2(2) with RWF_NOAPPEND) through a
// descriptor of `path` opened O_APPEND with `open_flags`: writes `data` at
// `offset` natively, the control of the tests of what dcfs writes by.
absl::StatusOr<size_t> UnappendedWrite(const std::string &path,
                                       std::string_view data, off_t offset,
                                       int open_flags = 0) {
  // chosen: a page, the most any block device asks of a direct buffer's
  // address (block/blk-settings.c:blk_validate_limits, Linux v7.3-rc7).
  constexpr size_t kAlignment = 4096;
  ASSIGN_OR_RETURN(
      FileDescriptor fd,
      BackingOpenat(DirFd::Cwd(), path, O_WRONLY | O_APPEND | open_flags));
  size_t room = (data.size() + kAlignment - 1) / kAlignment * kAlignment;
  std::unique_ptr<char[], decltype(&std::free)> buf(
      static_cast<char *>(std::aligned_alloc(kAlignment, room)), &std::free);
  absl::c_copy(data, buf.get());
  struct iovec iov = {.iov_base = buf.get(), .iov_len = data.size()};
  return BackingPwritev2(fd, std::span(&iov, 1), offset, RWF_NOAPPEND);
}

// Lowers the file size limit of this process (RLIMIT_FSIZE) to `bytes` for
// its scope, with SIGXFSZ ignored so that a write at the limit fails with
// EFBIG; a write that starts below it writes up to it.
class FileSizeLimit {
 public:
  explicit FileSizeLimit(rlim_t bytes) {
    absl::StatusOr<struct rlimit> got = syscalls::getrlimit(RLIMIT_FSIZE);
    EXPECT_THAT(got, IsOk());
    saved_ = got.ok() ? *got : saved_;
    struct rlimit lowered = saved_;
    lowered.rlim_cur = bytes;
    EXPECT_THAT(syscalls::setrlimit(RLIMIT_FSIZE, lowered), IsOk());
    ignored_ = syscalls::sigaction_handler(SIGXFSZ);
    EXPECT_THAT(syscalls::sigaction(SIGXFSZ, SIG_IGN), IsOk());
  }
  FileSizeLimit(const FileSizeLimit &) = delete;
  FileSizeLimit &operator=(const FileSizeLimit &) = delete;
  FileSizeLimit(FileSizeLimit &&) = delete;
  FileSizeLimit &operator=(FileSizeLimit &&) = delete;
  ~FileSizeLimit() {
    EXPECT_THAT(syscalls::setrlimit(RLIMIT_FSIZE, saved_), IsOk());
    if (ignored_.ok()) {
      EXPECT_THAT(syscalls::sigaction(SIGXFSZ, *ignored_), IsOk());
    }
  }

 private:
  struct rlimit saved_{};
  absl::StatusOr<syscalls::SignalHandler> ignored_ = SIG_DFL;
};

// chattr +a (`on`) or -a of the file at `path` on the backing filesystem.
absl::Status SetAppendOnly(const std::string &path, bool on) {
  ASSIGN_OR_RETURN(FileDescriptor fd,
                   BackingOpenat(DirFd::Cwd(), path, O_RDONLY));
  int flags = 0;
  RETURN_IF_ERROR(BackingIoctl<FS_IOC_GETFLAGS>(fd, &flags).status());
  flags = on ? (flags | FS_APPEND_FL) : (flags & ~FS_APPEND_FL);
  return BackingIoctl<FS_IOC_SETFLAGS>(fd, &flags).status();
}

// A writable open that shares a backing fd opened before the file became
// immutable is refused, as a fresh open by the backing filesystem is. The
// flag is set through dcfs (FUSE_IOCTL, as chattr does): flags change only
// that way under exclusive access, and only after such a change does a
// writable open sharing a read-write fd ask the backing filesystem again.
TEST_F(DirCacheFSTest, WritableOpenOfAnImmutableFileIsRefused) {
  WriteFile(Path("f"));
  Start();
  ASSERT_OK_AND_ASSIGN(InodeId f, Id("f"));
  StartTrace();  // and the file's (formal/reval.tla)
  auto [open, fh] = Open(f, O_RDWR);
  ASSERT_EQ(open.error, 0);
  int flags = 0;
  ASSERT_OK_AND_ASSIGN(FileDescriptor raw_fd,
                       BackingOpenat(DirFd::Cwd(), Path("f"), O_RDONLY));
  ASSERT_THAT(BackingIoctl<FS_IOC_GETFLAGS>(raw_fd, &flags), IsOk());
  const int immutable = flags | FS_IMMUTABLE_FL;
  ASSERT_THAT(BackingIoctl<FS_IOC_SETFLAGS>(raw_fd, &immutable), IsOk());
  OutOfBand(f);
  EXPECT_EQ(Open(f, O_WRONLY).first.error, -EPERM);
  auto [ro, ro_fh] = Open(f, O_RDONLY);
  EXPECT_EQ(ro.error, 0);
  ASSERT_THAT(BackingIoctl<FS_IOC_SETFLAGS>(raw_fd, &flags), IsOk());
  OutOfBand(f);
  auto [rw, rw_fh] = Open(f, O_WRONLY);
  EXPECT_EQ(rw.error, 0);
  for (uint64_t h : {fh, ro_fh, rw_fh}) {
    if (h != 0) {
      EXPECT_EQ(Release(f, h).error, 0);
    }
  }
}

// The refusal is the backing's own, whatever a read of the flags, which only
// names the reason in the log, answers; and a file no flag of which refuses
// the open is not asked for them. An append-only file opens for appending
// alone.
TEST_F(DirCacheFSTest, WhatTheFlagsOfASharedFileSayOfAWritableOpen) {
  WriteFile(Path("f"));
  Start();
  ASSERT_OK_AND_ASSIGN(InodeId f, Id("f"));
  auto [open, fh] = Open(f, O_RDWR);
  ASSERT_EQ(open.error, 0);
  int flags = 0;
  ASSERT_OK_AND_ASSIGN(FileDescriptor raw_fd,
                       BackingOpenat(DirFd::Cwd(), Path("f"), O_RDONLY));
  ASSERT_THAT(BackingIoctl<FS_IOC_GETFLAGS>(raw_fd, &flags), IsOk());
  absl::Cleanup unflag = [&] {
    EXPECT_THAT(BackingIoctl<FS_IOC_SETFLAGS>(raw_fd, &flags), IsOk());
  };
  struct Case {
    int flag = 0;
    int err = 0;
    int open_flags = O_WRONLY;
    int expected = 0;
  };
  for (const Case &c : std::vector<Case>{
           {.err = EIO},
           {.flag = FS_IMMUTABLE_FL, .err = ENOTTY, .expected = -EPERM},
           {.flag = FS_IMMUTABLE_FL, .err = EIO, .expected = -EPERM},
           {.flag = FS_APPEND_FL, .err = EIO, .expected = -EPERM},
           {.flag = FS_APPEND_FL,
            .err = EIO,
            .open_flags = O_WRONLY | O_APPEND},
       }) {
    SCOPED_TRACE(absl::StrCat("flag ", c.flag, " errno ", c.err, " open flags ",
                              c.open_flags));
    int changed = flags | c.flag;
    ASSERT_THAT(BackingIoctl<FS_IOC_SETFLAGS>(raw_fd, &changed), IsOk());
    OutOfBand(f);
    FsIoctl() = {.enabled = true, .cmd = FS_IOC_GETFLAGS, .err = c.err};
    auto [again, again_fh] = Open(f, c.open_flags);
    EXPECT_EQ(FsIoctl().calls, c.expected == 0 ? 0 : 1);
    FsIoctl() = {};
    EXPECT_EQ(again.error, c.expected);
    if (again.error == 0) EXPECT_EQ(Release(f, again_fh).error, 0);
    ASSERT_THAT(BackingIoctl<FS_IOC_SETFLAGS>(raw_fd, &flags), IsOk());
    OutOfBand(f);
  }
  EXPECT_EQ(Release(f, fh).error, 0);
}

// The same with the flag set through dcfs (FUSE_IOCTL, as chattr on the
// mount does).
TEST_F(DirCacheFSTest, WritableOpenAfterChattrThroughDcfsIsRefused) {
  WriteFile(Path("f"));
  Start();
  ASSERT_OK_AND_ASSIGN(InodeId f, Id("f"));
  StartTrace();  // and the file's (formal/reval.tla)
  auto [open, fh] = Open(f, O_RDWR);
  ASSERT_EQ(open.error, 0);
  Reply get = Ioctl(f, FS_IOC_GETFLAGS, "", sizeof(int));
  ASSERT_EQ(get.error, 0);
  int flags = 0;
  ReadBytes(get.payload, flags, sizeof(struct fuse_ioctl_out));
  const int immutable = flags | FS_IMMUTABLE_FL;
  auto as_bytes = [](const int &v) {
    return std::string(reinterpret_cast<const char *>(&v), sizeof(v));
  };
  ASSERT_EQ(Ioctl(f, FS_IOC_SETFLAGS, as_bytes(immutable), 0).error, 0);
  EXPECT_EQ(Open(f, O_WRONLY).first.error, -EPERM);
  auto [ro, ro_fh] = Open(f, O_RDONLY);
  EXPECT_EQ(ro.error, 0);
  ASSERT_EQ(Ioctl(f, FS_IOC_SETFLAGS, as_bytes(flags), 0).error, 0);
  auto [rw, rw_fh] = Open(f, O_WRONLY);
  EXPECT_EQ(rw.error, 0);
  for (uint64_t h : {fh, ro_fh, rw_fh}) {
    if (h != 0) {
      EXPECT_EQ(Release(f, h).error, 0);
    }
  }
}

// Append-only behind dcfs's back, with a read-write shared fd: a writable
// open without O_APPEND is refused, one with it allowed, as the backing
// filesystem decides (review L-b).
TEST_F(DirCacheFSTest, WritableOpenOfAnAppendOnlyFileNeedsOAppend) {
  WriteFile(Path("f"));
  Start();
  ASSERT_OK_AND_ASSIGN(InodeId f, Id("f"));
  StartTrace();  // and the file's (formal/reval.tla)
  auto [open, fh] = Open(f, O_RDWR);
  ASSERT_EQ(open.error, 0);
  int flags = 0;
  ASSERT_OK_AND_ASSIGN(FileDescriptor raw_fd,
                       BackingOpenat(DirFd::Cwd(), Path("f"), O_RDONLY));
  ASSERT_THAT(BackingIoctl<FS_IOC_GETFLAGS>(raw_fd, &flags), IsOk());
  const int append_only = flags | FS_APPEND_FL;
  ASSERT_THAT(BackingIoctl<FS_IOC_SETFLAGS>(raw_fd, &append_only), IsOk());
  OutOfBand(f);
  EXPECT_EQ(Open(f, O_WRONLY).first.error, -EPERM);
  auto [app, app_fh] = Open(f, O_WRONLY | O_APPEND);
  EXPECT_EQ(app.error, 0);
  ASSERT_THAT(BackingIoctl<FS_IOC_SETFLAGS>(raw_fd, &flags), IsOk());
  OutOfBand(f);
  for (uint64_t h : {fh, app_fh}) {
    if (h != 0) {
      EXPECT_EQ(Release(f, h).error, 0);
    }
  }
}

// A forged CREATE's access mode decides whether the open it counts writes
// (the shared file's writable references), its O_EXCL reaches the backing
// (EEXIST on a name that is there), O_TRUNC truncates the file there, and its
// mode and umask make the new file's mode: the umask is applied by the
// backing create under the caller's umask, which the request carries (the
// mode's setgid and sticky bits stay).
TEST_F(DirCacheFSTest, CreateCarriesItsFlagsModeAndUmask) {
  constexpr mode_t kUmask = S_IWGRP | S_IRWXO;
  constexpr mode_t kAllBits = S_IRWXU | S_IRWXG | S_IRWXO;
  constexpr mode_t kExtra = S_ISVTX | S_ISGID;
  WriteFile(Path("excl"));
  WriteFile(Path("trunc"));
  AppendToFile(Path("trunc"), "hello");
  WriteFile(Path("keep"));
  AppendToFile(Path("keep"), "hello");
  Start();

  struct Case {
    std::string name;
    int flags;
    int writable_refs;
  };
  Case modes[] = {{.name = "ro", .flags = O_RDONLY, .writable_refs = 0},
                  {.name = "wo", .flags = O_WRONLY, .writable_refs = 1},
                  {.name = "rw", .flags = O_RDWR, .writable_refs = 1}};
  for (const Case &c : modes) {
    SCOPED_TRACE(c.name);
    Created made = Create(kRootInode, c.name, c.flags | O_CREAT,
                          kAllBits | kExtra, kUmask);
    ASSERT_EQ(made.reply.error, 0);
    EXPECT_THAT(Book()->SharedFileOf(made.id),
                SharedFileCounting(1, c.writable_refs));
    ASSERT_OK_AND_ASSIGN(struct stat st,
                         BackingFstatat(DirFd::Cwd(), Path(c.name)));
    EXPECT_EQ(st.st_mode & (kAllBits | kExtra), (kAllBits & ~kUmask) | kExtra);
    EXPECT_EQ(Release(made.id, made.fh).error, 0);
  }

  EXPECT_EQ(Create(kRootInode, "excl", O_RDWR | O_CREAT | O_EXCL).reply.error,
            -EEXIST);
  // The kernel asks again, and empties an open file itself.
  EXPECT_EQ(Create(kRootInode, "trunc", O_RDWR | O_CREAT | O_TRUNC).reply.error,
            -ESTALE);
  EXPECT_EQ(FileSize(Path("trunc")).value_or(-1), 5);
  EXPECT_EQ(Create(kRootInode, "keep", O_RDWR | O_CREAT).reply.error, -ESTALE);
  EXPECT_EQ(FileSize(Path("keep")).value_or(-1), 5);
}

// A symlink that the kernel took for an absent name: the backing is not asked
// to follow it. A caller that asks again finds it, and so does the next one
// after a caller that does not.
TEST_F(DirCacheFSTest, ACreateDoesNotFollowASymlink) {
  constexpr pid_t kKthreadd = 2;
  struct Case {
    std::string name;
    bool there = true;
    int flags = 0;
    std::optional<pid_t> pid = std::nullopt;
    int error = -ESTALE;
  };
  Case cases[] = {
      {.name = "absent", .there = false},
      {.name = "kept"},
      {.name = "trunc", .flags = O_TRUNC},
      {.name = "excl", .flags = O_EXCL | O_TRUNC, .error = -EEXIST},
      {.name = "kernel", .flags = O_TRUNC, .pid = kKthreadd, .error = -EEXIST},
      {.name = "unseen", .flags = O_TRUNC, .pid = 0, .error = -EEXIST}};
  Start();
  for (const Case &c : cases) {
    SCOPED_TRACE(c.name);
    std::string target = absl::StrCat("target_", c.name);
    if (c.there) {
      WriteFile(Path(target));
      AppendToFile(Path(target), "hello");
    }
    ASSERT_THAT(BackingSymlinkat(target, DirFd::Cwd(), Path(c.name)), IsOk());
    request_pid_ = c.pid;
    EXPECT_EQ(
        Create(kRootInode, c.name, O_RDWR | O_CREAT | c.flags).reply.error,
        c.error);
    request_pid_.reset();
    if (c.there) {
      EXPECT_EQ(ReadWholeFile(Path(target)), "hello");
    } else {
      EXPECT_THAT(BackingFstatat(DirFd::Cwd(), Path(target)),
                  StatusIs(absl::StatusCode::kNotFound));
    }
    auto [reply, entry] = Lookup(kRootInode, c.name);
    EXPECT_EQ(reply.error, 0);
    EXPECT_TRUE(S_ISLNK(entry.attr.mode));
  }
}

// On a source where a create of dcfs's own is not exclusive, as on NFS, it
// opens a file that is there, but follows no symlink.
TEST_F(DirCacheFSTest, ACreateWithoutExclusionOpensTheFileButNoSymlink) {
  WriteFile(Path("target"));
  AppendToFile(Path("target"), "hello");
  Start();
  ctx_.filesystem.exclusive_create_keeps_times = false;
  ASSERT_THAT(BackingSymlinkat("target", DirFd::Cwd(), Path("link")), IsOk());
  EXPECT_EQ(Create(kRootInode, "link", O_RDWR | O_CREAT | O_TRUNC).reply.error,
            -ESTALE);
  EXPECT_EQ(ReadWholeFile(Path("target")), "hello");
  WriteFile(Path("file"));
  AppendToFile(Path("file"), "hello");
  Created made = Create(kRootInode, "file", O_RDWR | O_CREAT);
  ASSERT_EQ(made.reply.error, 0);
  EXPECT_EQ(ReadWholeFile(Path("file")), "hello");
  EXPECT_EQ(Lookup(kRootInode, "file").second.nodeid,
            static_cast<uint64_t>(made.id));
  EXPECT_EQ(Release(made.id, made.fh).error, 0);
}

// Nor anything else: a FIFO, at which it does not wait, is the program's to
// open, and an error of the open is not the program's where something is there.
TEST_F(DirCacheFSTest, ACreateWithoutExclusionOpensNoSpecialFile) {
  Start();
  ctx_.filesystem.exclusive_create_keeps_times = false;
  for (mode_t type : {mode_t{S_IFSOCK}, mode_t{S_IFDIR}, mode_t{S_IFIFO}}) {
    for (int access : {O_RDWR, O_RDONLY, O_WRONLY}) {
      std::string name = absl::StrCat(type, "_", access);
      SCOPED_TRACE(name);
      if (type == S_IFDIR) {
        ASSERT_THAT(BackingMkdirat(DirFd::Cwd(), Path(name), 0755), IsOk());
      } else {
        ASSERT_THAT(BackingMknodat(DirFd::Cwd(), Path(name), type | 0644, 0),
                    IsOk());
      }
      EXPECT_EQ(Create(kRootInode, name, access | O_CREAT).reply.error,
                -ESTALE);
      EXPECT_EQ(Lookup(kRootInode, name).second.attr.mode & S_IFMT, type);
    }
  }
}

// Of a FIFO made at the name behind dcfs, a CREATE does not wait for the other
// end: the program opens it, on the walk that ESTALE asks for.
TEST_F(DirCacheFSTest, ACreateDoesNotWaitForAFifo) {
  Start();
  for (int access : {O_RDONLY, O_WRONLY, O_RDWR}) {
    SCOPED_TRACE(access);
    std::string name = absl::StrCat("fifo_", access);
    ASSERT_THAT(BackingMknodat(DirFd::Cwd(), Path(name), S_IFIFO | 0644, 0),
                IsOk());
    EXPECT_EQ(Create(kRootInode, name, access | O_CREAT).reply.error, -ESTALE);
    auto [reply, entry] = Lookup(kRootInode, name);
    EXPECT_EQ(reply.error, 0);
    EXPECT_TRUE(S_ISFIFO(entry.attr.mode));
  }
  // Nor for a caller that dcfs is shown no program of.
  ASSERT_THAT(BackingMknodat(DirFd::Cwd(), Path("unseen"), S_IFIFO | 0644, 0),
              IsOk());
  request_pid_ = 0;
  EXPECT_EQ(Create(kRootInode, "unseen", O_WRONLY | O_CREAT).reply.error,
            -EEXIST);
  request_pid_.reset();
}

// A regular file made at the name behind dcfs, and a caller that would not ask
// again: it gets the file, as on the backing, unless it asked for a new one.
TEST_F(DirCacheFSTest, ACreateByNoProgramOpensTheFileThatIsThere) {
  constexpr pid_t kKthreadd = 2;
  struct Case {
    std::string name;
    int flags = 0;
    pid_t pid = 0;
    int error = 0;
    std::string left = "hello";
  };
  Case cases[] = {{.name = "kept"},
                  {.name = "kernel", .pid = kKthreadd},
                  {.name = "nofollow", .flags = O_NOFOLLOW},
                  {.name = "trunc", .flags = O_TRUNC, .left = ""},
                  {.name = "excl", .flags = O_EXCL, .error = -EEXIST}};
  Start();
  for (const Case &c : cases) {
    SCOPED_TRACE(c.name);
    WriteFile(Path(c.name));
    AppendToFile(Path(c.name), "hello");
    request_pid_ = c.pid;
    Created made = Create(kRootInode, c.name, O_RDWR | O_CREAT | c.flags);
    request_pid_.reset();
    ASSERT_EQ(made.reply.error, c.error);
    EXPECT_EQ(ReadWholeFile(Path(c.name)), c.left);
    if (c.error != 0) continue;
    EXPECT_EQ(Lookup(kRootInode, c.name).second.nodeid,
              static_cast<uint64_t>(made.id));
    EXPECT_EQ(Release(made.id, made.fh).error, 0);
  }
}

// The kernel may refuse to create over a file in a directory with the sticky
// bit, unless it is the caller's or the directory owner's
// (may_create_in_sticky). Such a one is not emptied before that, whether or not
// the kernel would refuse.
TEST_F(DirCacheFSTest, ACreateInAStickyDirectoryEmptiesNoFileOfAnother) {
  constexpr uid_t kDirectoryOwner = 1000;
  constexpr uid_t kOther = 1001;
  constexpr mode_t kForAll = 0777;
  struct Case {
    std::string name;
    uid_t owner = 0;
    int flags = O_TRUNC;
    int error = 0;
    std::string left = "hello";
    mode_t directory = S_ISVTX | kForAll;
  };
  Case cases[] = {
      {.name = "other", .owner = kOther, .error = -EEXIST},
      {.name = "kept", .owner = kOther, .flags = 0},
      {.name = "directory_owner", .owner = kDirectoryOwner, .left = ""},
      {.name = "caller", .left = ""},
      {.name = "not_sticky",
       .owner = kOther,
       .left = "",
       .directory = kForAll}};
  ASSERT_THAT(BackingMkdirat(DirFd::Cwd(), Path("d"), 0755), IsOk());
  ASSERT_THAT(BackingFchownat(DirFd::Cwd(), Path("d"), kDirectoryOwner, 0, 0),
              IsOk());
  Start();
  ASSERT_OK_AND_ASSIGN(InodeId d, Id("d"));
  for (const Case &c : cases) {
    SCOPED_TRACE(c.name);
    std::string file = Path(absl::StrCat("d/", c.name));
    ASSERT_THAT(BackingFchmodat(DirFd::Cwd(), Path("d"), c.directory, 0),
                IsOk());
    WriteFile(file);
    AppendToFile(file, "hello");
    ASSERT_THAT(BackingFchownat(DirFd::Cwd(), file, c.owner, 0, 0), IsOk());
    request_pid_ = 0;
    Created made = Create(d, c.name, O_RDWR | O_CREAT | c.flags);
    request_pid_.reset();
    ASSERT_EQ(made.reply.error, c.error);
    EXPECT_EQ(ReadWholeFile(file), c.left);
    if (c.error != 0) continue;
    EXPECT_EQ(Release(made.id, made.fh).error, 0);
  }
}

// Fails the statx after the first `let_through`.
struct FailAStatx {
  int let_through = 0;
  void operator()() {
    if (let_through == 0) {
      StatxFailure() = EIO;
      return;
    }
    --let_through;
    StatxHook() = *this;
  }
};

// Nor is it emptied when a statx on the way fails, whichever: the create fails.
TEST_F(DirCacheFSTest, ACreateThatCannotReadWhatIsThereEmptiesNothing) {
  constexpr uid_t kOther = 1001;
  constexpr mode_t kSticky = S_ISVTX | 0777;
  ASSERT_THAT(BackingMkdirat(DirFd::Cwd(), Path("d"), 0755), IsOk());
  ASSERT_THAT(BackingFchmodat(DirFd::Cwd(), Path("d"), kSticky, 0), IsOk());
  Start();
  ASSERT_OK_AND_ASSIGN(InodeId d, Id("d"));
  // Until a create has fewer calls of statx than are let through.
  bool failed = true;
  int failures = 0;
  for (int let_through = 0; failed; ++let_through) {
    SCOPED_TRACE(let_through);
    std::string name = absl::StrCat("f", let_through);
    std::string file = Path(absl::StrCat("d/", name));
    WriteFile(file);
    AppendToFile(file, "hello");
    ASSERT_THAT(BackingFchownat(DirFd::Cwd(), file, kOther, 0, 0), IsOk());
    StatxHook() = FailAStatx{.let_through = let_through};
    request_pid_ = 0;
    int error = Create(d, name, O_RDWR | O_CREAT | O_TRUNC).reply.error;
    request_pid_.reset();
    failed = !std::exchange(StatxHook(), {});
    if (failed) ++failures;
    EXPECT_NE(error, 0);
    if (!failed) EXPECT_EQ(error, -EEXIST);
    EXPECT_EQ(ReadWholeFile(file), "hello");
  }
  // What is there, and its directory (OpenFileAt).
  EXPECT_GE(failures, 2);
}

// A hard link made at the name behind dcfs, to a file that dcfs has open: the
// kernel looks again and sends an OPEN, which joins the other.
TEST_F(DirCacheFSTest, ACreateOfALinkThatIsThereAsksForAnOpen) {
  WriteFile(Path("f"));
  AppendToFile(Path("f"), "hello");
  Start();
  ASSERT_OK_AND_ASSIGN(InodeId f, Id("f"));
  auto [reader, reader_fh] = Open(f, O_RDONLY);
  ASSERT_EQ(reader.error, 0);
  ASSERT_THAT(
      BackingLinkat(DirFd::Cwd(), Path("f"), DirFd::Cwd(), Path("g"), 0),
      IsOk());
  EXPECT_EQ(Create(kRootInode, "g", O_WRONLY | O_CREAT | O_TRUNC).reply.error,
            -ESTALE);
  EXPECT_EQ(ReadWholeFile(Path("f")), "hello");
  EXPECT_EQ(Lookup(kRootInode, "g").second.nodeid, static_cast<uint64_t>(f));
  auto [writer, writer_fh] = Open(f, O_WRONLY);
  ASSERT_EQ(writer.error, 0);
  EXPECT_THAT(Book()->SharedFileOf(f), SharedFileCounting(2, 1));
  EXPECT_EQ(Release(f, writer_fh).error, 0);
  EXPECT_EQ(Release(f, reader_fh).error, 0);
}

// Likewise a forged MKDIR's and MKNOD's umask: each request carries its
// caller's, under which the backing makes the new object.
TEST_F(DirCacheFSTest, MkdirAndMknodCarryTheirUmask) {
  constexpr mode_t kUmask = S_IWGRP | S_IRWXO;
  constexpr mode_t kAllBits = S_IRWXU | S_IRWXG | S_IRWXO;
  Start();
  struct fuse_mkdir_in mkdir_in = {};
  mkdir_in.mode = kAllBits;
  mkdir_in.umask = kUmask;
  std::string mkdir_body;
  AppendBytes(mkdir_body, mkdir_in);
  EXPECT_EQ(Send(FUSE_MKDIR, static_cast<uint64_t>(kRootInode),
                 mkdir_body + NameBody("d"))
                .error,
            0);
  struct fuse_mknod_in mknod_in = {};
  mknod_in.mode = S_IFIFO | kAllBits;
  mknod_in.umask = kUmask;
  std::string mknod_body;
  AppendBytes(mknod_body, mknod_in);
  EXPECT_EQ(Send(FUSE_MKNOD, static_cast<uint64_t>(kRootInode),
                 mknod_body + NameBody("p"))
                .error,
            0);
  for (std::string_view name : {"d", "p"}) {
    SCOPED_TRACE(name);
    ASSERT_OK_AND_ASSIGN(struct stat st,
                         BackingFstatat(DirFd::Cwd(), Path(name)));
    EXPECT_EQ(st.st_mode & kAllBits, kAllBits & ~kUmask);
  }
}

// O_APPEND of a forged CREATE reaches the backing: on an append-only file
// (whose shared descriptor is read-only, the backing refusing it O_RDWR), a
// create whose name becomes a link to it behind dcfs's back (row F3013) joins
// the open with O_APPEND (and its write lands at the end), and without it
// fails after its record (EEXIST), the backing refusing the reopen. The
// create's descriptor becomes the inode's write descriptor, through which dcfs
// serves the writes the kernel does not pass through (here every one: no
// passthrough). If it cannot be had for another reason, the create fails in
// the same way (CreatedButNotCompleted) having counted nothing, and the other
// open goes on.
TEST_F(DirCacheFSTest, CreateCarriesItsAppendFlag) {
  WriteFile(Path("f"));
  AppendToFile(Path("f"), "0123");
  int flags = 0;
  ASSERT_OK_AND_ASSIGN(FileDescriptor raw_fd,
                       BackingOpenat(DirFd::Cwd(), Path("f"), O_RDONLY));
  ASSERT_THAT(BackingIoctl<FS_IOC_GETFLAGS>(raw_fd, &flags), IsOk());
  int append_only = flags | FS_APPEND_FL;
  ASSERT_THAT(BackingIoctl<FS_IOC_SETFLAGS>(raw_fd, &append_only), IsOk());
  absl::Cleanup restore = [&] {
    CHECK_OK(BackingIoctl<FS_IOC_SETFLAGS>(raw_fd, &flags));
  };
  // The kernel refuses a link of an append-only file (fs/namei.c:vfs_link,
  // Linux v7.3-rc7).
  auto create = [&](std::string_view name, int open_flags) {
    EXPECT_THAT(BackingIoctl<FS_IOC_SETFLAGS>(raw_fd, &flags), IsOk());
    return CreateReplacedByLink(name, "f", open_flags | O_CREAT, [&] {
      EXPECT_THAT(BackingIoctl<FS_IOC_SETFLAGS>(raw_fd, &append_only), IsOk());
    });
  };
  Start();
  ASSERT_OK_AND_ASSIGN(InodeId f, Id("f"));
  auto [ro, ro_fh] = Open(f, O_RDONLY);
  ASSERT_EQ(ro.error, 0);
  WriteReopenFailure() = EMFILE;
  EXPECT_EQ(create("full", O_WRONLY | O_APPEND).reply.error, -EEXIST);
  EXPECT_EQ(WriteReopenFailure(), 0) << "the reopen was tried";
  EXPECT_THAT(Book()->SharedFileOf(f), SharedFileCounting(1, 0));
  EXPECT_FALSE(ctx_.open_for_write->contains(f));
  EXPECT_EQ(create("h", O_WRONLY).reply.error, -EEXIST);
  Created joined = create("g", O_WRONLY | O_APPEND);
  ASSERT_EQ(joined.reply.error, 0);
  // The kernel sends an append's offset: the file's size.
  EXPECT_EQ(Write(f, joined.fh, "XY", 4, 0, 0, 0, O_WRONLY | O_APPEND).error,
            0);
  EXPECT_EQ(ReadWholeFile(Path("f")), "0123XY");
  EXPECT_EQ(Release(f, joined.fh).error, 0);
  EXPECT_EQ(Release(f, ro_fh).error, 0);
}

// A forged TMPFILE's mode and umask make the unnamed file's mode, and its
// access mode counts the open as writing; the reply's open part carries the
// handle and no open flag, and the passthrough one carries FOPEN_PASSTHROUGH
// with the backing id, as a CREATE's, and FOPEN_NOFLUSH unless a close can fail
// (OnlyACloseThatCanTellAnErrorIsFlushed).
TEST_F(DirCacheFSTest, TmpfileAndCreateRepliesCarryTheirOpenPart) {
  constexpr mode_t kUmask = S_IWGRP | S_IRWXO;
  constexpr mode_t kAllBits = S_IRWXU | S_IRWXG | S_IRWXO;
  Start();
  Created tmp = Tmpfile(kRootInode, O_RDWR, kAllBits, kUmask);
  ASSERT_EQ(tmp.reply.error, 0);
  EXPECT_THAT(Book()->SharedFileOf(tmp.id), SharedFileCounting(1, 1));
  EXPECT_EQ(Getattr(tmp.id).second.mode & kAllBits, kAllBits & ~kUmask);
  EXPECT_EQ(Release(tmp.id, tmp.fh).error, 0);

  struct Variant {
    std::string name;
    bool passthrough;
    bool flushes_at_close;
    bool tmpfile;
    int access;
    uint32_t open_flags;
  };
  constexpr uint32_t kNoFlush = FOPEN_PASSTHROUGH | FOPEN_NOFLUSH;
  Variant variants[] = {{.name = "declined_create",
                         .passthrough = false,
                         .flushes_at_close = false,
                         .tmpfile = false,
                         .access = O_RDWR,
                         .open_flags = 0},
                        {.name = "declined_tmpfile",
                         .passthrough = false,
                         .flushes_at_close = false,
                         .tmpfile = true,
                         .access = O_RDWR,
                         .open_flags = 0},
                        {.name = "passthrough_create",
                         .passthrough = true,
                         .flushes_at_close = false,
                         .tmpfile = false,
                         .access = O_RDWR,
                         .open_flags = kNoFlush},
                        {.name = "passthrough_tmpfile",
                         .passthrough = true,
                         .flushes_at_close = false,
                         .tmpfile = true,
                         .access = O_RDWR,
                         .open_flags = kNoFlush},
                        {.name = "nfs_create",
                         .passthrough = true,
                         .flushes_at_close = true,
                         .tmpfile = false,
                         .access = O_RDWR,
                         .open_flags = FOPEN_PASSTHROUGH},
                        {.name = "nfs_create_to_read",
                         .passthrough = true,
                         .flushes_at_close = true,
                         .tmpfile = false,
                         .access = O_RDONLY,
                         .open_flags = kNoFlush},
                        {.name = "nfs_tmpfile",
                         .passthrough = true,
                         .flushes_at_close = true,
                         .tmpfile = true,
                         .access = O_RDWR,
                         .open_flags = FOPEN_PASSTHROUGH}};
  for (const Variant &v : variants) {
    SCOPED_TRACE(v.name);
    Passthrough().enabled = v.passthrough;
    ctx_.filesystem.flushes_at_close = v.flushes_at_close;
    Created made = v.tmpfile ? Tmpfile(kRootInode, v.access)
                             : Create(kRootInode, v.name, v.access | O_CREAT);
    ASSERT_EQ(made.reply.error, 0);
    struct fuse_open_out open{};
    ASSERT_GE(made.reply.payload.size(),
              sizeof(struct fuse_entry_out) + sizeof(open));
    ReadBytes(made.reply.payload, open, sizeof(fuse_entry_out));
    EXPECT_EQ(open.fh, made.fh);
    EXPECT_EQ(open.open_flags, v.open_flags);
    EXPECT_EQ(open.backing_id > 0, v.passthrough);
    EXPECT_EQ(Release(made.id, made.fh).error, 0);
  }
}

// A last RELEASE whose record fails because the row cannot be read (a
// corrupt time) leaves the attributes unknown, as the hold kept them
// (HeldUnknown), and says so.
TEST_F(DirCacheFSTest, AReleaseThatCannotReadTheRowLeavesItUnknown) {
  WriteFile(Path("f"));
  Start();
  ASSERT_OK_AND_ASSIGN(InodeId f, Id("f"));
  auto [open, fh] = Open(f, O_RDONLY);
  ASSERT_EQ(open.error, 0);
  ASSERT_THAT(db_.Exec(absl::StrCat("UPDATE inodes SET atime_ns = ",
                                    kNanosPerSecond, " WHERE id = ", f)),
              IsOk());
  AllLogCapture log;
  EXPECT_EQ(Release(f, fh).error, 0);
  EXPECT_EQ(log.Count(absl::LogSeverity::kWarning,
                      absl::StrCat("Release: could not record the attributes "
                                   "of inode ",
                                   f)),
            1)
      << log.Dump();
  ASSERT_OK_AND_ASSIGN(sqlite3::Statement * valid,
                       db_.Prepared("SELECT attrs_valid FROM inodes "
                                    "WHERE id = ?"));
  ASSERT_THAT(valid->Bind(1, f), IsOk());
  ASSERT_THAT(valid->Step(), IsOkAndHolds(true));
  EXPECT_THAT(valid->ColumnInRange<bool>(0), IsOkAndHolds(false));
  ASSERT_THAT(valid->Reset(), IsOk());
  // The fixture's DESTROY checks the rows: leave this one a time.
  ASSERT_THAT(
      db_.Exec(absl::StrCat("UPDATE inodes SET atime_ns = 0 WHERE id = ", f)),
      IsOk());
  // The hold did not end: a later fill records nothing current.
  ASSERT_THAT(RefreshAttrs(ctx_, f), IsOk());
  ASSERT_OK_AND_ASSIGN(CachedAttr attr, GetAttr(ctx_, f));
  EXPECT_FALSE(attr.valid);
}

// The last writer leaving a reader, and DESTROY, write a held_inodes row
// only for an inode that has a row: one invalidated meanwhile has nothing
// cached to keep, and that is no error.
TEST_F(DirCacheFSTest, AHoldOfAnInvalidatedRowWritesNoHeldRowAndNoError) {
  MakeOldFileAt(Path("f"));
  Start();
  ASSERT_OK_AND_ASSIGN(InodeId f, Id("f"));
  auto [rw, rw_fh] = Open(f, O_RDWR);
  ASSERT_EQ(rw.error, 0);
  auto [ro, ro_fh] = Open(f, O_RDONLY);
  ASSERT_EQ(ro.error, 0);
  ASSERT_THAT(InvalidateInode(ctx_, f), IsOk());
  AllLogCapture log;
  ASSERT_EQ(Release(f, rw_fh).error, 0);
  EndSession(se_);
  se_ = nullptr;
  EXPECT_EQ(log.Count(absl::LogSeverity::kError, "could not record that"), 0)
      << log.Dump();
}

// DESTROY whose write of a held_inodes row fails (the insert refused) says
// so at ERROR: the next start will not find the hold.
TEST_F(DirCacheFSTest, ADestroyThatCannotWriteAHeldRowSaysSo) {
  MakeOldFileAt(Path("f"));
  Start();
  ASSERT_OK_AND_ASSIGN(InodeId f, Id("f"));
  ASSERT_EQ(Open(f, O_RDWR).first.error, 0);
  ASSERT_THAT(db_.Exec("CREATE TEMP TRIGGER refuse_held BEFORE INSERT ON "
                       "held_inodes BEGIN SELECT RAISE(FAIL, 'refused'); END"),
              IsOk());
  AllLogCapture log;
  EndSession(se_);
  se_ = nullptr;
  EXPECT_EQ(log.Count(absl::LogSeverity::kError,
                      absl::StrCat("Destroy: could not record that inode ", f,
                                   " stays open on the dead mount")),
            1)
      << log.Dump();
}

// A writable open refused for the backing file's flag says which flag, in
// the failure the request's log shows at -v=2 (the errno alone is replied).
TEST_F(DirCacheFSTest, RefusedWritableOpenNamesTheBackingFlag) {
  WriteFile(Path("f"));
  Start();
  ASSERT_OK_AND_ASSIGN(InodeId f, Id("f"));
  auto [open, fh] = Open(f, O_RDWR);
  ASSERT_EQ(open.error, 0);
  int flags = 0;
  ASSERT_OK_AND_ASSIGN(FileDescriptor raw_fd,
                       BackingOpenat(DirFd::Cwd(), Path("f"), O_RDONLY));
  ASSERT_THAT(BackingIoctl<FS_IOC_GETFLAGS>(raw_fd, &flags), IsOk());
  ScopedVerbosity v(2);
  for (const auto &[flag, said] : {std::pair{FS_IMMUTABLE_FL, "immutable"},
                                   std::pair{FS_APPEND_FL, "append-only"}}) {
    const int changed = flags | flag;
    ASSERT_THAT(BackingIoctl<FS_IOC_SETFLAGS>(raw_fd, &changed), IsOk());
    OutOfBand(f);
    AllLogCapture capture;
    EXPECT_EQ(Open(f, O_WRONLY).first.error, -EPERM) << said;
    EXPECT_GE(capture.Count(absl::LogSeverity::kInfo,
                            absl::StrCat("the backing file is ", said)),
              1)
        << said << "\n"
        << capture.Dump();
    ASSERT_THAT(BackingIoctl<FS_IOC_SETFLAGS>(raw_fd, &flags), IsOk());
    OutOfBand(f);
  }
  EXPECT_EQ(Release(f, fh).error, 0);
}

// A writable open that shares a backing fd opened read-only (the file was
// immutable then) and passes the writability check gets a descriptor that
// can write: fallocate and copy_file_range into it work, as on the backing
// filesystem (review L1; they got EBADF from the read-only shared fd).
TEST_F(DirCacheFSTest, WritableOpenAfterChattrMinusIWritesThroughItsFd) {
  WriteFile(Path("f"));
  WriteFile(Path("src"));
  AppendToFile(Path("src"), "abc");
  Start();
  ASSERT_OK_AND_ASSIGN(InodeId f, Id("f"));
  ASSERT_OK_AND_ASSIGN(InodeId src, Id("src"));
  StartTrace();  // and the files' (formal/reval.tla)
  int flags = 0;
  ASSERT_OK_AND_ASSIGN(FileDescriptor raw_fd,
                       BackingOpenat(DirFd::Cwd(), Path("f"), O_RDONLY));
  ASSERT_THAT(BackingIoctl<FS_IOC_GETFLAGS>(raw_fd, &flags), IsOk());
  const int immutable = flags | FS_IMMUTABLE_FL;
  ASSERT_THAT(BackingIoctl<FS_IOC_SETFLAGS>(raw_fd, &immutable), IsOk());
  auto [ro, ro_fh] = Open(f, O_RDONLY);  // Shared fd: read-only.
  ASSERT_EQ(ro.error, 0);
  ASSERT_THAT(BackingIoctl<FS_IOC_SETFLAGS>(raw_fd, &flags), IsOk());
  OutOfBand(f);
  auto [rw, rw_fh] = Open(f, O_WRONLY);
  ASSERT_EQ(rw.error, 0);

  struct fuse_fallocate_in falloc = {};
  falloc.fh = rw_fh;
  falloc.length = 4096;
  std::string body;
  AppendBytes(body, falloc);
  EXPECT_EQ(Send(FUSE_FALLOCATE, static_cast<uint64_t>(f), body).error, 0);
  EXPECT_EQ(FileSize(Path("f")).value_or(-1), 4096);
  auto [in, in_fh] = Open(src, O_RDONLY);
  ASSERT_EQ(in.error, 0);
  EXPECT_EQ(CopyFileRange(src, in_fh, f, rw_fh, 3), 3);
  for (auto [id, fh] :
       {std::pair{f, rw_fh}, std::pair{f, ro_fh}, std::pair{src, in_fh}}) {
    EXPECT_EQ(Release(id, fh).error, 0);
  }
}

// The RLIMIT_NOFILE under which `free` more descriptors can be opened: the
// numbers in use may have holes, which are free ones too.
absl::StatusOr<rlim_t> LimitThatLeaves(int free) {
  ASSIGN_OR_RETURN(std::vector<std::string> fds,
                   ListDirectory("/proc/self/fd"));
  // The listing's own, closed now.
  ASSIGN_OR_RETURN(int lowest_free, LowestFreeDescriptor());
  std::erase(fds, absl::StrCat(lowest_free));
  int limit = 0;
  while (free > 0) {
    if (!absl::c_linear_search(fds, absl::StrCat(limit))) --free;
    ++limit;
  }
  return static_cast<rlim_t>(limit);
}

// A file the backing gives dcfs for reading and not for writing (EACCES: an NFS
// server that maps root to nobody, of a file others may read) is opened for
// reading, and refused to a writer as the backing refuses it.
TEST_F(DirCacheFSTest, AFileTheBackingDeniesForWritingIsOpenedForReading) {
  WriteFile(Path("f"), "data");
  Start();
  ASSERT_OK_AND_ASSIGN(InodeId f, Id("f"));
  OpenByHandleToWriteFailure() = EACCES;
  auto [reader, fh] = Open(f, O_RDONLY);
  EXPECT_EQ(reader.error, 0);
  WriteReopenFailure() = EACCES;
  EXPECT_EQ(Open(f, O_WRONLY).first.error, -EACCES);
  EXPECT_EQ(WriteReopenFailure(), 0) << "the backing was asked";
  EXPECT_EQ(Release(f, fh).error, 0);
}

// A file whose program runs, started from the backing itself, as one that ran
// before dcfs was mounted over the disk: the kernel refuses it an open for
// writing (ETXTBSY), dcfs's O_RDWR among them, and no other. It is read, by an
// open of its own and beside another, each open for writing is refused as
// natively, and once the program has ended it is written, the reader's open
// still there.
TEST_F(DirCacheFSTest, AFileWhoseProgramRunsFromTheBackingIsRead) {
  ASSERT_OK_AND_ASSIGN(pid_t program, RunCopiedProgram(Path("f")));
  absl::Cleanup end = [&] { EXPECT_THAT(EndProgram(program), IsOk()); };
  Start();
  ASSERT_OK_AND_ASSIGN(InodeId f, Id("f"));
  EXPECT_EQ(Open(f, O_WRONLY).first.error, -ETXTBSY);
  EXPECT_FALSE(fs_->HasOpenFiles(f));
  auto [reader, reader_fh] = Open(f, O_RDONLY);
  ASSERT_EQ(reader.error, 0);
  constexpr std::string_view kElfMagic = "\177ELF";  // elf(5), EI_MAG0..3
  struct fuse_read_in read = {};
  read.fh = reader_fh;
  read.size = kElfMagic.size();
  std::string body;
  AppendBytes(body, read);
  auto in = static_cast<uint64_t>(f);
  EXPECT_EQ(Send(FUSE_READ, in, body).payload, kElfMagic);
  EXPECT_EQ(Open(f, O_RDWR).first.error, -ETXTBSY);

  std::move(end).Invoke();
  ASSERT_THAT(WaitUntilWritable(Path("f")), IsOk());
  auto [writer, writer_fh] = Open(f, O_RDWR);
  ASSERT_EQ(writer.error, 0);
  EXPECT_EQ(Write(f, writer_fh, "x", 0).error, 0);
  EXPECT_EQ(Send(FUSE_READ, in, body).payload, "xELF");
  EXPECT_EQ(Release(f, reader_fh).error, 0);
  EXPECT_EQ(Release(f, writer_fh).error, 0);
}

// Writable opens sharing a read-only backing descriptor (review L-a): the
// write fd is kept from the first, and replaced only by one without
// O_APPEND, so a later O_APPEND writer does not make the first writer's
// copy_file_range fail (EBADF: the kernel refuses an O_APPEND destination)
// or move its fallback writes to the end of the file.
TEST_F(DirCacheFSTest, AnAppendingWriterKeepsTheFirstWritersFd) {
  WriteFile(Path("f"));
  WriteFile(Path("src"));
  AppendToFile(Path("src"), "abc");
  Start();
  ASSERT_OK_AND_ASSIGN(InodeId f, Id("f"));
  ASSERT_OK_AND_ASSIGN(InodeId src, Id("src"));
  StartTrace();  // and the files' (formal/reval.tla)
  const uint64_t ro_fh = OpenReadOnlySharedFd("f", f);
  ASSERT_NE(ro_fh, 0u);
  auto [a, a_fh] = Open(f, O_WRONLY);
  ASSERT_EQ(a.error, 0);
  auto [b, b_fh] = Open(f, O_WRONLY | O_APPEND);
  ASSERT_EQ(b.error, 0);
  auto [in, in_fh] = Open(src, O_RDONLY);
  ASSERT_EQ(in.error, 0);
  EXPECT_EQ(CopyFileRange(src, in_fh, f, a_fh, 3), 3);
  struct fuse_write_in write = {};
  write.fh = a_fh;
  write.offset = 1;
  write.size = 1;
  std::string body;
  AppendBytes(body, write);
  body.append("x");
  EXPECT_EQ(Send(FUSE_WRITE, static_cast<uint64_t>(f), body).error, 0);
  EXPECT_EQ(ReadWholeFile(Path("f")), "axc");
  for (auto [id, fh] : {std::pair{f, a_fh}, std::pair{f, b_fh},
                        std::pair{f, ro_fh}, std::pair{src, in_fh}}) {
    EXPECT_EQ(Release(id, fh).error, 0);
  }
}

// A write the caller placed (a pwritev2 with RWF_NOAPPEND on an O_APPEND
// descriptor, which is what musl's pwrite does) reaches dcfs as a WRITE with
// that offset and the file's flags, O_APPEND among them, as a plain append
// does (F3065; test/qemu/guest/kernel_facts_test.cc pins the request). It
// lands at its offset on each descriptor dcfs writes by that carries O_APPEND:
// the inode's write fd (beside a read-only shared fd) and the open's own
// O_DIRECT one, each beside the same write made natively.
TEST_F(DirCacheFSTest, AnUnappendedWriteOfAnAppendingOpenLandsAtItsOffset) {
  constexpr size_t kBlock = 4096;
  std::string before(2 * kBlock, 'a');
  for (std::string_view name : std::array<std::string_view, 4>{
           "write_fd", "direct", "native", "native_direct"}) {
    WriteFile(Path(name), before);
  }
  Start();
  std::string data(kBlock, 'b');
  std::string expected = data + std::string(kBlock, 'a');
  ASSERT_THAT(UnappendedWrite(Path("native"), data, 0), IsOkAndHolds(kBlock));
  ASSERT_THAT(UnappendedWrite(Path("native_direct"), data, 0, O_DIRECT),
              IsOkAndHolds(kBlock));
  ASSERT_EQ(ReadWholeFile(Path("native")), expected);
  ASSERT_EQ(ReadWholeFile(Path("native_direct")), expected);

  ASSERT_OK_AND_ASSIGN(InodeId write_fd, Id("write_fd"));
  uint64_t ro_fh = OpenReadOnlySharedFd("write_fd", write_fd);
  ASSERT_NE(ro_fh, 0u);
  constexpr int kAppending = O_WRONLY | O_APPEND;
  auto [a, a_fh] = Open(write_fd, kAppending);
  ASSERT_EQ(a.error, 0);
  EXPECT_EQ(Write(write_fd, a_fh, data, 0, 0, 0, 0, kAppending).error, 0);
  EXPECT_EQ(ReadWholeFile(Path("write_fd")), expected);

  ASSERT_OK_AND_ASSIGN(InodeId direct, Id("direct"));
  constexpr int kDirectAppending = O_RDWR | O_APPEND | O_DIRECT;
  auto [d, d_fh] = Open(direct, kDirectAppending);
  ASSERT_EQ(d.error, 0);
  EXPECT_EQ(Write(direct, d_fh, data, 0, 0, 0, 0, kDirectAppending).error, 0);
  EXPECT_EQ(ReadWholeFile(Path("direct")), expected);
  // The descriptor that one opened serves the next with the same flags.
  BackingCalls calls;
  observers_->Add(&calls);
  EXPECT_EQ(Write(direct, d_fh, data, 0, 0, 0, 0, kDirectAppending).error, 0);
  observers_->Remove(&calls);
  EXPECT_THAT(calls.calls, Not(Contains("ReopenFd")));

  EXPECT_EQ(Release(write_fd, a_fh).error, 0);
  EXPECT_EQ(Release(write_fd, ro_fh).error, 0);
  EXPECT_EQ(Release(direct, d_fh).error, 0);
}

// On an append-only file (chattr +a, set before dcfs first opens it, so that
// its shared fd is read-only and the write fd is the appending open's) every
// write appends natively, and an unappended one is refused with EPERM
// whatever its offset. Through dcfs a plain append still succeeds, and a
// write off the end of the file is refused with EPERM and changes nothing
// (russ, 2026-12-04: "Yes I approve the candidate for case 2"); one at the
// end appends, because it reaches dcfs as the append does (the one
// documented mismatch: natively it is EPERM too).
TEST_F(DirCacheFSTest, AWriteOffTheEndOfAnAppendOnlyFileIsRefused) {
  constexpr std::string_view kBefore = "abc";
  constexpr std::string_view kAppended = "de";
  // Inside the file once it holds both, and not at its end.
  constexpr off_t kEnd = kBefore.size();
  constexpr off_t kNewEnd = kEnd + kAppended.size();
  WriteFile(Path("f"), kBefore);
  WriteFile(Path("native"), kBefore);
  ASSERT_THAT(SetAppendOnly(Path("f"), true), IsOk());
  // Named before the lambda: Path is a member, and a lambda that calls it
  // captures this.
  std::string f_path = Path("f");
  std::string native_path = Path("native");
  absl::Cleanup writable = [&] {
    EXPECT_THAT(SetAppendOnly(f_path, false), IsOk());
    EXPECT_THAT(SetAppendOnly(native_path, false), IsOk());
  };
  ASSERT_THAT(SetAppendOnly(Path("native"), true), IsOk());
  Start();
  EXPECT_EQ(StatusToErrno(UnappendedWrite(Path("native"), "XY", 0).status()),
            EPERM);
  EXPECT_EQ(ReadWholeFile(Path("native")), kBefore);

  ASSERT_OK_AND_ASSIGN(InodeId f, Id("f"));
  constexpr int kAppending = O_WRONLY | O_APPEND;
  auto [open, fh] = Open(f, kAppending);
  ASSERT_EQ(open.error, 0);
  EXPECT_EQ(Write(f, fh, kAppended, kEnd, 0, 0, 0, kAppending).error, 0);
  EXPECT_EQ(ReadWholeFile(Path("f")), "abcde");
  for (uint64_t off : {uint64_t{0}, uint64_t{kEnd - 1}, uint64_t{kEnd + 1}}) {
    EXPECT_EQ(Write(f, fh, "XY", off, 0, 0, 0, kAppending).error, -EPERM)
        << off;
    EXPECT_EQ(ReadWholeFile(Path("f")), "abcde") << off;
  }
  EXPECT_EQ(Write(f, fh, "f", kNewEnd, 0, 0, 0, kAppending).error, 0);
  EXPECT_EQ(ReadWholeFile(Path("f")), "abcdef");
  EXPECT_EQ(Release(f, fh).error, 0);
}

// An append that the process's file size limit cuts short is a short write, and
// says how much it appended; the rest is still an append at the new end of the
// file, so the next write meets the limit's own refusal (EFBIG) and not EPERM
// for a write off the end. A writeback's, whose count the kernel does not look
// at, meets it at once.
TEST_F(DirCacheFSTest, AnAppendCutShortBySizeLimitKeepsAppending) {
  // chosen: far above what the cache's own files reach in this test, the
  // limit holds for every file of the process.
  constexpr off_t kLimit = off_t{16} << 20;
  constexpr std::string_view kPiece = "defgh";
  constexpr off_t kFits = 3;  // of kPiece: what is left below kLimit
  WriteFile(Path("f"));
  ASSERT_OK_AND_ASSIGN(FileDescriptor raw,
                       BackingOpenat(DirFd::Cwd(), Path("f"), O_WRONLY));
  ASSERT_THAT(BackingFtruncate(raw, kLimit - kFits), IsOk());
  ASSERT_THAT(SetAppendOnly(Path("f"), true), IsOk());
  std::string f_path = Path("f");
  absl::Cleanup writable = [&] {
    EXPECT_THAT(SetAppendOnly(f_path, false), IsOk());
  };
  Start();
  ASSERT_OK_AND_ASSIGN(InodeId f, Id("f"));
  constexpr int kAppending = O_WRONLY | O_APPEND;
  auto [open, fh] = Open(f, kAppending);
  ASSERT_EQ(open.error, 0);
  Reply cut;
  Reply rest;
  {
    FileSizeLimit limit(static_cast<rlim_t>(kLimit));
    cut = Write(f, fh, kPiece, kLimit - kFits, 0, 0, 0, kAppending);
    rest = Write(f, fh, kPiece.substr(kFits), kLimit, 0, 0, 0, kAppending);
  }
  EXPECT_EQ(cut.error, 0);
  EXPECT_EQ(WrittenCount(cut), kFits);
  EXPECT_EQ(rest.error, -EFBIG);
  ASSERT_OK_AND_ASSIGN(off_t size, FileSize(Path("f")));
  EXPECT_EQ(size, kLimit) << "the bytes that fit were appended";

  ASSERT_THAT(SetAppendOnly(Path("f"), false), IsOk());
  ASSERT_THAT(BackingFtruncate(raw, kLimit - kFits), IsOk());
  ASSERT_THAT(SetAppendOnly(Path("f"), true), IsOk());
  {
    FileSizeLimit limit(static_cast<rlim_t>(kLimit));
    cut = Write(f, fh, kPiece, kLimit - kFits, 0, 0, FUSE_WRITE_CACHE,
                kAppending);
  }
  EXPECT_EQ(cut.error, -EFBIG);
  EXPECT_EQ(Release(f, fh).error, 0);
}

// --- FORGET reconciliation ------------------------------------------------
//
// A store through a shared writable mapping after the last close reaches
// the backing file with no request at all (passthrough's mapping holds
// only the backing file), after the last RELEASE recorded the attributes.
// When the kernel lets go of such an inode (its last FORGET), dcfs re-reads
// its attributes; if they changed, as a mutation (durably dirty first), so
// that a power loss cannot keep the new attributes and lose the stores.
// The harness stands for the stores with writes to the backing file.

TEST_F(DirCacheFSTest, LastForgetOfAWrittenFileReconcilesItsAttributes) {
  WriteFile(Path("f"));
  Start();
  auto [lookup, entry] = Lookup(kRootInode, "f");
  ASSERT_EQ(lookup.error, 0);
  const InodeId f = static_cast<InodeId>(entry.nodeid);
  auto [open, fh] = Open(f, O_RDWR);
  ASSERT_EQ(open.error, 0);
  ASSERT_EQ(Release(f, fh).error, 0);
  ASSERT_THAT(SyncWhole(ctx_), IsOk());  // A sync point: f is clean.
  ASSERT_THAT(Dirty(), Not(Contains(f)));
  ASSERT_OK_AND_ASSIGN(CachedAttr before, GetAttr(ctx_, f));
  // Kept unknown until the last FORGET.
  ASSERT_FALSE(before.valid);

  // Trace validation (formal/README.md): the reconciliation is a file's
  // mutation and refresh, outside any request, which no directory's trace
  // may show a change for.
  StartTrace();
  AppendToFile(Path("f"), "stored");  // The mapping's stores.
  Forget(f, 1);
  ASSERT_OK_AND_ASSIGN(CachedAttr after, GetAttr(ctx_, f));
  EXPECT_TRUE(after.valid);
  EXPECT_EQ(after.st.st_size, 6);
  // Recorded as a mutation records: dirty until a sync point covers it.
  EXPECT_THAT(Dirty(), Contains(f));
  EXPECT_THAT(SyncWhole(ctx_), IsOk());
  EXPECT_THAT(Dirty(), Not(Contains(f)));

  // Once is enough: forgotten again (after a new lookup) with no writable
  // open meanwhile, it is not looked at again.
  ASSERT_EQ(Lookup(kRootInode, "f").first.error, 0);
  AppendToFile(Path("f"), "more");  // Behind dcfs's back now.
  Forget(f, 1);
  ASSERT_OK_AND_ASSIGN(CachedAttr later, GetAttr(ctx_, f));
  EXPECT_EQ(later.st.st_size, 6);
  EXPECT_THAT(Dirty(), Not(Contains(f)));
}

// What the kernel caches from dcfs never expires: every change comes through
// dcfs, which drops what it changes (formal/kcache.tla's KernelServesCurrent,
// MC_kcache.cfg, with nothing expiring). A name, a missing name and the
// attributes of a file nobody writes are replied with the longest timeout
// libfuse can send, ULONG_MAX seconds and 999999999 ns, its reply for an
// infinite one (lib/fuse_lowlevel.c:calc_timeout_sec and calc_timeout_nsec,
// libfuse 3.18.2), which the kernel never reaches
// (test/qemu/guest/kernel_facts_test.cc's
// FuseTimeoutFactsTest.TheLongestTimeoutHasNotEndedAtTheNextWalk).
TEST_F(DirCacheFSTest, NamesAndAttributesAreRepliedWithTheLongestTimeout) {
  WriteFile(Path("f"));
  Start();
  constexpr std::tuple<uint64_t, uint32_t> kLongest(
      std::numeric_limits<uint64_t>::max(), 999'999'999);
  auto [lookup, entry] = Lookup(kRootInode, "f");
  ASSERT_EQ(lookup.error, 0);
  EXPECT_EQ(std::make_tuple(entry.entry_valid, entry.entry_valid_nsec),
            kLongest);
  EXPECT_EQ(std::make_tuple(entry.attr_valid, entry.attr_valid_nsec), kLongest);

  auto [negative, missing] = Lookup(kRootInode, "missing");
  ASSERT_EQ(negative.error, 0);
  ASSERT_EQ(missing.nodeid, 0u) << "a negative entry";
  EXPECT_EQ(std::make_tuple(missing.entry_valid, missing.entry_valid_nsec),
            kLongest);

  struct fuse_getattr_in in = {};
  std::string body;
  AppendBytes(body, in);
  Reply getattr = Send(FUSE_GETATTR, entry.nodeid, body);
  ASSERT_EQ(getattr.error, 0);
  struct fuse_attr_out out{};
  ASSERT_GE(getattr.payload.size(), sizeof(out));
  ReadBytes(getattr.payload, out);
  EXPECT_EQ(std::make_tuple(out.attr_valid, out.attr_valid_nsec), kLongest);

  ASSERT_OK_AND_ASSIGN(auto listed, PlusEntries(kRootInode));
  ASSERT_TRUE(listed.contains("f"));
  const struct fuse_entry_out &plus = listed.at("f");
  EXPECT_EQ(std::make_tuple(plus.entry_valid, plus.entry_valid_nsec), kLongest);
  EXPECT_EQ(std::make_tuple(plus.attr_valid, plus.attr_valid_nsec), kLongest);
}

// A writable MAP_SHARED mapping outlives its open (formal/kcache.tla's
// unknown_until_forget): the kernel may store to the
// file with no request until its last FORGET. Until then each attribute
// reply carries a zero timeout and reads the backing, and the row stays
// unknown; a removed object, which has left written_, is replied with a
// zero timeout too. The harness stands for the stores with writes to the
// backing file; what a stat through the kernel shows is test/qemu/guest/
// kernel_cache_test.cc's.
TEST_F(DirCacheFSTest, AWrittenFilesAttributesAreAskedForUntilItsLastForget) {
  WriteFile(Path("f"));
  Start();
  auto [lookup, entry] = Lookup(kRootInode, "f");
  ASSERT_EQ(lookup.error, 0);
  InodeId f = static_cast<InodeId>(entry.nodeid);
  auto timeout_of = [&](InodeId id) {
    struct fuse_getattr_in in = {};
    std::string body;
    AppendBytes(body, in);
    Reply reply = Send(FUSE_GETATTR, static_cast<uint64_t>(id), body);
    struct fuse_attr_out out{};
    EXPECT_EQ(reply.error, 0);
    EXPECT_GE(reply.payload.size(), sizeof(out));
    if (reply.payload.size() >= sizeof(out)) {
      ReadBytes(reply.payload, out);
    }
    return std::make_tuple(out.attr_valid, out.attr_valid_nsec, out.attr.size);
  };
  // The longest timeout (NamesAndAttributesAreRepliedWithTheLongestTimeout).
  constexpr uint64_t kLongest = std::numeric_limits<uint64_t>::max();
  constexpr uint32_t kLongestNs = 999'999'999;
  EXPECT_EQ(timeout_of(f), std::make_tuple(kLongest, kLongestNs, 0u));
  auto [open, fh] = Open(f, O_RDWR);
  ASSERT_EQ(open.error, 0);
  ASSERT_EQ(Release(f, fh).error, 0);

  EXPECT_EQ(timeout_of(f), std::make_tuple(0u, 0u, 0u));
  AppendToFile(Path("f"), "stored");  // The mapping's store.
  EXPECT_EQ(timeout_of(f), std::make_tuple(0u, 0u, 6u));
  ASSERT_OK_AND_ASSIGN(CachedAttr unknown, GetAttr(ctx_, f));
  EXPECT_FALSE(unknown.valid);

  Forget(f, 1);
  ASSERT_OK_AND_ASSIGN(CachedAttr current, GetAttr(ctx_, f));
  EXPECT_TRUE(current.valid);
  EXPECT_EQ(current.st.st_size, 6);
  EXPECT_EQ(timeout_of(f), std::make_tuple(kLongest, kLongestNs, 6u));

  // Removed while open for writing, released with the kernel still holding
  // it: a removed object, answered from its held descriptor.
  ASSERT_EQ(Lookup(kRootInode, "f").first.error, 0);
  auto [reopen, refh] = Open(f, O_RDWR);
  ASSERT_EQ(reopen.error, 0);
  ASSERT_EQ(Unlink(kRootInode, "f").error, 0);
  ASSERT_EQ(Release(f, refh).error, 0);
  ASSERT_TRUE(Book()->IsRemoved(f));
  EXPECT_EQ(timeout_of(f), std::make_tuple(0u, 0u, 6u));
}

// A written file listed again after its close (here a readdirplus of its
// directory, whose listing went incomplete): the listing's record of it
// stays unknown too (Context::written), so a later store shows.
TEST_F(DirCacheFSTest, AWrittenFileListedAfterItsCloseStaysUnknown) {
  ASSERT_THAT(BackingMkdirat(DirFd::Cwd(), Path("d"), 0755), IsOk());
  WriteFile(Path("d/f"));
  Start();
  ASSERT_OK_AND_ASSIGN(InodeId d, Id("d"));
  auto [lookup, entry] = Lookup(d, "f");
  ASSERT_EQ(lookup.error, 0);
  InodeId f = static_cast<InodeId>(entry.nodeid);
  auto [open, fh] = Open(f, O_RDWR);
  ASSERT_EQ(open.error, 0);
  ASSERT_EQ(Release(f, fh).error, 0);
  ASSERT_THAT(MarkDirComplete(ctx_, d, false), IsOk());
  ASSERT_THAT(List(d, true),
              IsOkAndHolds(UnorderedElementsAre(".", "..", "f")));
  ASSERT_OK_AND_ASSIGN(CachedAttr listed, GetAttr(ctx_, f));
  EXPECT_FALSE(listed.valid);

  AppendToFile(Path("d/f"), "stored");  // The mapping's store.

  EXPECT_EQ(Getattr(f).second.size, 6u);
}

// Past the held-descriptor cap a written file's attribute requests read
// the backing by handle until its last FORGET, recording nothing: no
// transaction each.
TEST_F(DirCacheFSTest, PastTheCapAWrittenFilesGetattrRecordsNothing) {
  WriteFile(Path("f"));
  options_.max_held_fds = 0;
  Start();
  auto [lookup, entry] = Lookup(kRootInode, "f");
  ASSERT_EQ(lookup.error, 0);
  InodeId f = static_cast<InodeId>(entry.nodeid);
  auto [open, fh] = Open(f, O_RDWR);
  ASSERT_EQ(open.error, 0);
  ASSERT_EQ(Release(f, fh).error, 0);
  AppendToFile(Path("f"), "stored");
  counter_.Reset();

  auto [getattr, attr] = Getattr(f);

  ASSERT_EQ(getattr.error, 0);
  EXPECT_EQ(attr.size, 6u);
  EXPECT_EQ(counter_.counts().transactions, 0);
  ASSERT_OK_AND_ASSIGN(CachedAttr row, GetAttr(ctx_, f));
  EXPECT_FALSE(row.valid);
}

// A file that is gone from the backing filesystem by the time of its last
// FORGET: the re-read finds its handle stale and forgets the row, as any
// open by handle would.
TEST_F(DirCacheFSTest, LastForgetOfARemovedWrittenFileForgetsItsRow) {
  WriteFile(Path("f"));
  Start();
  auto [lookup, entry] = Lookup(kRootInode, "f");
  ASSERT_EQ(lookup.error, 0);
  const InodeId f = static_cast<InodeId>(entry.nodeid);
  auto [open, fh] = Open(f, O_RDWR);
  ASSERT_EQ(open.error, 0);
  ASSERT_EQ(Release(f, fh).error, 0);
  ASSERT_THAT(BackingUnlinkat(DirFd::Cwd(), Path("f"), 0),
              IsOk());  // Behind dcfs's back.
  Forget(f, 1);
  EXPECT_THAT(GetAttr(ctx_, f).status(),
              ::absl_testing::StatusIs(absl::StatusCode::kNotFound));
}

// Without a held descriptor (none could be opened at its last close: here
// the descriptor limit), the last FORGET still makes the attributes
// unknown and the inode durably dirty, with no backing I/O; the next
// access re-reads them.
TEST_F(DirCacheFSTest, LastForgetWithoutAHeldDescriptorMarksUnknown) {
  WriteFile(Path("f"));
  Start();
  auto [lookup, entry] = Lookup(kRootInode, "f");
  ASSERT_EQ(lookup.error, 0);
  const InodeId f = static_cast<InodeId>(entry.nodeid);
  // Before the open: the release closes the open's write descriptor before it
  // would open one to hold.
  ASSERT_OK_AND_ASSIGN(int lowest_free, LowestFreeDescriptor());
  auto [open, fh] = Open(f, O_RDWR);
  ASSERT_EQ(open.error, 0);
  ASSERT_OK_AND_ASSIGN(struct rlimit saved, syscalls::getrlimit(RLIMIT_NOFILE));
  struct rlimit tight = saved;
  tight.rlim_cur = static_cast<rlim_t>(lowest_free);
  ASSERT_THAT(syscalls::setrlimit(RLIMIT_NOFILE, tight), IsOk());
  Reply release = Release(f, fh);  // Cannot hold a descriptor now.
  ASSERT_THAT(syscalls::setrlimit(RLIMIT_NOFILE, saved), IsOk());
  ASSERT_EQ(release.error, 0);
  ASSERT_THAT(SyncWhole(ctx_), IsOk());  // A sync point: f is clean.
  ASSERT_THAT(Dirty(), Not(Contains(f)));
  Forget(f, 1);
  ASSERT_OK_AND_ASSIGN(CachedAttr attr, GetAttr(ctx_, f));
  EXPECT_FALSE(attr.valid);
  EXPECT_THAT(Dirty(), Contains(f));
}

// Held descriptors stop at Options::max_held_fds (review M-1), leaving the
// rest of the descriptor limit to requests: with the limit a few above the
// cap, opens of other files still succeed after more files than that were
// written. A written file beyond the cap holds nothing (its last FORGET is
// the phase 1 alone), and a FORGET gives its held descriptor's place back.
TEST_F(DirCacheFSTest, HeldDescriptorsStopAtTheCap) {
  constexpr int kCap = 2;
  constexpr int kWritten = kCap + 6;
  constexpr int kReaders = 3;
  for (int i = 0; i < kWritten; ++i) WriteFile(Path(absl::StrCat("w", i)));
  for (int i = 0; i < kReaders; ++i) WriteFile(Path(absl::StrCat("r", i)));
  WriteFile(Path("later"));
  options_.max_held_fds = kCap;
  Start();
  auto lookup = [&](std::string_view name) {
    auto [reply, entry] = Lookup(kRootInode, name);
    EXPECT_EQ(reply.error, 0) << name;
    return static_cast<InodeId>(entry.nodeid);
  };
  std::vector<InodeId> written, readers;
  for (int i = 0; i < kWritten; ++i) {
    written.push_back(lookup(absl::StrCat("w", i)));
  }
  for (int i = 0; i < kReaders; ++i) {
    readers.push_back(lookup(absl::StrCat("r", i)));
  }
  const InodeId later = lookup("later");

  ASSERT_OK_AND_ASSIGN(struct rlimit saved, syscalls::getrlimit(RLIMIT_NOFILE));
  struct rlimit tight = saved;
  ASSERT_OK_AND_ASSIGN(tight.rlim_cur, LimitThatLeaves(kCap + kReaders + 2));
  ASSERT_THAT(syscalls::setrlimit(RLIMIT_NOFILE, tight), IsOk());
  std::vector<std::pair<InodeId, uint64_t>> opened;
  for (InodeId id : written) {
    auto [open, fh] = Open(id, O_RDWR);
    EXPECT_EQ(open.error, 0);
    if (fh != 0) {
      EXPECT_EQ(Release(id, fh).error, 0);
    }
  }
  for (InodeId id : readers) {
    auto [open, fh] = Open(id, O_RDONLY);
    EXPECT_EQ(open.error, 0)
        << "open of reader " << id << " with " << kWritten << " files written";
    if (fh != 0) opened.emplace_back(id, fh);
  }
  for (auto [id, fh] : opened) EXPECT_EQ(Release(id, fh).error, 0);
  ASSERT_THAT(syscalls::setrlimit(RLIMIT_NOFILE, saved), IsOk());

  // Within the cap: held, so its FORGET re-reads through it, and finds it
  // unchanged.
  ASSERT_THAT(SyncWhole(ctx_), IsOk());
  Forget(written[0], 1);
  EXPECT_THAT(Dirty(), Not(Contains(written[0])));
  ASSERT_OK_AND_ASSIGN(CachedAttr held, GetAttr(ctx_, written[0]));
  EXPECT_TRUE(held.valid);
  // Beyond it: nothing to re-read through, so the attributes stay unknown.
  Forget(written[kCap], 1);
  ASSERT_OK_AND_ASSIGN(CachedAttr unheld, GetAttr(ctx_, written[kCap]));
  EXPECT_FALSE(unheld.valid);
  // written[0]'s FORGET gave its place back: a file written now is held.
  auto [open, fh] = Open(later, O_RDWR);
  ASSERT_EQ(open.error, 0);
  ASSERT_EQ(Release(later, fh).error, 0);
  AppendToFile(Path("later"), "stored");
  Forget(later, 1);
  ASSERT_OK_AND_ASSIGN(CachedAttr refreshed, GetAttr(ctx_, later));
  EXPECT_TRUE(refreshed.valid);
  EXPECT_EQ(refreshed.st.st_size, 6);
}

// The reserve is half the limit, but at least 16Ki and at most 64Ki: a
// container's 64Ki limit still holds half of it.
TEST(DefaultMaxHeldFdsTest, LeavesAReserve) {
  EXPECT_EQ(DirCacheFS::DefaultMaxHeldFds(1024), 0u);
  EXPECT_EQ(DirCacheFS::DefaultMaxHeldFds(16384), 0u);
  EXPECT_EQ(DirCacheFS::DefaultMaxHeldFds(20000), 3616u);
  EXPECT_EQ(DirCacheFS::DefaultMaxHeldFds(65536), 32768u);
  EXPECT_EQ(DirCacheFS::DefaultMaxHeldFds(131072), 65536u);
  EXPECT_EQ(DirCacheFS::DefaultMaxHeldFds(1048576), 983040u);
}

// Holding no descriptor at all (cap 0) disables the workaround: said once,
// at WARNING, when dcfs starts, with what it costs; not again at each
// release.
TEST_F(DirCacheFSTest, NoHeldDescriptorsIsAWarningAtStartup) {
  WriteFile(Path("f"));
  options_.max_held_fds = 0;
  WarningCapture capture;
  Start();
  auto said = [&](std::string_view text) {
    return absl::c_count_if(capture.lines, [&](const std::string &line) {
      return absl::StrContains(line, text);
    });
  };
  EXPECT_EQ(said("no descriptors on written files"), 1)
      << absl::StrJoin(capture.lines, "\n");
  auto [lookup, entry] = Lookup(kRootInode, "f");
  ASSERT_EQ(lookup.error, 0);
  const InodeId f = static_cast<InodeId>(entry.nodeid);
  for (int i = 0; i < 2; ++i) {
    auto [open, fh] = Open(f, O_RDWR);
    ASSERT_EQ(open.error, 0);
    ASSERT_EQ(Release(f, fh).error, 0);
  }
  EXPECT_EQ(said("hold a descriptor"), 0) << absl::StrJoin(capture.lines, "\n");
}

// A held descriptor is closed at the file's last FORGET, when dcfs removes
// the file (the removed record holds its own until the last FORGET), and at
// DESTROY: none outlives what it is held for.
TEST_F(DirCacheFSTest, HeldDescriptorsAreClosed) {
  WriteFile(Path("f"));
  WriteFile(Path("g"));
  WriteFile(Path("h"));
  Start();
  absl::btree_map<std::string, InodeId> ids;
  for (const char *name : {"f", "g", "h"}) {
    auto [reply, entry] = Lookup(kRootInode, name);
    ASSERT_EQ(reply.error, 0);
    ids[name] = static_cast<InodeId>(entry.nodeid);
  }
  auto write_file = [&](InodeId id) {
    auto [open, fh] = Open(id, O_RDWR);
    ASSERT_EQ(open.error, 0);
    ASSERT_EQ(Release(id, fh).error, 0);
  };
  const int base = OpenFdCount();
  write_file(ids["f"]);
  EXPECT_EQ(OpenFdCount(), base + 1);
  Forget(ids["f"], 1);
  EXPECT_EQ(OpenFdCount(), base) << "after the last FORGET";

  write_file(ids["g"]);
  ASSERT_EQ(Unlink(kRootInode, "g").error, 0);
  EXPECT_EQ(OpenFdCount(), base + 1) << "the removed record's alone";
  Forget(ids["g"], 1);
  EXPECT_EQ(OpenFdCount(), base) << "after the removed file's last FORGET";

  write_file(ids["h"]);
  EXPECT_EQ(OpenFdCount(), base + 1);
  EXPECT_EQ(Send(FUSE_DESTROY, 0, "").error, 0);
  EXPECT_EQ(OpenFdCount(), base) << "after DESTROY";
}

// Counts phase 1s: each is a transaction, durable (a WAL fsync) unless
// every inode it names is already durably dirty.
class CountMutations : public ProtocolEvents {
 public:
  void MutationBegun(Context &, IdsFn ids, bool synced) override {
    ++begun;
    if (synced) ++synced_begun;
    ids([&](InodeId) { ++ids_named; });
  }
  int begun = 0;
  int synced_begun = 0;
  int ids_named = 0;
};

// The written files of one FORGET batch are recorded in one transaction at
// normal durability, with no phase 1: each file's record (through its held
// descriptor, if any: here one has none, past the cap), its unseen store's
// mark and the end of its written hold (formal/dcfs_atime.tla, FForget;
// review M-1: not one durable transaction each).
TEST_F(DirCacheFSTest, ForgetBatchRecordsInOneTransaction) {
  options_.max_held_fds = 2;
  std::vector<std::string> names = {"a", "b", "c"};
  for (const std::string &name : names) WriteFile(Path(name));
  Start();
  std::vector<InodeId> ids;
  for (const std::string &name : names) {
    auto [reply, entry] = Lookup(kRootInode, name);
    ASSERT_EQ(reply.error, 0);
    const InodeId id = static_cast<InodeId>(entry.nodeid);
    ids.push_back(id);
    auto [open, fh] = Open(id, O_RDWR);
    ASSERT_EQ(open.error, 0);
    ASSERT_EQ(Release(id, fh).error, 0);
  }
  ASSERT_THAT(SyncWhole(ctx_), IsOk());  // A sync point: all clean.
  AppendToFile(Path("b"), "stored");
  CountMutations count;
  observers_->Add(&count);
  counter_.Reset();
  BatchForget({{ids[0], 1}, {ids[1], 1}, {ids[2], 1}});
  observers_->Remove(&count);
  EXPECT_EQ(count.begun, 0);
  EXPECT_EQ(counter_.counts().transactions, 1);
  EXPECT_EQ(counter_.counts().durable_transactions, 0);
  for (size_t i = 0; i < ids.size(); ++i) {
    ASSERT_OK_AND_ASSIGN(CachedAttr attr, GetAttr(ctx_, ids[i]));
    EXPECT_EQ(attr.valid, i < 2) << names[i];
    // a is unchanged since its release, b was stored to, and c, with no
    // descriptor, cannot be read.
    EXPECT_THAT(DirtyReason(ids[i]),
                IsOkAndHolds(i == 0 ? std::nullopt
                                    : std::optional<std::string>("store")));
    EXPECT_THAT(HeldWritten(ids[i]), IsOkAndHolds(std::nullopt));
  }
  ASSERT_OK_AND_ASSIGN(CachedAttr b, GetAttr(ctx_, ids[1]));
  EXPECT_EQ(b.st.st_size, 6);
}

// A file written again after its last close keeps the descriptor it
// holds (no reopen): one that cannot be opened now (EMFILE) does not cost
// the one it has.
TEST_F(DirCacheFSTest, WrittenAgainKeepsItsHeldDescriptor) {
  WriteFile(Path("f"));
  Start();
  auto [lookup, entry] = Lookup(kRootInode, "f");
  ASSERT_EQ(lookup.error, 0);
  const InodeId f = static_cast<InodeId>(entry.nodeid);
  auto [first, first_fh] = Open(f, O_RDWR);
  ASSERT_EQ(first.error, 0);
  ASSERT_EQ(Release(f, first_fh).error, 0);  // Held from here.
  auto [again, again_fh] = Open(f, O_RDWR);
  ASSERT_EQ(again.error, 0);
  ASSERT_OK_AND_ASSIGN(struct rlimit saved, syscalls::getrlimit(RLIMIT_NOFILE));
  ASSERT_OK_AND_ASSIGN(int lowest_free, LowestFreeDescriptor());
  struct rlimit tight = saved;
  tight.rlim_cur = static_cast<rlim_t>(lowest_free);
  ASSERT_THAT(syscalls::setrlimit(RLIMIT_NOFILE, tight), IsOk());
  Reply release = Release(f, again_fh);  // No new descriptor possible.
  ASSERT_THAT(syscalls::setrlimit(RLIMIT_NOFILE, saved), IsOk());
  ASSERT_EQ(release.error, 0);
  ASSERT_THAT(SyncWhole(ctx_), IsOk());
  AppendToFile(Path("f"), "stored");
  Forget(f, 1);
  ASSERT_OK_AND_ASSIGN(CachedAttr attr, GetAttr(ctx_, f));
  EXPECT_TRUE(attr.valid);
  EXPECT_EQ(attr.st.st_size, 6);
}

// At unmount the kernel sends no FORGETs: a written file the kernel still
// held is reconciled at DESTROY instead.
TEST_F(DirCacheFSTest, DestroyReconcilesWrittenFiles) {
  WriteFile(Path("f"));
  Start();
  auto [lookup, entry] = Lookup(kRootInode, "f");
  ASSERT_EQ(lookup.error, 0);
  const InodeId f = static_cast<InodeId>(entry.nodeid);
  auto [open, fh] = Open(f, O_RDWR);
  ASSERT_EQ(open.error, 0);
  ASSERT_EQ(Release(f, fh).error, 0);
  AppendToFile(Path("f"), "stored");
  EXPECT_EQ(Send(FUSE_DESTROY, 0, "").error, 0);
  ASSERT_OK_AND_ASSIGN(CachedAttr after, GetAttr(ctx_, f));
  EXPECT_TRUE(after.valid);
  EXPECT_EQ(after.st.st_size, 6);
  EXPECT_THAT(Dirty(), Contains(f));
}

// A close(2) of a program's writable open is one on the backing where that can
// fail (BackingFilesystem::flushes_at_close), and its error is the program's.
TEST_F(DirCacheFSTest, ACloseTellsWhatTheBackingsTells) {
  WriteFile(Path("f"));
  Start();
  auto [lookup, entry] = Lookup(kRootInode, "f");
  ASSERT_EQ(lookup.error, 0);
  InodeId f = static_cast<InodeId>(entry.nodeid);
  auto [opened_w, writer] = Open(f, O_WRONLY);
  ASSERT_EQ(opened_w.error, 0);
  auto [opened_r, reader] = Open(f, O_RDONLY);
  ASSERT_EQ(opened_r.error, 0);

  BackingCalls calls;
  observers_->Add(&calls);
  ASSERT_FALSE(ctx_.filesystem.flushes_at_close) << "ext4 has no flush";
  EXPECT_EQ(Flush(f, writer).error, 0);
  EXPECT_THAT(calls.calls, IsEmpty());

  ctx_.filesystem.flushes_at_close = true;
  EXPECT_EQ(Flush(f, reader).error, 0);
  EXPECT_THAT(calls.calls, IsEmpty()) << "a reader's close writes nothing";
  CloseFailure() = ENOSPC;
  EXPECT_EQ(Flush(f, writer).error, -ENOSPC);
  EXPECT_EQ(CloseFailure(), 0) << "the close did not come";
  EXPECT_EQ(Flush(f, writer).error, 0);
  EXPECT_THAT(calls.calls, ElementsAre("FlushFd", "FlushFd"));
  observers_->Remove(&calls);
  // What a sync point of dcfs's was told in its place, each close tells until
  // an fsync has.
  ASSERT_THAT(MarkSyncFailed(ctx_, f, EIO), IsOk());
  EXPECT_EQ(Flush(f, writer).error, -EIO);
  EXPECT_EQ(Flush(f, writer).error, -EIO);
  EXPECT_EQ(Fsync(f, writer).error, -EIO);
  EXPECT_EQ(Flush(f, writer).error, 0);
  EXPECT_EQ(Release(f, writer).error, 0);
  EXPECT_EQ(Release(f, reader).error, 0);
}

// The descriptor that writes is the only one that is closed while there is a
// writer: any other's close would send the writers' data and be told its error
// in their place (fs/nfs/nfs4file.c:nfs4_file_flush, Linux v7.3-rc7). So
// neither a later open for writing nor an fallocate opens one, with passthrough
// too. (An open can be refused by a file's mode alone there:
// BackingFilesystem::has_inode_flags.)
TEST_F(DirCacheFSTest, NoOtherCloseIsToldAWritersError) {
  WriteFile(Path("f"));
  Start();
  auto [lookup, entry] = Lookup(kRootInode, "f");
  ASSERT_EQ(lookup.error, 0);
  InodeId f = static_cast<InodeId>(entry.nodeid);
  ctx_.filesystem.flushes_at_close = true;
  ctx_.filesystem.has_inode_flags = false;
  Passthrough().enabled = true;
  auto [appends, appender] = Open(f, O_WRONLY | O_APPEND);
  ASSERT_EQ(appends.error, 0);
  ASSERT_EQ(Passthrough().asked, 1);

  BackingCalls calls;
  observers_->Add(&calls);
  auto [opened, writer] = Open(f, O_WRONLY);
  ASSERT_EQ(opened.error, 0);
  EXPECT_EQ(Fallocate(f, writer, 0, 0, 1).error, 0);
  EXPECT_THAT(calls.calls, Not(Contains("ReopenFd")));
  observers_->Remove(&calls);

  CloseFailure() = ENOSPC;
  EXPECT_EQ(Flush(f, appender).error, -ENOSPC);
  EXPECT_NE(FailedClosesFlags() & O_ACCMODE, O_RDONLY);
  EXPECT_EQ(Release(f, appender).error, 0);
  EXPECT_EQ(Release(f, writer).error, 0);
}

// A filesystem dcfs has no choices of its own for may have both the flags and a
// close that tells a write's error (an overlayfs's is its upper layer's:
// fs/overlayfs/file.c:ovl_flush, Linux v7.3-rc7). There each open for writing
// asks, an append-only file opens for appending alone, and the error that the
// asking open's close is told is the writers' at theirs.
TEST_F(DirCacheFSTest, AnOpenForWritingAsksWhereAClosesErrorCounts) {
  WriteFile(Path("f"));
  Start();
  ASSERT_OK_AND_ASSIGN(InodeId f, Id("f"));
  ctx_.filesystem.flushes_at_close = true;
  int flags = 0;
  ASSERT_OK_AND_ASSIGN(FileDescriptor raw_fd,
                       BackingOpenat(DirFd::Cwd(), Path("f"), O_RDONLY));
  ASSERT_THAT(BackingIoctl<FS_IOC_GETFLAGS>(raw_fd, &flags), IsOk());
  absl::Cleanup unflag = [&] {
    EXPECT_THAT(BackingIoctl<FS_IOC_SETFLAGS>(raw_fd, &flags), IsOk());
  };
  int append_only = flags | FS_APPEND_FL;
  ASSERT_THAT(BackingIoctl<FS_IOC_SETFLAGS>(raw_fd, &append_only), IsOk());
  OutOfBand(f);

  auto [appends, appender] = Open(f, O_WRONLY | O_APPEND);
  ASSERT_EQ(appends.error, 0);
  EXPECT_EQ(Open(f, O_WRONLY).first.error, -EPERM);

  CloseFailure() = ENOSPC;
  auto [also_appends, other] = Open(f, O_WRONLY | O_APPEND);
  ASSERT_EQ(also_appends.error, 0);
  ASSERT_EQ(CloseFailure(), 0) << "nothing was closed";
  EXPECT_EQ(Flush(f, appender).error, -ENOSPC);
  EXPECT_EQ(Release(f, appender).error, 0);
  EXPECT_EQ(Release(f, other).error, 0);
}

// ... and no error but the close's: with one descriptor left, which the asking
// open takes, nothing says that data was lost.
TEST_F(DirCacheFSTest, AnOpenForWritingWithTheLastDescriptorLosesNoData) {
  WriteFile(Path("f"));
  Start();
  ASSERT_OK_AND_ASSIGN(InodeId f, Id("f"));
  ctx_.filesystem.flushes_at_close = true;
  auto [first, writer] = Open(f, O_WRONLY);
  ASSERT_EQ(first.error, 0);
  ASSERT_OK_AND_ASSIGN(struct rlimit saved, syscalls::getrlimit(RLIMIT_NOFILE));
  struct rlimit tight = saved;
  ASSERT_OK_AND_ASSIGN(tight.rlim_cur, LimitThatLeaves(1));
  ASSERT_THAT(syscalls::setrlimit(RLIMIT_NOFILE, tight), IsOk());
  auto [second, other] = Open(f, O_WRONLY);
  ASSERT_THAT(syscalls::setrlimit(RLIMIT_NOFILE, saved), IsOk());
  ASSERT_EQ(second.error, 0);
  EXPECT_EQ(Flush(f, writer).error, 0);
  EXPECT_EQ(Release(f, writer).error, 0);
  EXPECT_EQ(Release(f, other).error, 0);
}

// With passthrough an fallocate and a copy open the file for the one call, and
// the backing decides anew. A file made append-only since the program opened it
// still preallocates; a copy to it dcfs leaves to the kernel (EOPNOTSUPP),
// whose open file may write where a new one may not. An immutable one takes
// neither.
TEST_F(DirCacheFSTest, AFlagSetSinceTheOpenDecidesAnAllocationAndACopy) {
  WriteFile(Path("f"), "data");
  WriteFile(Path("source"), "copy");
  Start();
  ASSERT_OK_AND_ASSIGN(InodeId f, Id("f"));
  ASSERT_OK_AND_ASSIGN(InodeId source, Id("source"));
  Passthrough().enabled = true;
  auto [reads, reader] = Open(source, O_RDONLY);
  ASSERT_EQ(reads.error, 0);
  auto [writes, writer] = Open(f, O_RDWR);
  ASSERT_EQ(writes.error, 0);
  int flags = 0;
  ASSERT_OK_AND_ASSIGN(FileDescriptor raw_fd,
                       BackingOpenat(DirFd::kCwd, Path("f"), O_RDONLY));
  ASSERT_THAT(BackingIoctl<FS_IOC_GETFLAGS>(raw_fd, &flags), IsOk());
  absl::Cleanup unflag = [&] {
    EXPECT_THAT(BackingIoctl<FS_IOC_SETFLAGS>(raw_fd, &flags), IsOk());
  };
  auto set = [&](int flag) {
    int with = flags | flag;
    return BackingIoctl<FS_IOC_SETFLAGS>(raw_fd, &with).status();
  };

  ASSERT_THAT(set(FS_APPEND_FL), IsOk());
  EXPECT_EQ(Fallocate(f, writer, 0, 0, 1).error, 0);
  EXPECT_EQ(CopyFileRange(source, reader, f, writer, 4), -EOPNOTSUPP);

  ASSERT_THAT(set(FS_IMMUTABLE_FL), IsOk());
  EXPECT_EQ(Fallocate(f, writer, 0, 0, 1).error, -EPERM);
  EXPECT_EQ(CopyFileRange(source, reader, f, writer, 4), -EPERM);

  EXPECT_EQ(ReadWholeFile(Path("f")), "data");
  EXPECT_EQ(Release(f, writer).error, 0);
  EXPECT_EQ(Release(source, reader).error, 0);
}

// Without passthrough the write descriptor of an appending open, which a copy
// may not go to, gives way to that of a later open that does not append.
TEST_F(DirCacheFSTest, ACopyGoesToAFileThatAnAppenderOpenedFirst) {
  WriteFile(Path("f"), "data");
  WriteFile(Path("source"), "copy");
  Start();
  ASSERT_OK_AND_ASSIGN(InodeId f, Id("f"));
  ASSERT_OK_AND_ASSIGN(InodeId source, Id("source"));
  auto [reads, reader] = Open(source, O_RDONLY);
  ASSERT_EQ(reads.error, 0);
  auto [appends, appender] = Open(f, O_WRONLY | O_APPEND);
  ASSERT_EQ(appends.error, 0);
  auto [writes, writer] = Open(f, O_WRONLY);
  ASSERT_EQ(writes.error, 0);
  EXPECT_EQ(CopyFileRange(source, reader, f, writer, 4), 4);
  EXPECT_EQ(ReadWholeFile(Path("f")), "copy");
  EXPECT_EQ(Release(f, writer).error, 0);
  EXPECT_EQ(Release(f, appender).error, 0);
  EXPECT_EQ(Release(source, reader).error, 0);
}

// An O_TMPFILE open whose file dcfs cannot open again to read (one descriptor
// for the directory and one for the file are left, and no third) fails, and
// leaves nothing open.
TEST_F(DirCacheFSTest, ATmpfileWithoutADescriptorToReadItFails) {
  Start();
  ASSERT_EQ(Tmpfile(kRootInode, O_RDWR).reply.error, 0);
  ASSERT_OK_AND_ASSIGN(struct rlimit saved, syscalls::getrlimit(RLIMIT_NOFILE));
  struct rlimit tight = saved;
  ASSERT_OK_AND_ASSIGN(tight.rlim_cur, LimitThatLeaves(2));
  int before = OpenFdCount();
  BackingCalls calls;
  observers_->Add(&calls);
  ASSERT_THAT(syscalls::setrlimit(RLIMIT_NOFILE, tight), IsOk());
  Created created = Tmpfile(kRootInode, O_RDWR);
  ASSERT_THAT(syscalls::setrlimit(RLIMIT_NOFILE, saved), IsOk());
  observers_->Remove(&calls);
  EXPECT_EQ(created.reply.error, -EMFILE);
  EXPECT_THAT(calls.calls, Contains("ReopenFd"));
  EXPECT_EQ(OpenFdCount(), before);
}

// An open for writing waits for the holder of a lease on the file to give it
// up, as natively, unless the program asked not to wait (O_NONBLOCK:
// fs/locks.c:__break_lease, Linux v7.3-rc7).
TEST_F(DirCacheFSTest, AnOpenForWritingWaitsForALeaseUnlessAskedNotTo) {
  WriteFile(Path("f"));
  Start();
  ASSERT_OK_AND_ASSIGN(InodeId f, Id("f"));
  ASSERT_OK_AND_ASSIGN(FileDescriptor holder,
                       BackingOpenat(DirFd::Cwd(), Path("f"), O_RDONLY));
  // (The signal of the lease's break would end the test.)
  ASSERT_THAT(syscalls::fcntl<F_SETSIG>(holder, SignalIgnoredByDefault()),
              IsOk());
  ASSERT_THAT(syscalls::fcntl<F_SETLEASE>(holder, F_RDLCK), IsOk());
  EXPECT_EQ(Open(f, O_WRONLY | O_NONBLOCK).first.error, -EAGAIN);
  // The holder, for an open that will wait.
  WriteReopenHook() = [&](int flags) {
    if ((flags & O_NONBLOCK) != 0) return;
    EXPECT_THAT(syscalls::fcntl<F_SETLEASE>(holder, F_UNLCK), IsOk());
  };
  auto [open, fh] = Open(f, O_WRONLY);
  EXPECT_EQ(open.error, 0);
  if (open.error == 0) EXPECT_EQ(Release(f, fh).error, 0);
}

// An open of access mode 3, which may neither read nor write
// (include/linux/fs.h:OPEN_FMODE, Linux v7.3-rc7) but is asked for both rights,
// does not carry the writes of another.
TEST_F(DirCacheFSTest, AWriterBesideAnOpenOfModeThreeWrites) {
  WriteFile(Path("f"));
  Start();
  ASSERT_OK_AND_ASSIGN(InodeId f, Id("f"));
  auto [neither, neither_fh] = Open(f, O_ACCMODE);
  ASSERT_EQ(neither.error, 0);
  auto [writes, writer] = Open(f, O_WRONLY);
  ASSERT_EQ(writes.error, 0);
  EXPECT_EQ(Write(f, writer, "x", 0).error, 0);
  EXPECT_EQ(Release(f, writer).error, 0);
  EXPECT_EQ(Release(f, neither_fh).error, 0);
  EXPECT_EQ(ReadWholeFile(Path("f")), "x");
}

// A server that refuses root a file's writing, and not its reading, is named in
// the log, once.
TEST_F(DirCacheFSTest, AServerThatRefusesRootAWriteIsLogged) {
  WriteFile(Path("f"));
  Start();
  ASSERT_OK_AND_ASSIGN(InodeId f, Id("f"));
  ctx_.filesystem.checks_the_requester = true;
  AllLogCapture capture;
  WriteReopenFailure() = EACCES;
  EXPECT_EQ(Open(f, O_WRONLY).first.error, -EACCES);
  EXPECT_EQ(capture.Count(absl::LogSeverity::kError, "no_root_squash"), 1)
      << capture.Dump();
}

// A FORGET of part of a written file's lookups keeps its held descriptor:
// a store after it is seen at the last FORGET.
TEST_F(DirCacheFSTest, NonFinalForgetKeepsTheHeldDescriptor) {
  WriteFile(Path("f"));
  Start();
  StartTrace();
  auto [lookup, entry] = Lookup(kRootInode, "f");
  ASSERT_EQ(lookup.error, 0);
  ASSERT_EQ(Lookup(kRootInode, "f").first.error, 0);
  const InodeId f = static_cast<InodeId>(entry.nodeid);
  auto [open, fh] = Open(f, O_RDWR);
  ASSERT_EQ(open.error, 0);
  ASSERT_EQ(Release(f, fh).error, 0);
  ASSERT_THAT(SyncWhole(ctx_), IsOk());  // A sync point: f is clean.
  Forget(f, 1);
  EXPECT_THAT(Dirty(), Not(Contains(f)));  // Not reconciled yet.
  AppendToFile(Path("f"), "stored");       // The mapping's stores.
  Forget(f, 1);
  ASSERT_OK_AND_ASSIGN(CachedAttr attr, GetAttr(ctx_, f));
  EXPECT_TRUE(attr.valid);
  EXPECT_EQ(attr.st.st_size, 6);
  EXPECT_THAT(Dirty(), Contains(f));
}

// Every file gets passthrough, whatever its mode, from an open, a create or
// an O_TMPFILE: the kernel's SETATTR before a passthrough write
// removes setuid and setgid (EmptySetattrOfAFileOpenForWriting...), so no
// mode needs dcfs's own write path.
TEST_F(DirCacheFSTest, PassthroughForEveryMode) {
  struct Case {
    std::string name;
    mode_t mode;
  };
  Case cases[] = {
      {.name = "suid_sgid", .mode = 06666},
      {.name = "suid_sgid_gx", .mode = 06676},
      {.name = "sgid", .mode = 02666},
      {.name = "suid", .mode = 04666},
      {.name = "plain", .mode = 0666},
  };
  for (const Case &c : cases) {
    WriteFile(Path(c.name), "data");
    CHECK_OK(BackingFchmodat(DirFd::Cwd(), Path(c.name), c.mode, 0));
  }
  Start();
  Passthrough().enabled = true;
  auto backing_id_of = [](const Reply &reply) {
    struct fuse_open_out out{};
    EXPECT_GE(reply.payload.size(), sizeof(out));
    ReadBytes(reply.payload, out);
    return out.backing_id;
  };
  for (const Case &c : cases) {
    SCOPED_TRACE(c.name);
    ASSERT_OK_AND_ASSIGN(InodeId f, Id(c.name));
    auto [ro, ro_fh] = Open(f, O_RDONLY);
    auto [rw, rw_fh] = Open(f, O_WRONLY);
    ASSERT_EQ(ro.error, 0);
    ASSERT_EQ(rw.error, 0);
    EXPECT_GT(backing_id_of(ro), 0);
    EXPECT_EQ(backing_id_of(rw), backing_id_of(ro));
    EXPECT_EQ(Release(f, ro_fh).error, 0);
    EXPECT_EQ(Release(f, rw_fh).error, 0);
  }

  Created created = Create(kRootInode, "new", O_RDWR, 06666);
  ASSERT_EQ(created.reply.error, 0);
  EXPECT_GT(created.backing_id, 0);
  EXPECT_EQ(Release(created.id, created.fh).error, 0);

  Created tmpfile = Tmpfile(kRootInode, O_RDWR, 06666);
  ASSERT_EQ(tmpfile.reply.error, 0);
  EXPECT_GT(tmpfile.backing_id, 0);
  EXPECT_EQ(Release(tmpfile.id, tmpfile.fh).error, 0);
}

// A RELEASE says whether the open it ends could write (the lifetime model's
// argument of kReleased): 1 for a writable open, 0 for a read-only one, both
// when other opens remain and when it is the file's last.
TEST_F(DirCacheFSTest, ReleaseReportsWhetherTheOpenCouldWrite) {
  WriteFile(Path("f"));
  Start();
  ASSERT_OK_AND_ASSIGN(InodeId f, Id("f"));
  auto [ro, ro_fh] = Open(f, O_RDONLY);
  auto [rw, rw_fh] = Open(f, O_RDWR);
  auto [last, last_fh] = Open(f, O_RDONLY);
  ASSERT_EQ(ro.error, 0);
  ASSERT_EQ(rw.error, 0);
  ASSERT_EQ(last.error, 0);

  LifetimeSteps steps;
  ctx_.events = &steps;
  EXPECT_EQ(Release(f, ro_fh).error, 0);    // others remain
  EXPECT_EQ(Release(f, rw_fh).error, 0);    // others remain
  EXPECT_EQ(Release(f, last_fh).error, 0);  // the last, read-only
  auto [again, again_fh] = Open(f, O_RDWR);
  ASSERT_EQ(again.error, 0);
  EXPECT_EQ(Release(f, again_fh).error, 0);  // the last, writable
  ctx_.events = &NoProtocolEvents();
  std::vector<uint64_t> released;
  for (const auto &[step, arg] : steps.steps) {
    if (step == LifetimeStep::kReleased) released.push_back(arg);
  }
  EXPECT_THAT(released, ElementsAre(0u, 1u, 0u, 1u));
}

// The statx calls of a request, by whether a mutation was in flight (the
// request's own: the fixture runs one at a time); with `fail_at`, the
// in-flight one of that number fails with EIO. Installed as StatxHook
// until destroyed.
class InFlightStatx {
 public:
  InFlightStatx(const Context &ctx, int fail_at)
      : ctx_(ctx), fail_at_(fail_at) {
    Install();
  }
  ~InFlightStatx() { StatxHook() = {}; }
  InFlightStatx(const InFlightStatx &) = delete;
  InFlightStatx &operator=(const InFlightStatx &) = delete;
  InFlightStatx(InFlightStatx &&) = delete;
  InFlightStatx &operator=(InFlightStatx &&) = delete;

  int in_flight() const { return in_flight_; }
  // The calls made with none in flight after the failed one.
  int after_failure() const { return after_failure_; }

 private:
  void Install() {
    StatxHook() = [this] { Observe(); };
  }
  void Observe() {
    if (ctx_.fills.inflight.empty()) {
      if (failed_) ++after_failure_;
    } else if (++in_flight_ == fail_at_) {
      StatxFailure() = EIO;
      failed_ = true;
    }
    Install();
  }

  const Context &ctx_;
  const int fail_at_;
  int in_flight_ = 0;
  int after_failure_ = 0;
  bool failed_ = false;
};

// A truncate of a file open for writing whose security.capability is
// recorded absent: phase 1 forgets nothing for phase 3 to read back, and
// phase 3 has nothing to record (AttrChangePhase3's quiet branch, no
// transaction, no xattr read) and only reads the attributes, for the reply.
// If that read fails, the reply comes from a fresh read after the
// mutation's End (EntryAfterPhase2's fallback), and the mutation has Ended
// (formal/dcfs.tla's GuardsBalanced).
TEST_F(DirCacheFSTest, AQuietPhase3WhoseStatxFailsRepliesFromAFreshRead) {
  WriteFile(Path("f"), "data");
  Start();
  ASSERT_OK_AND_ASSIGN(InodeId f, Id("f"));
  auto [open, fh] = Open(f, O_RDWR);
  ASSERT_EQ(open.error, 0);
  ASSERT_EQ(Getxattr(f, "security.capability").error, -ENODATA);
  ASSERT_THAT(GetXattr(ctx_, f, "security.capability"),
              StatusIs(absl::StatusCode::kNotFound))
      << "recorded absent";
  auto set_size = [&](uint64_t size) {
    struct fuse_setattr_in in = {};
    in.valid = FATTR_SIZE;
    in.size = size;
    std::string body;
    AppendBytes(body, in);
    Reply reply = Send(FUSE_SETATTR, static_cast<uint64_t>(f), body);
    struct fuse_attr_out out{};
    if (reply.error == 0 && reply.payload.size() >= sizeof(out)) {
      ReadBytes(reply.payload, out);
    }
    return std::make_pair(reply, out.attr);
  };
  // The statx calls a truncate makes with its mutation in flight: phase
  // 3's is the last of them.
  int in_flight_calls = 0;
  {
    InFlightStatx counted(ctx_, /*fail_at=*/0);
    ASSERT_EQ(set_size(2).first.error, 0);
    in_flight_calls = counted.in_flight();
  }
  ASSERT_GT(in_flight_calls, 0);

  InFlightStatx failing(ctx_, in_flight_calls);
  // The xattr reads of phase 3 (ReadPhase3Xattr): none, as phase 1 gave it
  // nothing to read back, which is what sends phase 3 down the quiet
  // branch.
  CountBackingCalls xattr_reads("XattrOf");
  observers_->Add(&xattr_reads);
  auto [reply, attr] = set_size(1);
  observers_->Remove(&xattr_reads);
  EXPECT_EQ(xattr_reads.count, 0) << "phase 3 read an xattr back";
  EXPECT_THAT(GetXattr(ctx_, f, "security.capability"),
              StatusIs(absl::StatusCode::kNotFound))
      << "still recorded absent";
  EXPECT_EQ(reply.error, 0);
  EXPECT_EQ(failing.in_flight(), in_flight_calls);
  EXPECT_GT(failing.after_failure(), 0)
      << "the reply did not read the attributes afresh";
  EXPECT_EQ(attr.size, 1u);
  EXPECT_THAT(ctx_.fills.inflight, IsEmpty()) << "the truncate did not End";
  EXPECT_EQ(in_flight_at_reply_, 0u) << "the truncate replied before its End";
  EXPECT_EQ(Release(f, fh).error, 0);
}

// The reconciliation at a written file's last FORGET reports nothing when it
// goes well, and nothing when the row is already gone (invalidated meanwhile).
TEST_F(DirCacheFSTest, ForgetReconciliationsAreQuiet) {
  WriteFile(Path("f"));
  WriteFile(Path("g"));
  Start();
  std::array<InodeId, 2> ids = {};
  for (size_t i = 0; i < ids.size(); ++i) {
    auto [lookup, entry] = Lookup(kRootInode, i == 0 ? "f" : "g");
    ASSERT_EQ(lookup.error, 0);
    ids[i] = static_cast<InodeId>(entry.nodeid);
    auto [open, fh] = Open(ids[i], O_RDWR);
    ASSERT_EQ(open.error, 0);
    ASSERT_EQ(Release(ids[i], fh).error, 0);
  }
  ASSERT_THAT(SyncWhole(ctx_), IsOk());

  // f's attributes changed behind the mapping: reconciled and recorded.
  AppendToFile(Path("f"), "stored");
  {
    WarningCapture capture;
    Forget(ids[0], 1);
    EXPECT_THAT(capture.lines, testing::IsEmpty())
        << absl::StrJoin(capture.lines, "\n");
  }
  ASSERT_OK_AND_ASSIGN(CachedAttr attr, GetAttr(ctx_, ids[0]));
  EXPECT_EQ(attr.st.st_size, 6);

  // g's row went: "gone already", not worth a warning.
  ASSERT_THAT(DeleteInode(ctx_, ids[1]), IsOk());
  {
    WarningCapture capture;
    Forget(ids[1], 1);
    EXPECT_THAT(capture.lines, testing::IsEmpty())
        << absl::StrJoin(capture.lines, "\n");
  }
}

// The open's reply carries the passthrough backing id the kernel granted
// (libfuse's fuse_reply_open), none when it refused; a second open of the
// file shares it and the last release closes it, once.
TEST_F(DirCacheFSTest, OpenRepliesWithTheGrantedBackingIdAndReleaseClosesIt) {
  WriteFile(Path("f"));
  Start();
  ASSERT_OK_AND_ASSIGN(InodeId f, Id("f"));
  auto backing_id_of = [](const Reply &reply) {
    struct fuse_open_out out{};
    EXPECT_GE(reply.payload.size(), sizeof(out));
    ReadBytes(reply.payload, out);
    return out.backing_id;
  };

  // Refused (the harness's own libfuse call fails): the fallback, no id.
  auto [refused, refused_fh] = Open(f, O_RDONLY);
  ASSERT_EQ(refused.error, 0);
  EXPECT_EQ(backing_id_of(refused), 0);
  ASSERT_EQ(Release(f, refused_fh).error, 0);

  Passthrough().enabled = true;
  // The lowest id there is: 0 means none, and every id above it is closed.
  Passthrough().next_id = 1;
  auto [first, first_fh] = Open(f, O_RDONLY);
  auto [second, second_fh] = Open(f, O_RDWR);
  ASSERT_EQ(first.error, 0);
  ASSERT_EQ(second.error, 0);
  const int id = backing_id_of(first);
  EXPECT_EQ(id, 1);
  EXPECT_EQ(backing_id_of(second), id);  // The shared one.
  ASSERT_EQ(Release(f, first_fh).error, 0);
  EXPECT_THAT(Passthrough().closed, testing::IsEmpty());
  ASSERT_EQ(Release(f, second_fh).error, 0);
  EXPECT_THAT(Passthrough().closed, ElementsAre(id));
}

// The kernel sends no FLUSH of a passthrough open where Flush would do nothing:
// of a reader's anywhere, and of a writer's where no close on the backing can
// fail. A declined open's is always sent, for the pages the kernel holds.
TEST_F(DirCacheFSTest, OnlyACloseThatCanTellAnErrorIsFlushed) {
  WriteFile(Path("f"));
  Start();
  ASSERT_OK_AND_ASSIGN(InodeId f, Id("f"));
  struct Variant {
    std::string_view name;
    bool passthrough;
    bool flushes_at_close;
    int flags;
    uint32_t open_flags;
  };
  constexpr Variant kVariants[] = {
      {.name = "declined",
       .passthrough = false,
       .flushes_at_close = false,
       .flags = O_RDWR,
       .open_flags = 0},
      {.name = "reader",
       .passthrough = true,
       .flushes_at_close = false,
       .flags = O_RDONLY,
       .open_flags = FOPEN_PASSTHROUGH | FOPEN_NOFLUSH},
      {.name = "writer",
       .passthrough = true,
       .flushes_at_close = false,
       .flags = O_RDWR,
       .open_flags = FOPEN_PASSTHROUGH | FOPEN_NOFLUSH},
      {.name = "nfs_reader",
       .passthrough = true,
       .flushes_at_close = true,
       .flags = O_RDONLY,
       .open_flags = FOPEN_PASSTHROUGH | FOPEN_NOFLUSH},
      {.name = "nfs_writer",
       .passthrough = true,
       .flushes_at_close = true,
       .flags = O_RDWR,
       .open_flags = FOPEN_PASSTHROUGH}};
  for (const Variant &v : kVariants) {
    SCOPED_TRACE(v.name);
    Passthrough().enabled = v.passthrough;
    ctx_.filesystem.flushes_at_close = v.flushes_at_close;
    auto [opened, fh] = Open(f, v.flags);
    ASSERT_EQ(opened.error, 0);
    struct fuse_open_out out{};
    ASSERT_GE(opened.payload.size(), sizeof(out));
    ReadBytes(opened.payload, out);
    EXPECT_EQ(out.open_flags, v.open_flags);
    EXPECT_EQ(Release(f, fh).error, 0);
  }
}

// While a file is open, each open of it is answered as the first was: with its
// backing id, or with none where the kernel refused it, though it would grant
// one by then. The kernel fails any other answer's open with EIO
// (fs/fuse/iomode.c:fuse_file_io_open, Linux v7.3-rc7), which the fake does
// not do: test/qemu/guest/per_open_flags_test.cc:PerOpenFlagsTest has the real
// one.
TEST_F(DirCacheFSTest, EveryOpenOfAFileOpenAlreadyHasItsBackingId) {
  WriteFile(Path("f"));
  Start();
  ASSERT_OK_AND_ASSIGN(InodeId f, Id("f"));
  Passthrough().enabled = true;
  auto open_with = [&](int flags) {
    auto [reply, fh] = Open(f, flags);
    EXPECT_EQ(reply.error, 0);
    struct fuse_open_out out{};
    EXPECT_GE(reply.payload.size(), sizeof(out));
    ReadBytes(reply.payload, out);
    return std::pair(out.backing_id, fh);
  };
  for (int refuse_errno : {ELOOP, 0}) {
    SCOPED_TRACE(refuse_errno);
    Passthrough().refuse_errno = refuse_errno;
    auto [first, first_fh] = open_with(O_RDONLY);
    EXPECT_EQ(first > 0, refuse_errno == 0);
    Passthrough().refuse_errno = 0;
    auto [second, second_fh] = open_with(O_WRONLY);
    EXPECT_EQ(second, first);
    ASSERT_EQ(Release(f, first_fh).error, 0);
    auto [third, third_fh] = open_with(O_RDWR);
    EXPECT_EQ(third, first);
    ASSERT_EQ(Release(f, second_fh).error, 0);
    ASSERT_EQ(Release(f, third_fh).error, 0);
  }
  // One registration was asked for each time the file was opened anew.
  EXPECT_EQ(Passthrough().asked, 2);
}

// An out-of-band change (unsupported: docs/design.md, "Out-of-band change
// detection"; row F3013): a hard link made behind dcfs to a file an open
// holds. In-band a CREATE never names an existing object (Create's comment
// cites the kernel). A CREATE without O_EXCL of the link's name warns once
// and joins the open as an OPEN does, leaving it intact: one shared backing
// file counting both opens, with the one passthrough registration, which
// the reply carries and the last release, not the first, closes. The
// release of the open that made the shared file comes first, and the
// create's open still changes the file through it (an fallocate: the kernel
// makes a write itself, fs/fuse/file.c:fuse_file_write_iter, Linux v7.3-rc7).
TEST_F(DirCacheFSTest, AnOutOfBandLinksCreateJoinsTheOpenFile) {
  WriteFile(Path("f"));
  Start();
  ASSERT_OK_AND_ASSIGN(InodeId f, Id("f"));
  Passthrough().enabled = true;
  auto [reader, reader_fh] = Open(f, O_RDONLY);
  ASSERT_EQ(reader.error, 0);
  ASSERT_EQ(Passthrough().asked, 1);
  int registered = Passthrough().next_id - 1;

  Created created;
  {
    WarningCapture capture;
    created = CreateReplacedByLink("g", "f", O_RDWR | O_CREAT);
    EXPECT_THAT(capture.lines,
                Contains(HasSubstr(absl::StrCat(
                             "inode ", f,
                             ": out-of-band change on the backing filesystem "
                             "(unsupported): the created name g in directory "
                             "1 is a link, made behind dcfs, to a file dcfs "
                             "has open; joining its opens")))
                    .Times(1));
  }
  ASSERT_EQ(created.reply.error, 0);
  EXPECT_EQ(created.id, f);
  EXPECT_EQ(created.backing_id, registered);
  EXPECT_EQ(Passthrough().asked, 1) << "no registration of its own";
  EXPECT_THAT(Book()->SharedFileOf(f), SharedFileCounting(2, 1));

  ASSERT_EQ(Release(f, reader_fh).error, 0);
  EXPECT_THAT(Passthrough().closed, IsEmpty());
  EXPECT_THAT(Book()->SharedFileOf(f), SharedFileCounting(1, 1));
  EXPECT_EQ(Fallocate(f, created.fh, 0, 0, 3).error, 0);
  ASSERT_EQ(Release(f, created.fh).error, 0);
  EXPECT_THAT(Passthrough().closed, ElementsAre(registered));
  EXPECT_FALSE(fs_->HasOpenFiles(f));
  EXPECT_EQ(ReadWholeFile(Path("f")), std::string(3, '\0'));
}

// The same out-of-band link's CREATE failing after it recorded the object
// (here a writable one whose phase 1, BeginWriting, the cache refuses: the
// reply is EEXIST) gives back only what it took: the other open keeps its
// shared backing file, its passthrough registration, its hold and the
// hold's held_inodes row, and its release ends them.
TEST_F(DirCacheFSTest, AnOutOfBandLinksFailedCreateLeavesTheOpenFile) {
  WriteFile(Path("f"));
  Start();
  ASSERT_OK_AND_ASSIGN(InodeId f, Id("f"));
  Passthrough().enabled = true;
  auto [reader, reader_fh] = Open(f, O_RDONLY);
  ASSERT_EQ(reader.error, 0);
  ASSERT_THAT(HeldRow(f), IsOkAndHolds(Ne(std::nullopt)));
  int registered = Passthrough().next_id - 1;
  // BeginWriting is the only writer of an unknown xattr row here.
  ASSERT_THAT(db_.Exec("CREATE TEMP TRIGGER no_unknown BEFORE INSERT ON "
                       "xattrs WHEN NEW.state = 'unknown' "
                       "BEGIN SELECT RAISE(ABORT, 'cache full'); END"),
              IsOk());

  EXPECT_EQ(CreateReplacedByLink("g", "f", O_RDWR | O_CREAT).reply.error,
            -EEXIST);
  ASSERT_THAT(db_.Exec("DROP TRIGGER no_unknown"), IsOk());
  EXPECT_EQ(Passthrough().asked, 1) << "no registration of its own";
  EXPECT_THAT(Passthrough().closed, IsEmpty());
  EXPECT_THAT(Book()->SharedFileOf(f), SharedFileCounting(1, 0));
  EXPECT_TRUE(ctx_.open_files->contains(f)) << "the reader's hold";
  EXPECT_FALSE(ctx_.open_for_write->contains(f));
  EXPECT_THAT(HeldRow(f), IsOkAndHolds(Ne(std::nullopt)));

  EXPECT_EQ(Release(f, reader_fh).error, 0);
  EXPECT_THAT(Passthrough().closed, ElementsAre(registered));
  EXPECT_FALSE(fs_->HasOpenFiles(f));
  EXPECT_THAT(HeldRow(f), IsOkAndHolds(::testing::Eq(std::nullopt)));
}

// A writable OPEN whose phase 1 fails gives back its hold with no read of its
// held_inodes row (GiveBackFailedOpen's HoldRow::kNotWritten: a writable open
// writes none, and its phase 1 rolled back). Here the table is away from the
// cold open on, so phase 1 fails, and a read of the row would fail too and keep
// the hold, with no open, as a failed last release's record does.
TEST_F(DirCacheFSTest, WritableOpenWhosePhase1FailsReadsNoHeldRow) {
  WriteFile(Path("f"));
  Start();
  ASSERT_OK_AND_ASSIGN(InodeId f, Id("f"));
  // The table's absence fails the request end's checks too: recorded.
  checker_->RecordViolations(true);
  OpenByHandleHook() = [&] {
    ASSERT_THAT(db_.Exec("ALTER TABLE held_inodes RENAME TO held_aside"),
                IsOk());
  };
  {
    WarningCapture capture;
    EXPECT_NE(Open(f, O_RDWR).first.error, 0);
    EXPECT_THAT(capture.lines,
                Not(Contains(HasSubstr("could not end the hold of inode"))));
  }
  ASSERT_THAT(db_.Exec("ALTER TABLE held_aside RENAME TO held_inodes"), IsOk());
  EXPECT_FALSE(ctx_.open_files->contains(f)) << "the hold it took is gone";
  auto [again, again_fh] = Open(f, O_RDWR);
  ASSERT_EQ(again.error, 0);
  EXPECT_EQ(Release(f, again_fh).error, 0);
  EXPECT_FALSE(ctx_.open_files->contains(f));
}

// The lines DirCacheFS logs about passthrough while it lives, at any severity.
class PassthroughLog : public absl::LogSink {
 public:
  PassthroughLog() { absl::AddLogSink(this); }
  PassthroughLog(const PassthroughLog &) = delete;
  PassthroughLog &operator=(const PassthroughLog &) = delete;
  PassthroughLog(PassthroughLog &&) = delete;
  PassthroughLog &operator=(PassthroughLog &&) = delete;
  ~PassthroughLog() override { absl::RemoveLogSink(this); }
  void Send(const absl::LogEntry &entry) override {
    if (absl::StrContains(entry.text_message(), "passthrough")) {
      lines.emplace_back(entry.text_message());
    }
  }
  std::vector<std::string> lines;
};

// A connection the kernel left passthrough off for refuses its first backing
// registration with EPERM (fs/fuse/backing.c:fuse_backing_open, Linux
// v7.3-rc7, for a daemon that holds CAP_SYS_ADMIN): dcfs says so once and
// asks no more, whatever the file, and every open is served by dcfs.
TEST_F(DirCacheFSTest, PassthroughOffIsLoggedOnceAndNotAskedForAgain) {
  for (std::string_view name : {"f", "g", "h"}) WriteFile(Path(name));
  Start();
  Passthrough().enabled = true;
  Passthrough().refuse_errno = EPERM;
  PassthroughLog log;
  for (std::string_view name : {"f", "g", "h"}) {
    SCOPED_TRACE(name);
    ASSERT_OK_AND_ASSIGN(InodeId id, Id(name));
    auto [open, fh] = Open(id, O_RDONLY);
    ASSERT_EQ(open.error, 0);
    struct fuse_open_out out{};
    ASSERT_GE(open.payload.size(), sizeof(out));
    ReadBytes(open.payload, out);
    EXPECT_EQ(out.backing_id, 0);
    EXPECT_EQ(Release(id, fh).error, 0);
  }
  // chosen: an ordinary file's mode.
  constexpr mode_t kNewFileMode = 0644;
  Created created = Create(kRootInode, "new", O_RDWR, kNewFileMode);
  ASSERT_EQ(created.reply.error, 0);
  EXPECT_EQ(created.backing_id, 0);
  EXPECT_EQ(Release(created.id, created.fh).error, 0);
  EXPECT_EQ(Passthrough().asked, 1);
  EXPECT_THAT(log.lines, ElementsAre(HasSubstr("the kernel left FUSE "
                                               "passthrough off for this "
                                               "connection")));
}

// A backing file the kernel refuses alone (ELOOP: its filesystem is stacked
// at or above the declared depth) is served by dcfs; the next file is still
// asked for, and the refusal is logged once, not per file.
TEST_F(DirCacheFSTest, ATooDeepBackingFileIsRefusedPerFileAndLoggedOnce) {
  for (std::string_view name : {"f", "g", "h"}) WriteFile(Path(name));
  Start();
  Passthrough().enabled = true;
  Passthrough().refuse_errno = ELOOP;
  PassthroughLog log;
  auto backing_id_of_open = [&](std::string_view name) {
    absl::StatusOr<InodeId> id = Id(name);
    EXPECT_THAT(id, IsOk());
    auto [open, fh] = Open(*id, O_RDONLY);
    EXPECT_EQ(open.error, 0);
    struct fuse_open_out out{};
    EXPECT_GE(open.payload.size(), sizeof(out));
    ReadBytes(open.payload, out);
    EXPECT_EQ(Release(*id, fh).error, 0);
    return out.backing_id;
  };
  EXPECT_EQ(backing_id_of_open("f"), 0);
  EXPECT_EQ(backing_id_of_open("g"), 0);
  Passthrough().refuse_errno = 0;
  EXPECT_GT(backing_id_of_open("h"), 0);
  EXPECT_EQ(Passthrough().asked, 3);
  EXPECT_THAT(log.lines,
              ElementsAre(HasSubstr("the kernel refused passthrough for a "
                                    "backing file stacked too deep")));
}

// A passthrough id that cannot be closed at the last release is reported;
// one that closes is not.
TEST_F(DirCacheFSTest, ReleaseReportsAFailedPassthroughClose) {
  WriteFile(Path("f"));
  Start();
  ASSERT_OK_AND_ASSIGN(InodeId f, Id("f"));
  Passthrough().enabled = true;
  for (bool fails : {false, true}) {
    Passthrough().close_fails = fails;
    auto [open, fh] = Open(f, O_RDONLY);
    ASSERT_EQ(open.error, 0);
    WarningCapture capture;
    EXPECT_EQ(Release(f, fh).error, 0);
    if (fails) {
      EXPECT_THAT(capture.lines,
                  ElementsAre(HasSubstr("closing passthrough backing id")));
    } else {
      EXPECT_THAT(capture.lines, testing::IsEmpty())
          << absl::StrJoin(capture.lines, "\n");
    }
  }
}

// The last writable release reads the attributes from the shared fd and
// records nothing; a failure of that read is logged and skips none of the
// release's teardown (the 2a4f672 regression: a failure returned before
// the refs dropped leaked the fd and the passthrough registration). Its
// statx is the release's first.
TEST_F(DirCacheFSTest, AFailedReadAtTheLastWritableReleaseLeaksNothing) {
  WriteFile(Path("f"));
  Start();
  ASSERT_OK_AND_ASSIGN(InodeId f, Id("f"));
  Passthrough().enabled = true;
  auto [open, fh] = Open(f, O_RDWR);
  ASSERT_EQ(open.error, 0);
  struct fuse_open_out out{};
  ASSERT_GE(open.payload.size(), sizeof(out));
  ReadBytes(open.payload, out);
  ASSERT_GT(out.backing_id, 0);
  ASSERT_TRUE(Book()->SharedFileOf(f).has_value());
  WarningCapture capture;
  StatxFailure() = EIO;

  EXPECT_EQ(Release(f, fh).error, 0);

  EXPECT_THAT(capture.lines,
              Contains(HasSubstr(absl::StrCat(
                  "Release: could not read the attributes of inode ", f))));
  EXPECT_THAT(Passthrough().closed, ElementsAre(out.backing_id));
  EXPECT_FALSE(fs_->HasOpenFiles(f));
  EXPECT_FALSE(Book()->SharedFileOf(f).has_value())
      << "the shared backing fd is torn down";
  EXPECT_EQ(Getattr(f).first.error, 0);
}

// The last release of a reader that cannot read the file's attributes says why.
TEST_F(DirCacheFSTest, AReadersLastReleaseSaysWhyItReadNoAttributes) {
  WriteFile(Path("f"));
  Start();
  ASSERT_OK_AND_ASSIGN(InodeId f, Id("f"));
  auto [open, fh] = Open(f, O_RDONLY);
  ASSERT_EQ(open.error, 0);
  WarningCapture capture;
  StatxFailure() = EIO;
  EXPECT_EQ(Release(f, fh).error, 0);
  EXPECT_THAT(capture.lines,
              ElementsAre(AllOf(HasSubstr("could not read the attributes of"),
                                HasSubstr("errno='EIO'"))));
}

// An open for writing that cannot read what the file was before its first write
// says so: its writes count as made, which costs a sync.
TEST_F(DirCacheFSTest, AnOpenForWritingSaysThatItCannotCompareLater) {
  WriteFile(Path("f"));
  Start();
  ASSERT_OK_AND_ASSIGN(InodeId f, Id("f"));
  AtBackingCall stat("StatFd", [](int /*n*/) { StatxFailure() = EIO; });
  observers_->Add(&stat);
  WarningCapture capture;
  auto [open, fh] = Open(f, O_RDWR);
  observers_->Remove(&stat);
  ASSERT_EQ(open.error, 0);
  EXPECT_THAT(capture.lines,
              ElementsAre(HasSubstr("before the first open for writing")));
  EXPECT_EQ(Release(f, fh).error, 0);
}

// An open that fails after the passthrough id was granted gives it back (a
// cold open: nothing else uses it) and keeps it when the failing open is
// one of several (a shared one: an earlier open still depends on it, and on
// the BackingFile).
TEST_F(DirCacheFSTest, FailedOpensGiveBackThePassthroughIdOnlyWhenTheyOwnIt) {
  WriteFile(Path("f"));
  Start();
  ASSERT_OK_AND_ASSIGN(InodeId f, Id("f"));
  Passthrough().enabled = true;
  int flags = 0;
  ASSERT_OK_AND_ASSIGN(FileDescriptor raw_fd,
                       BackingOpenat(DirFd::Cwd(), Path("f"), O_RDONLY));
  ASSERT_THAT(BackingIoctl<FS_IOC_GETFLAGS>(raw_fd, &flags), IsOk());
  const int immutable = flags | FS_IMMUTABLE_FL;
  ASSERT_THAT(BackingIoctl<FS_IOC_SETFLAGS>(raw_fd, &immutable), IsOk());
  OutOfBand(f);

  // Cold: the shared fd falls back to read-only, the writable check fails
  // (EPERM), and the id granted for it is closed again.
  EXPECT_EQ(Open(f, O_WRONLY).first.error, -EPERM);
  EXPECT_THAT(Passthrough().closed, ElementsAre(100));
  EXPECT_FALSE(fs_->HasOpenFiles(f));

  // Shared: a read-only open is outstanding; a failing writable one leaves
  // its id and its BackingFile alone.
  auto [ro, ro_fh] = Open(f, O_RDONLY);
  ASSERT_EQ(ro.error, 0);
  EXPECT_EQ(Open(f, O_WRONLY).first.error, -EPERM);
  EXPECT_THAT(Passthrough().closed, ElementsAre(100));  // Still just the first.
  EXPECT_TRUE(fs_->HasOpenFiles(f));
  EXPECT_EQ(Release(f, ro_fh).error, 0);
  EXPECT_THAT(Passthrough().closed, ElementsAre(100, 101));
  ASSERT_THAT(BackingIoctl<FS_IOC_SETFLAGS>(raw_fd, &flags), IsOk());
  OutOfBand(f);
}

// Whether an open file of `path` may write: then the kernel gives no read lease
// (fs/locks.c:check_conflicting_open, Linux v7.3-rc7), nor lets its program
// start.
absl::StatusOr<bool> HasAWriter(const std::string &path) {
  ASSIGN_OR_RETURN(FileDescriptor reader,
                   BackingOpenat(DirFd::Cwd(), path, O_RDONLY));
  absl::Status leased = syscalls::fcntl<F_SETLEASE>(reader, F_RDLCK);
  if (StatusToErrno(leased) == EAGAIN) return true;
  RETURN_IF_ERROR(leased);
  RETURN_IF_ERROR(syscalls::fcntl<F_SETLEASE>(reader, F_UNLCK));
  return false;
}

// A create's own open says that the file may be written. dcfs opens the file
// again for writing only where it keeps that descriptor: not with passthrough.
TEST_F(DirCacheFSTest, OnlyWithoutPassthroughACreateOpensTheFileToWriteToo) {
  Start();
  for (bool passthrough : {true, false}) {
    SCOPED_TRACE(passthrough);
    Passthrough().enabled = passthrough;
    BackingCalls calls;
    observers_->Add(&calls);
    Created created = Create(kRootInode, passthrough ? "passed" : "declined",
                             O_RDWR | O_CREAT);
    observers_->Remove(&calls);
    ASSERT_EQ(created.reply.error, 0);
    EXPECT_EQ(absl::c_count(calls.calls, "ReopenFd"), passthrough ? 0 : 1);
    EXPECT_EQ(Release(created.id, created.fh).error, 0);
  }
}

// Where the kernel opens the backing file for each open itself (passthrough,
// here the harness's, which opens nothing), dcfs holds nothing that may write,
// however the file came to be open for writing and after an fallocate or a copy
// that the kernel left to dcfs, too;
// without passthrough it does until the last RELEASE.
TEST_F(DirCacheFSTest, OnlyWithoutPassthroughDcfsHoldsAFileForWriting) {
  WriteFile(Path("opened"));
  WriteFile(Path("source"), "data");
  Start();
  ASSERT_OK_AND_ASSIGN(InodeId opened, Id("opened"));
  ASSERT_OK_AND_ASSIGN(InodeId source, Id("source"));
  for (bool passthrough : {true, false}) {
    std::string_view suffix = passthrough ? "passed" : "declined";
    SCOPED_TRACE(suffix);
    Passthrough().enabled = passthrough;
    std::string created_name = absl::StrCat("created_", suffix);
    std::string unnamed_name = absl::StrCat("unnamed_", suffix);
    auto [source_open, source_fh] = Open(source, O_RDONLY);
    ASSERT_EQ(source_open.error, 0);
    auto [open, open_fh] = Open(opened, O_RDWR);
    ASSERT_EQ(open.error, 0);
    Created created = Create(kRootInode, created_name, O_RDWR | O_CREAT);
    ASSERT_EQ(created.reply.error, 0);
    Created unnamed = Tmpfile(kRootInode, O_RDWR);
    ASSERT_EQ(unnamed.reply.error, 0);
    ASSERT_EQ(Link(unnamed.id, kRootInode, unnamed_name).error, 0);
    for (const auto &[name, id, fh] :
         {std::tuple{std::string("opened"), opened, open_fh},
          std::tuple{created_name, created.id, created.fh},
          std::tuple{unnamed_name, unnamed.id, unnamed.fh}}) {
      SCOPED_TRACE(name);
      EXPECT_THAT(HasAWriter(Path(name)), IsOkAndHolds(!passthrough));
      EXPECT_EQ(Fallocate(id, fh, 0, 0, 1).error, 0);
      EXPECT_THAT(HasAWriter(Path(name)), IsOkAndHolds(!passthrough));
      EXPECT_EQ(CopyFileRange(source, source_fh, id, fh, 4), 4);
      EXPECT_THAT(HasAWriter(Path(name)), IsOkAndHolds(!passthrough));
      EXPECT_EQ(Release(id, fh).error, 0);
      EXPECT_THAT(HasAWriter(Path(name)), IsOkAndHolds(false));
    }
    EXPECT_EQ(Release(source, source_fh).error, 0);
  }
}

// A failing open whose passthrough id cannot be given back logs that once,
// at ERROR, and still answers with the open's own error: the close is an
// undo, not the open's outcome. (The ReopenToWrite failure of a cold
// writable open on an immutable file, as above.)
TEST_F(DirCacheFSTest, AnOpensUndoThatCannotCloseItsIdLogsAndKeepsTheError) {
  WriteFile(Path("f"));
  Start();
  ASSERT_OK_AND_ASSIGN(InodeId f, Id("f"));
  Passthrough().enabled = true;
  Passthrough().close_fails = true;
  int flags = 0;
  ASSERT_OK_AND_ASSIGN(FileDescriptor raw_fd,
                       BackingOpenat(DirFd::Cwd(), Path("f"), O_RDONLY));
  ASSERT_THAT(BackingIoctl<FS_IOC_GETFLAGS>(raw_fd, &flags), IsOk());
  int immutable = flags | FS_IMMUTABLE_FL;
  ASSERT_THAT(BackingIoctl<FS_IOC_SETFLAGS>(raw_fd, &immutable), IsOk());
  OutOfBand(f);
  WarningCapture capture;

  EXPECT_EQ(Open(f, O_WRONLY).first.error, -EPERM);

  EXPECT_THAT(Passthrough().closed, ElementsAre(100));
  EXPECT_THAT(capture.errors,
              ElementsAre(HasSubstr("closing passthrough backing id 100")));
  EXPECT_FALSE(fs_->HasOpenFiles(f));
  ASSERT_THAT(BackingIoctl<FS_IOC_SETFLAGS>(raw_fd, &flags), IsOk());
  OutOfBand(f);
}

// A writable open whose phase 1 fails gives its passthrough id back too.
TEST_F(DirCacheFSTest, WritableOpenWhosePhase1FailsClosesItsPassthroughId) {
  WriteFile(Path("f"));
  Start();
  ASSERT_OK_AND_ASSIGN(InodeId f, Id("f"));
  Passthrough().enabled = true;
  OpenByHandleHook() = [&] {
    ASSERT_THAT(db_.Exec("PRAGMA query_only = 1"), IsOk());
  };
  auto [open, fh] = Open(f, O_RDWR);
  ASSERT_THAT(db_.Exec("PRAGMA query_only = 0"), IsOk());
  EXPECT_NE(open.error, 0);
  EXPECT_THAT(Passthrough().closed, ElementsAre(100));
  EXPECT_FALSE(fs_->HasOpenFiles(f));
}

// Without passthrough for a file (the harness's passthrough_open fails:
// ENOTTY), the kernel sends READ and dcfs serves it from the backing file.
TEST_F(DirCacheFSTest, ReadWithoutPassthroughReadsTheBackingFile) {
  WriteFile(Path("f"));
  AppendToFile(Path("f"), "hello world");
  Start();
  ASSERT_OK_AND_ASSIGN(InodeId f, Id("f"));
  auto [open, fh] = Open(f, O_RDONLY);
  ASSERT_EQ(open.error, 0);
  struct fuse_open_out out{};
  ASSERT_GE(open.payload.size(), sizeof(out));
  ReadBytes(open.payload, out);
  EXPECT_EQ(out.backing_id, 0);
  auto fuse_read = [&](uint64_t offset, uint32_t size) {
    struct fuse_read_in in = {};
    in.fh = fh;
    in.offset = offset;
    in.size = size;
    return Send(FUSE_READ, static_cast<uint64_t>(f), FuseBody(in));
  };
  Reply middle = fuse_read(6, 5);
  EXPECT_EQ(middle.error, 0);
  EXPECT_EQ(middle.payload, "world");
  Reply whole = fuse_read(0, 4096);
  EXPECT_EQ(whole.error, 0);
  EXPECT_EQ(whole.payload, "hello world");
  Reply past_end = fuse_read(100, 10);
  EXPECT_EQ(past_end.error, 0);
  EXPECT_EQ(past_end.payload, "");
  EXPECT_EQ(Release(f, fh).error, 0);
}

// A declined READ or WRITE whose flags carry O_DIRECT goes through a
// descriptor of the open's own, reopened from the shared one with the
// request's access mode (DirCacheFS::IoFd), and that reopen is an open
// the backing may refuse: here, of a file made immutable after its
// writable open, with EPERM. Natively the descriptor opened before the
// flag reads on after an F_SETFL O_DIRECT. This pins a difference that
// docs/plan/notes/per-open-flags.md records ("Left as they were"), not a
// goal.
TEST_F(DirCacheFSTest, ADirectReadOrWriteWhoseReopenTheBackingRefusesFails) {
  constexpr std::string_view kData = "hello world";
  WriteFile(Path("f"), kData);
  Start();
  ASSERT_OK_AND_ASSIGN(InodeId f, Id("f"));
  auto [open, fh] = Open(f, O_RDWR);
  ASSERT_EQ(open.error, 0);
  ASSERT_OK_AND_ASSIGN(FileDescriptor native,
                       BackingOpenat(DirFd::Cwd(), Path("f"), O_RDWR));
  int flags = 0;
  ASSERT_THAT(BackingIoctl<FS_IOC_GETFLAGS>(native, &flags), IsOk());
  int immutable = flags | FS_IMMUTABLE_FL;
  ASSERT_THAT(BackingIoctl<FS_IOC_SETFLAGS>(native, &immutable), IsOk());
  OutOfBand(f);
  absl::Cleanup mutable_again = [&] {
    EXPECT_THAT(BackingIoctl<FS_IOC_SETFLAGS>(native, &flags), IsOk());
    OutOfBand(f);
  };

  // The backing's own answer.
  ASSERT_OK_AND_ASSIGN(int native_flags, syscalls::fcntl<F_GETFL>(native));
  EXPECT_THAT(syscalls::fcntl<F_SETFL>(native, native_flags | O_DIRECT),
              IsOk());
  // chosen: a page, the most any block device asks of a direct buffer's
  // address (block/blk-settings.c:blk_validate_limits, Linux v7.3-rc7).
  constexpr size_t kAlignment = 4096;
  std::unique_ptr<char[], decltype(&std::free)> buf(
      static_cast<char *>(std::aligned_alloc(kAlignment, kAlignment)),
      &std::free);
  EXPECT_THAT(BackingPread(native, buf.get(), kAlignment, 0),
              IsOkAndHolds(kData.size()));

  auto fuse_read = [&](int request_flags) {
    struct fuse_read_in in = {};
    in.fh = fh;
    in.offset = 0;
    in.size = kAlignment;
    in.flags = static_cast<uint32_t>(request_flags);
    return Send(FUSE_READ, static_cast<uint64_t>(f), FuseBody(in));
  };
  Reply buffered = fuse_read(O_RDWR);
  EXPECT_EQ(buffered.error, 0);
  EXPECT_EQ(buffered.payload, kData);
  EXPECT_EQ(fuse_read(O_RDWR | O_DIRECT).error, -EPERM);
  // A WRITE's reopen is refused the same way.
  struct fuse_write_in write_in = {};
  write_in.fh = fh;
  write_in.offset = 0;
  write_in.size = static_cast<uint32_t>(kData.size());
  write_in.flags = O_RDWR | O_DIRECT;
  std::string write_body;
  AppendBytes(write_body, write_in);
  write_body.append(kData);
  EXPECT_EQ(Send(FUSE_WRITE, static_cast<uint64_t>(f), write_body).error,
            -EPERM);
  std::move(mutable_again).Invoke();
  EXPECT_EQ(Release(f, fh).error, 0);
}

// Nor does any other request on an open file's data, or its end. (A copy names
// two opens.)
TEST_F(DirCacheFSTest, ARequestOfAnUnknownOpenIsRefused) {
  constexpr uint64_t kUnknownHandle = 999;
  WriteFile(Path("f"), "data");
  Start();
  ASSERT_OK_AND_ASSIGN(InodeId f, Id("f"));
  auto [open, fh] = Open(f, O_RDWR);
  ASSERT_EQ(open.error, 0);
  int internal = -StatusToErrno(absl::InternalError("RET_CHECK"));
  struct fuse_read_in read = {};
  read.fh = kUnknownHandle;
  read.size = 1;
  EXPECT_EQ(Send(FUSE_READ, static_cast<uint64_t>(f), FuseBody(read)).error,
            internal);
  struct fuse_lseek_in seek = {};
  seek.fh = kUnknownHandle;
  seek.whence = SEEK_DATA;
  EXPECT_EQ(Send(FUSE_LSEEK, static_cast<uint64_t>(f), FuseBody(seek)).error,
            internal);
  EXPECT_EQ(Write(f, kUnknownHandle, "x", 0).error, internal);
  EXPECT_EQ(CopyFileRange(f, kUnknownHandle, f, fh, 1), internal);
  EXPECT_EQ(CopyFileRange(f, fh, f, kUnknownHandle, 1), internal);
  EXPECT_EQ(Flush(f, kUnknownHandle).error, internal);
  EXPECT_EQ(Release(f, kUnknownHandle).error, internal);
  EXPECT_TRUE(fs_->HasOpenFiles(f));
  ASSERT_EQ(Release(f, fh).error, 0);
}

}  // namespace
}  // namespace dcfs
