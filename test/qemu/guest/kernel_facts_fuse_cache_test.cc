// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
// What the kernel keeps of a FUSE server's replies, what makes it drop it, and
// which changes of a directory it sends while one of them is unanswered: what
// dcfs's infinite timeouts and its handlers of name changes rest on. The server
// is fusewire/testonly/raw_fuse.h, mounted with dcfs's timeouts; no dcfs. Read
// at Linux v6.12, v6.18 and v7.3, and run on each.
#include <asm-generic/errno.h>
#include <fcntl.h>
#include <linux/fs.h>
#include <linux/fuse.h>
#include <linux/stat.h>
#include <sched.h>
#include <sys/mman.h>
#include <sys/mount.h>  // IWYU pragma: keep (MS_* macros)
#include <sys/poll.h>
#include <sys/stat.h>

#include <array>
#include <cerrno>
#include <cstddef>
#include <cstdint>
#include <future>
#include <memory>
#include <optional>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

#include "absl/base/nullability.h"
#include "absl/cleanup/cleanup.h"
#include "absl/container/btree_set.h"
#include "absl/functional/any_invocable.h"
#include "absl/functional/function_ref.h"
#include "absl/status/status.h"
#include "absl/status/status_macros.h"
#include "absl/status/status_matchers.h"
#include "absl/status/statusor.h"
#include "absl/strings/str_cat.h"
#include "absl/time/time.h"
#include "bedrock/backing_syscalls.h"
#include "bedrock/fd.h"
#include "bedrock/ioctl_fuse_backing_open.h"  // IWYU pragma: keep
#include "bedrock/ioctl_requests.h"           // IWYU pragma: keep
#include "bedrock/status.h"
#include "bedrock/syscalls.h"
#include "bedrock/syscalls_process.h"
#include "bedrock/testonly/assert_ok_and_assign.h"
#include "bedrock/testonly/files.h"
#include "bedrock/testonly/syscalls_extra.h"
#include "fusewire/fuse_wire.h"
#include "fusewire/testonly/raw_fuse.h"
#include "gmock/gmock.h"
#include "gtest/gtest.h"
#include "test/qemu/guest/guest.h"

namespace dcfs {
namespace {

using ::absl_testing::IsOk;
using ::absl_testing::IsOkAndHolds;
using ::testing::ElementsAre;
using ::testing::IsEmpty;
using ::testing::Not;
using ::testing::SizeIs;

constexpr mode_t kPrivateMode = 0600;
constexpr mode_t kPrivateDirMode = 0700;
// The size of the server's file, and one it did not have.
constexpr off_t kOldSize = kFileSize;
constexpr off_t kNewSize = 12345;
constexpr size_t kReadSize = 100;

// FUSE_NOTIFY_INVAL_INODE of `node` with a negative offset, as dcfs sends it
// (SessionLoop::DropAttributes): the kernel's answer to the write.
absl::Status DropAttributes(const RawFuse &fuse, uint64_t node) {
  WireBytes<kFuseInvalInodeSize> message =
      EncodeInvalInode(node, /*offset=*/-1, /*length=*/0);
  return BackingWrite(fuse.device(), message.data(), message.size()).status();
}

// The opcodes read since `from` that ask or change something of a name, an
// object's attributes or its data; not those of a close and not a FORGET.
std::vector<std::string> Asked(const RawFuse &fuse, size_t from) {
  std::vector<std::string> asked;
  for (const DecodedRequest &request : fuse.Decoded(from)) {
    switch (request.header.opcode) {
      case FUSE_LOOKUP:
        asked.emplace_back("LOOKUP");
        break;
      case FUSE_GETATTR:
        asked.emplace_back("GETATTR");
        break;
      case FUSE_OPEN:
        asked.emplace_back("OPEN");
        break;
      case FUSE_READ:
        asked.emplace_back("READ");
        break;
      case FUSE_CREATE:
        asked.emplace_back("CREATE");
        break;
      case FUSE_WRITE:
        asked.emplace_back("WRITE");
        break;
      case FUSE_FSYNC:
        asked.emplace_back("FSYNC");
        break;
      case FUSE_FALLOCATE:
        asked.emplace_back("FALLOCATE");
        break;
      case FUSE_COPY_FILE_RANGE:
      case FUSE_COPY_FILE_RANGE_64:
        asked.emplace_back("COPY");
        break;
      default:
        break;
    }
  }
  return asked;
}

// The ids of the requests of `opcode` read since `from`.
std::vector<uint64_t> UniquesOf(const RawFuse &fuse, size_t from,
                                uint32_t opcode) {
  std::vector<uint64_t> uniques;
  for (const DecodedRequest &request : fuse.Decoded(from)) {
    if (request.header.opcode == opcode) {
      uniques.push_back(request.header.unique);
    }
  }
  return uniques;
}

// The size alone: a read makes the access time stale, which a stat of every
// field then asks for (fs/fuse/dir.c:fuse_invalidate_atime).
absl::StatusOr<off_t> SizeOf(const std::string &path) {
  ASSIGN_OR_RETURN(struct statx st,
                   BackingStatx(DirFd::kCwd, path, 0, STATX_SIZE));
  return static_cast<off_t>(st.stx_size);
}

// Closes `file` while the server answers: a close waits for the reply to its
// FLUSH.
void Close(RawFuse &fuse, FileDescriptor &file) {
  EXPECT_THAT(fuse.Serve([&] { return file.Close(); }), IsOk());
}

absl::Status CreateFile(const std::string &path) {
  return BackingOpenat(DirFd::kCwd, path, O_CREAT | O_WRONLY, kPrivateMode)
      .status();
}

absl::Status MakeDir(const std::string &path) {
  return BackingMkdirat(DirFd::kCwd, path, kPrivateDirMode);
}

absl::Status MakeLink(const std::string &from, const std::string &to) {
  return BackingLinkat(DirFd::kCwd, from, DirFd::kCwd, to, 0);
}

absl::Status MakeSymlink(const std::string &path) {
  return BackingSymlinkat("t", DirFd::kCwd, path);
}

absl::Status MakeNode(const std::string &path) {
  return BackingMknodat(DirFd::kCwd, path, S_IFREG | kPrivateMode, 0);
}

absl::Status Rename(const std::string &from, const std::string &to) {
  return BackingRenameat2(DirFd::kCwd, from, DirFd::kCwd, to, 0);
}

// ---------------------------------------------------------------------------
// FUSE_NOTIFY_INVAL_INODE with a negative offset
// ---------------------------------------------------------------------------

// It drops the attributes, whose timeout has not ended, and not the name or the
// data (fs/fuse/inode.c:fuse_reverse_inval_inode: fuse_invalidate_attr, and
// pages only for an offset of 0 or more).
TEST(FuseInvalInodeFactsTest, ANegativeOffsetDropsTheAttributesAlone) {
  ASSERT_OK_AND_ASSIGN(
      std::unique_ptr<RawFuse> fuse,
      RawFuse::Mount("inval_attributes", {.dcfs_policy = true}));
  std::string path = fuse->In("f");
  auto size = [&] { return SizeOf(path); };
  ASSERT_THAT(fuse->Serve(size), IsOkAndHolds(kOldSize));
  ASSERT_OK_AND_ASSIGN(FileDescriptor file, fuse->Serve([&] {
    return BackingOpenat(DirFd::kCwd, path, O_RDONLY);
  }));
  absl::Cleanup close = [&] { Close(*fuse, file); };
  auto read = [&] {
    std::string bytes(kReadSize, '\0');
    return BackingPread(file, bytes.data(), bytes.size(), 0);
  };
  ASSERT_THAT(fuse->Serve(read), IsOkAndHolds(kReadSize));

  size_t kept = fuse->LogSize();
  EXPECT_THAT(fuse->Serve(size), IsOkAndHolds(kOldSize));
  EXPECT_THAT(fuse->Serve(read), IsOkAndHolds(kReadSize));
  EXPECT_THAT(Asked(*fuse, kept), IsEmpty());

  ASSERT_THAT(DropAttributes(*fuse, kFile), IsOk());
  size_t dropped = fuse->LogSize();
  EXPECT_THAT(fuse->Serve(read), IsOkAndHolds(kReadSize));
  EXPECT_THAT(Asked(*fuse, dropped), IsEmpty());
  EXPECT_THAT(fuse->Serve(size), IsOkAndHolds(kOldSize));
  EXPECT_THAT(Asked(*fuse, dropped), ElementsAre("GETATTR"));
}

// A file attribute set (FS_IOC_SETFLAGS) drops no attribute the kernel keeps
// (fs/fuse/ioctl.c:fuse_fileattr_set, fs/file_attr.c:vfs_fileattr_set),
// though it changes the ctime.
TEST(FuseInvalInodeFactsTest, AFileAttributeSetKeepsTheAttributes) {
  ASSERT_OK_AND_ASSIGN(std::unique_ptr<RawFuse> fuse,
                       RawFuse::Mount("fileattr_keeps", {.dcfs_policy = true}));
  std::string path = fuse->In("f");
  auto size = [&] { return SizeOf(path); };
  ASSERT_THAT(fuse->Serve(size), IsOkAndHolds(kOldSize));
  ASSERT_OK_AND_ASSIGN(FileDescriptor file, fuse->Serve([&] {
    return BackingOpenat(DirFd::kCwd, path, O_RDONLY);
  }));
  absl::Cleanup close = [&] { Close(*fuse, file); };
  int flags = FS_NOATIME_FL;
  ASSERT_THAT(fuse->Serve([&] {
    return BackingIoctl<FS_IOC_SETFLAGS>(file, &flags).status();
  }),
              IsOk());
  size_t set = fuse->LogSize();
  EXPECT_THAT(fuse->Serve(size), IsOkAndHolds(kOldSize));
  EXPECT_THAT(Asked(*fuse, set), IsEmpty());
}

// A GETATTR the server had read before the notification is not kept, whatever
// timeout its reply gives: the notification moves the inode's attr_version past
// the one the request began with (fuse_reverse_inval_inode, and
// fuse_change_attributes, which returns early). Without the notification the
// same reply is kept.
TEST(FuseInvalInodeFactsTest, AnOlderReplyIsNotKept) {
  for (bool notify : {false, true}) {
    SCOPED_TRACE(notify ? "with the notification" : "without it");
    ASSERT_OK_AND_ASSIGN(std::unique_ptr<RawFuse> fuse,
                         RawFuse::Mount(absl::StrCat("older_reply_", notify),
                                        {.dcfs_policy = true}));
    std::string path = fuse->In("f");
    auto size = [&] { return SizeOf(path); };
    ASSERT_THAT(fuse->Serve(size), IsOkAndHolds(kOldSize));
    ASSERT_THAT(DropAttributes(*fuse, kFile), IsOk());

    auto answer = [&](const RequestHeader &header, off_t reply) {
      fuse->Send(header.unique, EncodeAttr(StatOf(kFile, S_IFREG | kFileMode,
                                                  static_cast<uint64_t>(reply)),
                                           absl::InfiniteDuration()));
    };
    fuse->OnNext(FUSE_GETATTR, [&](const RequestHeader &header) {
      if (notify) {
        EXPECT_THAT(DropAttributes(*fuse, kFile), IsOk());
      }
      answer(header, kOldSize);
      return true;
    });
    ASSERT_THAT(fuse->Serve(size).status(), IsOk());

    if (notify) {
      fuse->OnNext(FUSE_GETATTR, [&](const RequestHeader &header) {
        answer(header, kNewSize);
        return true;
      });
    }
    size_t after = fuse->LogSize();
    off_t expected = notify ? kNewSize : kOldSize;
    EXPECT_THAT(fuse->Serve(size), IsOkAndHolds(expected));
    // The reply no notification overtook is kept.
    EXPECT_THAT(fuse->Serve(size), IsOkAndHolds(expected));
    EXPECT_EQ(Asked(*fuse, after).size(), notify ? 1u : 0u);
  }
}

// It may be written while a request on the inode, or on a name in the
// directory, is unanswered: it takes no lock the caller of that request holds
// (fs/fuse/dev.c:fuse_notify_inval_inode: fc->killsb shared, and
// fuse_reverse_inval_inode: fi->lock; no i_rwsem). If it took one, the write
// would never return and the test would end at its limit.
TEST(FuseInvalInodeFactsTest, ItIsTakenWhileARequestOnTheInodeIsServed) {
  ASSERT_OK_AND_ASSIGN(std::unique_ptr<RawFuse> fuse,
                       RawFuse::Mount("inval_inside", {.dcfs_policy = true}));
  std::string path = fuse->In("f");
  ASSERT_THAT(fuse->Serve([&] { return SizeOf(path); }), IsOk());
  ASSERT_OK_AND_ASSIGN(FileDescriptor file, fuse->Serve([&] {
    return BackingOpenat(DirFd::kCwd, path, O_RDWR);
  }));
  absl::Cleanup close = [&] { Close(*fuse, file); };
  struct Case {
    std::string_view name;
    uint32_t opcode;
    absl::AnyInvocable<absl::Status()> change;
  };
  Case cases[] = {
      {.name = "read",
       .opcode = FUSE_READ,
       .change =
           [&] {
             char byte = 0;
             return BackingPread(file, &byte, 1, 0).status();
           }},
      {.name = "write",
       .opcode = FUSE_WRITE,
       .change = [&] { return BackingPwrite(file, "x", 1, 0).status(); }},
      {.name = "chmod",
       .opcode = FUSE_SETATTR,
       .change = [&] { return BackingFchmod(file, kPrivateMode); }},
      {.name = "truncate",
       .opcode = FUSE_SETATTR,
       .change = [&] { return BackingFtruncate(file, kNewSize); }},
      {.name = "open",
       .opcode = FUSE_OPEN,
       .change =
           [&] { return BackingOpenat(DirFd::kCwd, path, O_WRONLY).status(); }},
      {.name = "mkdir",
       .opcode = FUSE_MKDIR,
       .change = [&] { return MakeDir(fuse->In("n")); }},
      {.name = "create",
       .opcode = FUSE_CREATE,
       .change = [&] { return CreateFile(fuse->In("c")); }},
      {.name = "link",
       .opcode = FUSE_LINK,
       .change = [&] { return MakeLink(path, fuse->In("f2")); }},
      {.name = "rename",
       .opcode = FUSE_RENAME,
       .change = [&] { return Rename(path, fuse->In("f3")); }},
      {.name = "unlink",
       .opcode = FUSE_UNLINK,
       .change =
           [&] { return BackingUnlinkat(DirFd::kCwd, fuse->In("f3"), 0); }},
  };
  for (Case &c : cases) {
    SCOPED_TRACE(c.name);
    fuse->OnNext(c.opcode, [&](const RequestHeader &) {
      EXPECT_THAT(DropAttributes(*fuse, kFile), IsOk());
      EXPECT_THAT(DropAttributes(*fuse, kRoot), IsOk());
      return false;
    });
    EXPECT_THAT(fuse->Serve([&] { return c.change(); }), IsOk());
    EXPECT_FALSE(fuse->ActIsDue()) << "the request was not sent";
  }
}

// Nor does it wait for a readahead, though the file is closed and removed. The
// inode's end waits for the pages of a READ (fs/inode.c:evict), and the
// notification for that end (ilookup5): a server of one thread would wait for
// itself. But the READ holds the open file, whose close holds the inode till
// its RELEASE is answered (fs/fuse/file.c:fuse_prepare_release). That rests on
// dcfs never answering an OPEN with ENOSYS (fusewire/fuse_wire.h:ReplyError
// makes it EOPNOTSUPP): v6.12 and v6.18 then hold no inode. If the READ did not
// hold it here, the unlink would not return and the test would end at its
// limit.
TEST(FuseInvalInodeFactsTest, AnUnansweredReadaheadKeepsTheInode) {
  ASSERT_OK_AND_ASSIGN(std::unique_ptr<RawFuse> fuse,
                       RawFuse::Mount("inval_reading", {.dcfs_policy = true,
                                                        .async_read = true}));
  std::string path = fuse->In("f");
  // Left unanswered.
  fuse->OnNext(FUSE_READ, [](const RequestHeader &) { return true; });
  size_t from = fuse->LogSize();
  ASSERT_THAT(fuse->Serve([&]() -> absl::Status {
    ASSIGN_OR_RETURN(FileDescriptor file,
                     BackingOpenat(DirFd::kCwd, path, O_RDONLY));
    ASSIGN_OR_RETURN(
        void *absl_nonnull pages,
        syscalls::mmap(nullptr, kFileSize, PROT_READ, MAP_SHARED, file, 0));
    // Asks for the pages and does not wait for them.
    absl::Status asked = Madvise(pages, kFileSize, MADV_WILLNEED);
    RETURN_IF_ERROR(syscalls::munmap(pages, kFileSize));
    return asked;
  }),
              IsOk());
  ASSERT_THAT(
      fuse->Serve([&] { return BackingUnlinkat(DirFd::kCwd, path, 0); }),
      IsOk());
  std::vector<uint64_t> reads = UniquesOf(*fuse, from, FUSE_READ);
  ASSERT_THAT(reads, SizeIs(1));
  EXPECT_THAT(DropAttributes(*fuse, kFile), IsOk());

  // The READ's reply sends the RELEASE, and the RELEASE's ends the inode.
  fuse->Send(reads.front(), std::string(kFileSize, 'r'));
  absl::Status absent =
      fuse->Serve([&] { return SizeOf(fuse->In("none")).status(); });
  EXPECT_EQ(StatusToErrno(absent), ENOENT) << absent;
  absl::Status ended = DropAttributes(*fuse, kFile);
  EXPECT_EQ(StatusToErrno(ended), ENOENT) << ended;
}

// Of an inode the kernel does not hold, the write fails with ENOENT
// (fuse_reverse_inval_inode's fuse_ilookup), and changes nothing.
TEST(FuseInvalInodeFactsTest, AnInodeNotHeldIsEnoent) {
  ASSERT_OK_AND_ASSIGN(std::unique_ptr<RawFuse> fuse,
                       RawFuse::Mount("inval_unknown", {.dcfs_policy = true}));
  auto size = [&] { return SizeOf(fuse->In("f")).status(); };
  ASSERT_THAT(fuse->Serve(size), IsOk());
  size_t known = fuse->LogSize();
  absl::Status unknown = DropAttributes(*fuse, kOtherFile);
  EXPECT_EQ(StatusToErrno(unknown), ENOENT) << unknown;
  EXPECT_THAT(fuse->Serve(size), IsOk());
  EXPECT_THAT(Asked(*fuse, known), IsEmpty());
  EXPECT_THAT(DropAttributes(*fuse, kFile), IsOk());
}

// ---------------------------------------------------------------------------
// A name the kernel has as absent
// ---------------------------------------------------------------------------

// The kernel keeps a name as absent for the timeout the server gave. A change
// that would make it and is answered EEXIST drops that, so the next use of the
// name asks (fs/fuse/dir.c:create_new_entry and fuse_create_open,
// fuse_invalidate_entry). Another error, here ENOSPC, keeps it, which is why
// dcfs answers EEXIST when it made the object and cannot reply with it.
TEST(FuseAbsentNameFactsTest, EexistMakesTheKernelAskAgainAndEnospcDoesNot) {
  struct Case {
    std::string_view name;
    uint32_t opcode;
    absl::AnyInvocable<absl::Status(const RawFuse &, const std::string &)> make;
  };
  Case cases[] = {
      {.name = "mkdir",
       .opcode = FUSE_MKDIR,
       .make = [](const RawFuse &,
                  const std::string &p) { return MakeDir(p); }},
      {.name = "mknod",
       .opcode = FUSE_MKNOD,
       .make = [](const RawFuse &,
                  const std::string &p) { return MakeNode(p); }},
      {.name = "symlink",
       .opcode = FUSE_SYMLINK,
       .make = [](const RawFuse &,
                  const std::string &p) { return MakeSymlink(p); }},
      {.name = "create",
       .opcode = FUSE_CREATE,
       .make = [](const RawFuse &,
                  const std::string &p) { return CreateFile(p); }},
      {.name = "link",
       .opcode = FUSE_LINK,
       .make = [](const RawFuse &fuse,
                  const std::string &p) { return MakeLink(fuse.In("f"), p); }},
  };
  ASSERT_OK_AND_ASSIGN(std::unique_ptr<RawFuse> fuse,
                       RawFuse::Mount("absent_name", {.dcfs_policy = true}));
  for (Case &c : cases) {
    for (int error : {EEXIST, ENOSPC}) {
      std::string name = absl::StrCat(c.name, "_", error);
      SCOPED_TRACE(name);
      std::string path = fuse->In(name);
      auto look = [&] { return SizeOf(path).status(); };
      ASSERT_EQ(StatusToErrno(fuse->Serve(look)), ENOENT);
      size_t known = fuse->LogSize();
      ASSERT_EQ(StatusToErrno(fuse->Serve(look)), ENOENT);
      ASSERT_THAT(Asked(*fuse, known), IsEmpty());

      fuse->OnNext(c.opcode, [&](const RequestHeader &header) {
        fuse->Fail(header.unique, error == EEXIST ? ReplyError::Of<EEXIST>()
                                                  : ReplyError::Of<ENOSPC>());
        return true;
      });
      absl::Status made = fuse->Serve([&] { return c.make(*fuse, path); });
      EXPECT_EQ(StatusToErrno(made), error) << made;
      // The object is there all the same.
      fuse->ReuseNode(kOtherFile, /*generation=*/1, name);

      size_t after = fuse->LogSize();
      absl::Status seen = fuse->Serve(look);
      if (error == EEXIST) {
        EXPECT_THAT(seen, IsOk());
        EXPECT_THAT(Asked(*fuse, after), ElementsAre("LOOKUP"));
      } else {
        EXPECT_EQ(StatusToErrno(seen), ENOENT) << seen;
        EXPECT_THAT(Asked(*fuse, after), IsEmpty());
      }
    }
  }
}

// A removal or a rename that fails with EINTR or ENOENT has the kernel ask
// again for the names it knew of files, and one with another error, here EIO,
// does not (fs/fuse/dir.c: fuse_unlink, fuse_rmdir and fuse_rename_common). A
// name that it had as absent, which the rename was to make, it keeps so in
// either case.
TEST(FusePresentNameFactsTest, EintrAndEnoentMakeTheKernelAskAgain) {
  struct Case {
    std::string_view name;
    uint32_t opcode;
    // Of files, then what it has as absent.
    std::vector<std::string> known;
    std::vector<std::string> absent;
    absl::AnyInvocable<absl::Status(const RawFuse &)> change;
  };
  Case cases[] = {
      {.name = "unlink",
       .opcode = FUSE_UNLINK,
       .known = {"f"},
       .absent = {},
       .change =
           [](const RawFuse &fuse) {
             return BackingUnlinkat(DirFd::kCwd, fuse.In("f"), 0);
           }},
      {.name = "rmdir",
       .opcode = FUSE_RMDIR,
       .known = {"d"},
       .absent = {},
       .change =
           [](const RawFuse &fuse) {
             return BackingUnlinkat(DirFd::kCwd, fuse.In("d"), AT_REMOVEDIR);
           }},
      {.name = "replace",
       .opcode = FUSE_RENAME,
       .known = {"f", "g"},
       .absent = {},
       .change =
           [](const RawFuse &fuse) {
             return Rename(fuse.In("f"), fuse.In("g"));
           }},
      {.name = "rename",
       .opcode = FUSE_RENAME,
       .known = {"f"},
       .absent = {"new"},
       .change =
           [](const RawFuse &fuse) {
             return Rename(fuse.In("f"), fuse.In("new"));
           }},
  };
  ReplyError answers[] = {ReplyError::Of<EIO>(), ReplyError::Of<EINTR>(),
                          ReplyError::Of<ENOENT>()};
  ASSERT_OK_AND_ASSIGN(std::unique_ptr<RawFuse> fuse,
                       RawFuse::Mount("present_name", {.dcfs_policy = true}));
  for (Case &c : cases) {
    auto look = [&]() -> absl::Status {
      for (const std::string &name : c.known) {
        RETURN_IF_ERROR(SizeOf(fuse->In(name)).status());
      }
      for (const std::string &name : c.absent) {
        absl::Status seen = SizeOf(fuse->In(name)).status();
        if (StatusToErrno(seen) != ENOENT) return seen;
      }
      return absl::OkStatus();
    };
    for (ReplyError answer : answers) {
      SCOPED_TRACE(absl::StrCat(c.name, " ", answer.errnum()));
      ASSERT_THAT(fuse->Serve(look), IsOk());
      size_t known = fuse->LogSize();
      ASSERT_THAT(fuse->Serve(look), IsOk());
      ASSERT_THAT(Asked(*fuse, known), IsEmpty());
      fuse->OnNext(c.opcode, [&](const RequestHeader &header) {
        fuse->Fail(header.unique, answer);
        return true;
      });
      absl::Status changed = fuse->Serve([&] { return c.change(*fuse); });
      EXPECT_EQ(StatusToErrno(changed), answer.errnum()) << changed;
      size_t after = fuse->LogSize();
      EXPECT_THAT(fuse->Serve(look), IsOk());
      EXPECT_THAT(Asked(*fuse, after),
                  SizeIs(answer.errnum() == EIO ? 0u : c.known.size()));
    }
  }
}

// A change that would make a name and is answered ESTALE is made again, once,
// with LOOKUP_REVAL (fs/namei.c: do_filp_open, or do_file_open in v7.3, and
// retry_estale), under which the kernel drops the name it has as absent and
// asks for it (fs/fuse/dir.c:fuse_dentry_revalidate). The error of that LOOKUP
// is what the program gets, and the kernel keeps nothing of the name.
TEST(FuseAbsentNameFactsTest, EstaleMakesTheKernelAskOnceMoreAndGiveThatError) {
  ASSERT_OK_AND_ASSIGN(std::unique_ptr<RawFuse> fuse,
                       RawFuse::Mount("absent_estale", {.dcfs_policy = true}));
  struct Case {
    std::string_view name;
    uint32_t opcode;
    absl::AnyInvocable<absl::Status(const std::string &)> make;
    std::vector<std::string> asked;
    bool names_another = false;  // whose LOOKUP comes before the name's
  };
  Case cases[] = {
      {.name = "create",
       .opcode = FUSE_CREATE,
       .make = [](const std::string &p) { return CreateFile(p); },
       .asked = {"CREATE", "LOOKUP"}},
      {.name = "create_excl",
       .opcode = FUSE_CREATE,
       .make =
           [](const std::string &p) {
             return BackingOpenat(DirFd::kCwd, p, O_CREAT | O_EXCL | O_WRONLY,
                                  kPrivateMode)
                 .status();
           },
       .asked = {"LOOKUP", "CREATE", "LOOKUP"}},
      // Asked() has no MKNOD and no SYMLINK: the LOOKUPs are before and after.
      {.name = "mknod",
       .opcode = FUSE_MKNOD,
       .make = [](const std::string &p) { return MakeNode(p); },
       .asked = {"LOOKUP", "LOOKUP"}},
      {.name = "symlink",
       .opcode = FUSE_SYMLINK,
       .make = [](const std::string &p) { return MakeSymlink(p); },
       .asked = {"LOOKUP", "LOOKUP"}},
      {.name = "mkdir",
       .opcode = FUSE_MKDIR,
       .make = [](const std::string &p) { return MakeDir(p); },
       .asked = {"LOOKUP", "LOOKUP"}},
      // The file that is linked is looked up too, before the name each time.
      {.name = "link",
       .opcode = FUSE_LINK,
       .make = [&](const std::string &p) { return MakeLink(fuse->In("f"), p); },
       .asked = {"LOOKUP", "LOOKUP", "LOOKUP", "LOOKUP"},
       .names_another = true},
  };
  for (Case &c : cases) {
    SCOPED_TRACE(c.name);
    std::string path = fuse->In(c.name);
    auto look = [&] { return SizeOf(path).status(); };
    ASSERT_EQ(StatusToErrno(fuse->Serve(look)), ENOENT);

    fuse->OnNext(c.opcode, [&](const RequestHeader &change) {
      fuse->Fail(change.unique, ReplyError::Of<ESTALE>());
      auto fail = [&](const RequestHeader &lookup) {
        fuse->Fail(lookup.unique, ReplyError::Of<EIO>());
        return true;
      };
      if (!c.names_another) {
        fuse->OnNext(FUSE_LOOKUP, fail);
        return true;
      }
      fuse->OnNext(FUSE_LOOKUP, [&, fail](const RequestHeader &) {
        fuse->OnNext(FUSE_LOOKUP, fail);
        return false;
      });
      return true;
    });
    size_t before = fuse->LogSize();
    absl::Status made = fuse->Serve([&] { return c.make(path); });
    EXPECT_EQ(StatusToErrno(made), EIO) << made;
    EXPECT_EQ(Asked(*fuse, before), c.asked);
    for (const DecodedRequest &request : fuse->Decoded(before)) {
      EXPECT_EQ(request.header.pid,
                static_cast<uint32_t>(fuse->caller_thread()));
    }

    // The object is there all the same.
    fuse->ReuseNode(kOtherFile, /*generation=*/1, std::string(c.name));
    size_t after = fuse->LogSize();
    EXPECT_THAT(fuse->Serve(look), IsOk());
    EXPECT_THAT(Asked(*fuse, after), ElementsAre("LOOKUP"));
  }
}

// The repeated call walks to the name again, and on its way asks of the
// directories and the symlinks nothing but these four, also when the kernel has
// none of their attributes and ACLs left: fs/fuse/dir.c:fuse_dentry_revalidate
// (LOOKUP), fuse_get_link (READLINK) and fuse_perm_getattr (GETATTR), and
// fs/fuse/acl.c:fuse_get_inode_acl (GETXATTR).
TEST(FuseAbsentNameFactsTest, TheRepeatedWalkSendsFourKindsOfRequest) {
  ASSERT_OK_AND_ASSIGN(
      std::unique_ptr<RawFuse> fuse,
      RawFuse::Mount("absent_walk", {.dcfs_policy = true,
                                     .posix_acl = true,
                                     .default_permissions = true}));
  // The ACL is asked for only of a directory that is not the caller's own.
  constexpr uid_t kSomebody = 1;
  for (uint64_t node : {kRoot, kDir}) {
    fuse->SetAccess(node, kSomebody, kSomebody, kDirMode);
  }
  ASSERT_THAT(fuse->Serve([&] {
    return BackingSymlinkat("../d", DirFd::kCwd, fuse->In("d/again"));
  }),
              IsOk());

  size_t before = fuse->LogSize();
  fuse->OnNext(FUSE_MKNOD, [&](const RequestHeader &change) {
    fuse->ReuseNode(kOtherFile, /*generation=*/1, "name", kDir);
    EXPECT_THAT(DropAttributes(*fuse, kRoot), IsOk());
    EXPECT_THAT(DropAttributes(*fuse, kDir), IsOk());
    fuse->Fail(change.unique, ReplyError::Of<ESTALE>());
    return true;
  });
  absl::Status made =
      fuse->Serve([&] { return MakeNode(fuse->In("d/again/name")); });
  // The LOOKUP that ends the walk finds the name.
  EXPECT_EQ(StatusToErrno(made), EEXIST) << made;
  absl::btree_set<uint32_t> opcodes;
  bool repeated = false;
  for (const DecodedRequest &request : fuse->Decoded(before)) {
    if (repeated) opcodes.insert(request.header.opcode);
    repeated = repeated || request.header.opcode == FUSE_MKNOD;
  }
  EXPECT_THAT(opcodes, ElementsAre(FUSE_LOOKUP, FUSE_GETATTR, FUSE_READLINK,
                                   FUSE_GETXATTR));
}

// bind(2) of a Unix socket makes its name with no repeat
// (net/unix/af_unix.c:unix_bind_bsd): the program gets ESTALE itself, and after
// any error but EEXIST the kernel goes on having the name as absent, until a
// call that would make it asks (LOOKUP_EXCL).
TEST(FuseAbsentNameFactsTest, AFailedBindIsNotRepeatedAndLeavesTheNameAbsent) {
  ASSERT_OK_AND_ASSIGN(std::unique_ptr<RawFuse> fuse,
                       RawFuse::Mount("absent_bind", {.dcfs_policy = true}));
  for (int error : {ESTALE, EIO}) {
    std::string name = absl::StrCat("socket_", error);
    SCOPED_TRACE(name);
    std::string path = fuse->In(name);
    auto look = [&] { return SizeOf(path).status(); };
    auto bind = [&] { return BindUnixDatagram(path).status(); };
    ASSERT_EQ(StatusToErrno(fuse->Serve(look)), ENOENT);
    fuse->OnNext(FUSE_MKNOD, [&](const RequestHeader &header) {
      fuse->Fail(header.unique, error == ESTALE ? ReplyError::Of<ESTALE>()
                                                : ReplyError::Of<EIO>());
      return true;
    });
    size_t before = fuse->LogSize();
    absl::Status bound = fuse->Serve(bind);
    EXPECT_EQ(StatusToErrno(bound), error) << bound;
    EXPECT_THAT(Asked(*fuse, before), ElementsAre("LOOKUP"));

    // The socket is there all the same.
    fuse->ReuseNode(kOtherFile, /*generation=*/1, name);
    size_t after = fuse->LogSize();
    absl::Status seen = fuse->Serve(look);
    EXPECT_EQ(StatusToErrno(seen), ENOENT) << seen;
    EXPECT_THAT(Asked(*fuse, after), IsEmpty());

    absl::Status again = fuse->Serve(bind);
    EXPECT_EQ(StatusToErrno(again), EADDRINUSE) << again;
    EXPECT_THAT(fuse->Serve(look), IsOk());
    EXPECT_THAT(Asked(*fuse, after), ElementsAre("LOOKUP"));
  }
}

// An open(2) with O_CREAT sends CREATE only for a name the kernel found absent,
// by a LOOKUP or as it knew already (fs/namei.c:lookup_open,
// fs/fuse/dir.c:fuse_atomic_open): of one that is there it sends OPEN.
TEST(FuseAbsentNameFactsTest, CreateIsSentOnlyOfANameFoundAbsent) {
  ASSERT_OK_AND_ASSIGN(std::unique_ptr<RawFuse> fuse,
                       RawFuse::Mount("create_absent", {.dcfs_policy = true}));
  auto asked_by = [&](std::string_view name) {
    size_t from = fuse->LogSize();
    EXPECT_THAT(fuse->Serve([&] { return CreateFile(fuse->In(name)); }),
                IsOk());
    return Asked(*fuse, from);
  };
  EXPECT_THAT(asked_by("f"), ElementsAre("LOOKUP", "OPEN"));
  EXPECT_THAT(asked_by("f"), ElementsAre("OPEN"));
  EXPECT_THAT(asked_by("new"), ElementsAre("LOOKUP", "CREATE"));
  EXPECT_THAT(asked_by("new"), ElementsAre("OPEN"));
  absl::Status absent =
      fuse->Serve([&] { return SizeOf(fuse->In("known")).status(); });
  ASSERT_EQ(StatusToErrno(absent), ENOENT) << absent;
  EXPECT_THAT(asked_by("known"), ElementsAre("CREATE"));
}

// ---------------------------------------------------------------------------
// The directory's lock while a change of its names is unanswered
// ---------------------------------------------------------------------------

// The state letter of this process's thread `tid` (the first field after the
// name in parentheses: Documentation/filesystems/proc.rst, "stat").
absl::StatusOr<char> StateOf(pid_t tid) {
  ASSIGN_OR_RETURN(std::string stat, ReadFileToString(absl::StrCat(
                                         "/proc/self/task/", tid, "/stat")));
  size_t name_end = stat.rfind(") ");
  if (name_end == std::string::npos || name_end + 2 >= stat.size()) {
    return InternalErrorBuilder() << "no state in " << stat;
  }
  return stat[name_end + 2];
}

// Starts changes and sees where each stops, without a wait for any time: the
// guest has one CPU, the server's thread (the one that makes this object) is
// real-time and each change's thread more so, so that the server runs again
// only once the change sleeps or has ended.
class Changes {
 public:
  static constexpr int kServerPriority = 1;
  static constexpr int kChangePriority = 2;

  explicit Changes(RawFuse &fuse) : fuse_(fuse) {
    EXPECT_THAT(ReadFileToString("/sys/devices/system/cpu/online"),
                IsOkAndHolds("0\n"));
    EXPECT_THAT(syscalls::sched_setscheduler(0, SCHED_FIFO, kServerPriority),
                IsOk());
  }
  Changes(const Changes &) = delete;
  Changes &operator=(const Changes &) = delete;
  Changes(Changes &&) = delete;
  Changes &operator=(Changes &&) = delete;
  // Answers what is still asked until every change has returned.
  ~Changes() {
    EXPECT_THAT(syscalls::sched_setscheduler(0, SCHED_OTHER, 0), IsOk());
    EXPECT_THAT(fuse_.Serve([this] {
      for (std::future<absl::Status> &change : running_) {
        EXPECT_THAT(change.get(), IsOk());
      }
      return absl::OkStatus();
    }),
                IsOk());
  }

  // Runs `change` until it sleeps: its thread's state, 'D' for one that waits
  // for a lock and 'S' for one that waits for the server's reply
  // (fs/fuse/dev.c:request_wait_answer sleeps interruptibly).
  absl::StatusOr<char> Start(absl::AnyInvocable<absl::Status()> change) {
    std::promise<pid_t> raised;
    std::future<pid_t> thread = raised.get_future();
    running_.push_back(std::async(
        std::launch::async,
        [run = std::move(change),
         started = std::move(raised)]() mutable -> absl::Status {
          absl::Status priority =
              syscalls::sched_setscheduler(0, SCHED_FIFO, kChangePriority);
          started.set_value(syscalls::gettid());
          RETURN_IF_ERROR(priority);
          return run();
        }));
    return StateOf(thread.get());
  }

  // Whether the server has a message to read now.
  absl::StatusOr<bool> Sent() const {
    ASSIGN_OR_RETURN(int ready, syscalls::poll(fuse_.device(), POLLIN, 0));
    return ready != 0;
  }

 private:
  RawFuse &fuse_;
  std::vector<std::future<absl::Status>> running_;
};

struct NameChange {
  std::string_view name;
  absl::AnyInvocable<absl::Status()> make;
};
constexpr size_t kNameChanges = 8;

// The changes of the names in directory `in` ("" for the root), each of names
// of its own; "g" of the root is what they link.
std::array<NameChange, kNameChanges> ChangesOf(const RawFuse &fuse,
                                               const std::string &in) {
  auto at = [&fuse, in](std::string_view name) {
    return fuse.In(absl::StrCat(in, name));
  };
  return {{
      {.name = "unlink",
       .make = [=] { return BackingUnlinkat(DirFd::kCwd, at("x000"), 0); }},
      {.name = "rmdir",
       .make =
           [=] {
             return BackingUnlinkat(DirFd::kCwd, at("empty"), AT_REMOVEDIR);
           }},
      {.name = "rename",
       .make = [=] { return Rename(at("x001"), at("renamed")); }},
      {.name = "create", .make = [=] { return CreateFile(at("created")); }},
      {.name = "mkdir", .make = [=] { return MakeDir(at("made")); }},
      {.name = "mknod", .make = [=] { return MakeNode(at("node")); }},
      {.name = "symlink", .make = [=] { return MakeSymlink(at("symlink")); }},
      {.name = "link",
       .make = [=, g = fuse.In("g")] { return MakeLink(g, at("linked")); }},
  }};
}

// From before an UNLINK or a RENAME is sent until its reply, no other change of
// the names of its directory, or of either of a RENAME's, is sent: each waits
// for that directory's lock (fs/namei.c: do_unlinkat and do_renameat2 at v6.12,
// filename_unlinkat and filename_renameat2 at v7.3). One of another directory
// is sent, which shows that the test sees one.
TEST(FuseDirectoryLockFactsTest, NoOtherChangeIsSentBeforeTheReply) {
  struct Case {
    std::string_view name;
    uint32_t opcode;
    // The directories it changes, "" for the root, and one it does not.
    std::vector<std::string> changed;
    std::string other;
    absl::AnyInvocable<absl::Status(const RawFuse &)> first;
  };
  Case cases[] = {
      {.name = "unlink",
       .opcode = FUSE_UNLINK,
       .changed = {""},
       .other = "d/",
       .first =
           [](const RawFuse &fuse) {
             return BackingUnlinkat(DirFd::kCwd, fuse.In("f"), 0);
           }},
      {.name = "rename",
       .opcode = FUSE_RENAME,
       .changed = {"", "d/"},
       .other = "e/",
       .first =
           [](const RawFuse &fuse) {
             return Rename(fuse.In("f"), fuse.In("d/moved"));
           }},
  };
  for (Case &c : cases) {
    SCOPED_TRACE(c.name);
    ASSERT_OK_AND_ASSIGN(
        std::unique_ptr<RawFuse> fuse,
        RawFuse::Mount(absl::StrCat("locked_", c.name), {.dcfs_policy = true}));
    // What the changes walk through and remove is known, so that none of them
    // asks before it takes the lock.
    constexpr int kRootFiles = 3;
    fuse->AddFiles(kRoot, kRootFiles, "x");
    fuse->AddFiles(kDir, 2, "x");
    ASSERT_THAT(fuse->Serve([&]() -> absl::Status {
      for (std::string_view name : {"e", "empty", "d/empty"}) {
        RETURN_IF_ERROR(MakeDir(fuse->In(name)));
      }
      for (std::string_view name : {"f", "g", "d", "e", "empty", "x000", "x001",
                                    "x002", "d/empty", "d/x000", "d/x001"}) {
        RETURN_IF_ERROR(SizeOf(fuse->In(name)).status());
      }
      return absl::OkStatus();
    }),
                IsOk());

    Changes changes(*fuse);
    ASSERT_THAT(changes.Start([&] { return c.first(*fuse); }),
                IsOkAndHolds('S'));
    std::optional<std::string> first = fuse->Next();
    // Whatever it asks before the change itself, it asks with the lock held or
    // before it: only the change is left unanswered.
    while (first.has_value() && OpcodeOf(*first) != c.opcode) {
      fuse->Take(*std::move(first));
      first = fuse->Next();
    }
    if (!first.has_value()) FAIL() << "the connection ended";

    for (const std::string &dir : c.changed) {
      for (NameChange &change : ChangesOf(*fuse, dir)) {
        SCOPED_TRACE(absl::StrCat(change.name, " in /", dir));
        EXPECT_THAT(changes.Start(std::move(change.make)), IsOkAndHolds('D'));
        EXPECT_THAT(changes.Sent(), IsOkAndHolds(false));
      }
    }
    if (c.opcode == FUSE_UNLINK) {
      // A RENAME between two directories would wait for another's end by the
      // lock of all such renames too, so here alone it shows the directory's.
      SCOPED_TRACE("a rename to another directory");
      EXPECT_THAT(changes.Start([&] {
        return Rename(fuse->In("x002"), fuse->In("e/moved"));
      }),
                  IsOkAndHolds('D'));
      EXPECT_THAT(changes.Sent(), IsOkAndHolds(false));
    }
    EXPECT_THAT(changes.Start([&] { return MakeDir(fuse->In(c.other + "n")); }),
                IsOkAndHolds('S'));
    EXPECT_THAT(changes.Sent(), IsOkAndHolds(true));
    fuse->Take(*std::move(first));
  }
}

// Of two programs that create one name, the second waits for the first one's
// reply and then opens what it made: no second CREATE is sent.
TEST(FuseDirectoryLockFactsTest, ASecondCreatorOpensWhatTheFirstMade) {
  ASSERT_OK_AND_ASSIGN(std::unique_ptr<RawFuse> fuse,
                       RawFuse::Mount("two_creators", {.dcfs_policy = true}));
  std::string path = fuse->In("new");
  absl::Status absent = fuse->Serve([&] { return SizeOf(path).status(); });
  ASSERT_EQ(StatusToErrno(absent), ENOENT) << absent;
  size_t from = fuse->LogSize();
  {
    Changes changes(*fuse);
    ASSERT_THAT(changes.Start([&] { return CreateFile(path); }),
                IsOkAndHolds('S'));
    std::optional<std::string> create = fuse->Next();
    if (!create.has_value()) FAIL() << "the connection ended";
    EXPECT_EQ(OpcodeOf(*create), uint32_t{FUSE_CREATE});
    EXPECT_THAT(changes.Start([&] { return CreateFile(path); }),
                IsOkAndHolds('D'));
    EXPECT_THAT(changes.Sent(), IsOkAndHolds(false));
    fuse->Take(*std::move(create));
  }
  EXPECT_THAT(Asked(*fuse, from), ElementsAre("CREATE", "OPEN"));
}

// ---------------------------------------------------------------------------
// The backing file of a passthrough open
// ---------------------------------------------------------------------------

class FusePassthroughFactsTest : public testing::Test {
 protected:
  void SetUp() override {
    std::string name =
        testing::UnitTest::GetInstance()->current_test_info()->name();
    backing_path_ = absl::StrCat(TestTmp(), "/backing_", name);
    ASSERT_THAT(WriteFile(backing_path_, std::string(kReadSize, 'b')), IsOk());
    ASSERT_OK_AND_ASSIGN(fuse_, RawFuse::Mount(name, {.dcfs_policy = true,
                                                      .passthrough = true}));
    ASSERT_THAT(fuse_->Serve([&] { return SizeOf(fuse_->In("f")); }), IsOk());
  }

  // Registers the backing file, opened with `flags`, each time anew: the id.
  absl::StatusOr<int> Register(int flags = O_RDWR) {
    ASSIGN_OR_RETURN(FileDescriptor backing,
                     BackingOpenat(DirFd::kCwd, backing_path_, flags));
    return BackingIoctl<FUSE_DEV_IOC_BACKING_OPEN>(fuse_->device(), backing);
  }
  absl::Status EndRegistration(int id) {
    auto number = static_cast<uint32_t>(id);
    return BackingIoctl<FUSE_DEV_IOC_BACKING_CLOSE>(fuse_->device(), &number)
        .status();
  }

  // An open(2) of the served file that the server answers with `id`, or with
  // none, as a server that serves the reads itself.
  absl::StatusOr<FileDescriptor> Open(std::optional<int32_t> id) {
    fuse_->OnNext(FUSE_OPEN, [this, id](const RequestHeader &header) {
      fuse_->Send(header.unique,
                  EncodeOpen({.fh = kFileHandle + kFile, .backing_id = id}));
      return true;
    });
    return fuse_->Serve(
        [this] { return BackingOpenat(DirFd::kCwd, fuse_->In("f"), O_RDWR); });
  }
  int OpenErrno(std::optional<int32_t> id) {
    absl::StatusOr<FileDescriptor> file = Open(id);
    if (!file.ok()) return StatusToErrno(file.status());
    Close(*fuse_, *file);
    return 0;
  }

  // The first byte read through `file`, 'b' from the backing file and 'r' from
  // the server.
  absl::StatusOr<char> FirstByte(const FileDescriptor &file) {
    return fuse_->Serve([&]() -> absl::StatusOr<char> {
      char byte = 0;
      RETURN_IF_ERROR(BackingPread(file, &byte, 1, 0).status());
      return byte;
    });
  }

  std::string backing_path_;
  // Null until SetUp has mounted it.
  absl_nullable std::unique_ptr<RawFuse> fuse_;
};

// While a passthrough open of an inode lasts, every other open of it must be
// answered with the same id (fs/fuse/iomode.c:fuse_inode_uncached_io_start and
// fuse_file_io_open): with that of a second registration, of the same file
// even, or with none, the program's open(2) fails with EIO.
TEST_F(FusePassthroughFactsTest, AnInodeHasOneRegistrationWhileItIsOpen) {
  ASSERT_OK_AND_ASSIGN(int id, Register());
  ASSERT_OK_AND_ASSIGN(int other, Register());
  ASSERT_NE(id, other);
  {
    ASSERT_OK_AND_ASSIGN(FileDescriptor file, Open(id));
    absl::Cleanup close = [&] { Close(*fuse_, file); };
    EXPECT_THAT(FirstByte(file), IsOkAndHolds('b'));
    EXPECT_EQ(OpenErrno(id), 0);
    EXPECT_EQ(OpenErrno(other), EIO);
    EXPECT_EQ(OpenErrno(std::nullopt), EIO);
    // The refused opens took nothing from the one that lasts.
    EXPECT_THAT(FirstByte(file), IsOkAndHolds('b'));
  }
  // The last close frees the inode of its registration.
  EXPECT_EQ(OpenErrno(other), 0);
  EXPECT_EQ(OpenErrno(std::nullopt), 0);
}

// FUSE_DEV_IOC_BACKING_CLOSE ends the registration and not the opens made with
// it, each of which has a backing file of its own
// (fs/fuse/passthrough.c:fuse_passthrough_open): they read and write as before,
// with no request. An open answered with the ended id fails with EIO.
TEST_F(FusePassthroughFactsTest, AnOpenGoesOnAfterItsRegistrationEnds) {
  ASSERT_OK_AND_ASSIGN(int id, Register());
  ASSERT_OK_AND_ASSIGN(FileDescriptor file, Open(id));
  absl::Cleanup close = [&] { Close(*fuse_, file); };
  ASSERT_THAT(EndRegistration(id), IsOk());
  size_t from = fuse_->LogSize();
  EXPECT_THAT(FirstByte(file), IsOkAndHolds('b'));
  EXPECT_THAT(fuse_->Serve([&] { return BackingPwrite(file, "w", 1, 0); }),
              IsOkAndHolds(1u));
  EXPECT_THAT(FirstByte(file), IsOkAndHolds('w'));
  EXPECT_THAT(Asked(*fuse_, from), IsEmpty());
  EXPECT_EQ(OpenErrno(id), EIO);
}

// A shared mapping made for writing refuses a read-only remount for as long as
// it lasts, its descriptor closed or not, as natively. It holds the open file,
// or by passthrough the backing file alone, which counts as a writer of the
// FUSE mount too (fs/open.c:file_get_write_access, FMODE_BACKING).
TEST_F(FusePassthroughFactsTest, AMappingRefusesAReadOnlyRemount) {
  auto remount = [&](uint64_t flags) {
    return StatusToErrno(fuse_->Serve([&] {
      return BackingMount(nullptr, fuse_->mountpoint(), nullptr,
                          MS_REMOUNT | flags, nullptr);
    }));
  };
  ASSERT_OK_AND_ASSIGN(int id, Register());
  for (std::optional<int32_t> passthrough :
       {std::optional<int32_t>(id), std::optional<int32_t>()}) {
    SCOPED_TRACE(passthrough.has_value() ? "passthrough" : "served");
    ASSERT_OK_AND_ASSIGN(FileDescriptor file, Open(passthrough));
    absl::StatusOr<void *> mapping = syscalls::mmap(
        nullptr, kReadSize, PROT_READ | PROT_WRITE, MAP_SHARED, file, 0);
    Close(*fuse_, file);
    ASSERT_THAT(mapping, IsOk());
    EXPECT_EQ(remount(MS_RDONLY), EBUSY);
    EXPECT_THAT(
        fuse_->Serve([&] { return syscalls::munmap(*mapping, kReadSize); }),
        IsOk());
    EXPECT_EQ(remount(MS_RDONLY), 0);
    EXPECT_EQ(remount(0), 0);
  }
}

// A registration opened O_RDONLY carries a writer's writes: the open has a
// backing file of its own, with the program's flags
// (fs/fuse/passthrough.c:fuse_passthrough_open). While it lasts no program
// starts from the backing file (ETXTBSY), and it goes before the writer's
// close(2) returns (fs/fuse/file.c:fuse_prepare_release), whenever the server
// answers the RELEASE. (The backing file is no program in any format: ENOEXEC,
// which the kernel finds out after it has looked for writers.)
TEST_F(FusePassthroughFactsTest, AWritersCloseLetsTheProgramStart) {
  constexpr mode_t kProgramMode = 0755;
  ASSERT_THAT(BackingFchmodat(DirFd::kCwd, backing_path_, kProgramMode, 0),
              IsOk());
  // Served: the child ends with its copy of the writer's descriptor, whose
  // close sends a FLUSH.
  auto start = [&] {
    return StatusToErrno(fuse_->Serve([&] {
      std::vector<std::string> argv = {backing_path_};
      return syscalls::posix_spawn(backing_path_, {}, argv, {}).status();
    }));
  };
  ASSERT_OK_AND_ASSIGN(int id, Register(O_RDONLY));
  EXPECT_EQ(start(), ENOEXEC);
  ASSERT_OK_AND_ASSIGN(FileDescriptor writer, Open(id));
  EXPECT_THAT(fuse_->Serve([&] { return BackingPwrite(writer, "w", 1, 0); }),
              IsOkAndHolds(1u));
  EXPECT_EQ(start(), ETXTBSY);
  size_t from = fuse_->LogSize();
  // Not answered until the end.
  fuse_->OnNext(FUSE_RELEASE, [](const RequestHeader &) { return true; });
  Close(*fuse_, writer);
  std::vector<DecodedRequest> asked = fuse_->Decoded(from);
  ASSERT_THAT(asked, Not(IsEmpty()));
  ASSERT_EQ(asked.back().header.opcode, uint32_t{FUSE_RELEASE});
  EXPECT_EQ(start(), ENOEXEC);
  fuse_->Send(asked.back().header.unique, "");
}

// On a connection that was not granted FUSE_PASSTHROUGH a registration is
// EPERM, root's too (fuse_backing_open: fs/fuse/passthrough.c at v6.12,
// fs/fuse/backing.c at v6.18 and v7.3).
TEST_F(FusePassthroughFactsTest, ARegistrationWithoutTheGrantIsEperm) {
  ASSERT_THAT(Register().status(), IsOk());
  ASSERT_OK_AND_ASSIGN(
      std::unique_ptr<RawFuse> without,
      RawFuse::Mount("without_passthrough", {.dcfs_policy = true}));
  ASSERT_THAT(without->Serve([&] { return SizeOf(without->In("f")); }), IsOk());
  std::swap(fuse_, without);
  absl::Status refused = Register().status();
  EXPECT_EQ(StatusToErrno(refused), EPERM) << refused;
}

// ---------------------------------------------------------------------------
// A file open with O_SYNC or O_DSYNC
// ---------------------------------------------------------------------------

// The kernel sends an FSYNC after a write (fs/fuse/file.c:
// fuse_cache_write_iter's generic_write_sync), and none after a copy or an
// allocation (__fuse_copy_file_range and fuse_file_fallocate), so the server
// has to make those durable itself.
TEST(FuseSyncOpenFactsTest, NoFsyncFollowsACopyOrAnAllocation) {
  ASSERT_OK_AND_ASSIGN(std::unique_ptr<RawFuse> fuse,
                       RawFuse::Mount("sync_open", {.dcfs_policy = true}));
  ASSERT_OK_AND_ASSIGN(FileDescriptor source, fuse->Serve([&] {
    return BackingOpenat(DirFd::kCwd, fuse->In("g"), O_RDONLY);
  }));
  absl::Cleanup close_source = [&] { Close(*fuse, source); };
  for (int flags : {O_DSYNC, O_SYNC}) {
    SCOPED_TRACE(flags == O_SYNC ? "O_SYNC" : "O_DSYNC");
    ASSERT_OK_AND_ASSIGN(FileDescriptor file, fuse->Serve([&] {
      return BackingOpenat(DirFd::kCwd, fuse->In("f"), O_RDWR | flags);
    }));
    absl::Cleanup close = [&] { Close(*fuse, file); };
    auto asked_by = [&](absl::FunctionRef<absl::Status()> change) {
      size_t from = fuse->LogSize();
      EXPECT_THAT(fuse->Serve(change), IsOk());
      return Asked(*fuse, from);
    };
    EXPECT_THAT(
        asked_by([&] { return BackingPwrite(file, "x", 1, 0).status(); }),
        ElementsAre("WRITE", "FSYNC"));
    EXPECT_THAT(asked_by([&] {
                  return BackingCopyFileRange(source, 0, file, 0, kReadSize, 0)
                      .status();
                }),
                ElementsAre("COPY"));
    EXPECT_THAT(
        asked_by([&] { return BackingFallocate(file, 0, 0, kReadSize); }),
        ElementsAre("FALLOCATE"));
  }
}

// F_SETFL takes O_SYNC and O_DSYNC without an error and changes neither
// (fs/fcntl.c:setfl, SETFL_MASK), so what an open asked for holds till its
// close.
TEST(FuseSyncOpenFactsTest, FSetflChangesNeitherSyncFlag) {
  ASSERT_OK_AND_ASSIGN(std::unique_ptr<RawFuse> fuse,
                       RawFuse::Mount("sync_setfl", {.dcfs_policy = true}));
  for (int opened : {0, O_DSYNC, O_SYNC}) {
    ASSERT_OK_AND_ASSIGN(FileDescriptor file, fuse->Serve([&] {
      return BackingOpenat(DirFd::kCwd, fuse->In("f"), O_RDWR | opened);
    }));
    absl::Cleanup close = [&] { Close(*fuse, file); };
    for (int asked : {0, O_DSYNC, O_SYNC}) {
      SCOPED_TRACE(absl::StrCat("opened with ", opened, ", set to ", asked));
      // O_APPEND shows that the call set what it can.
      EXPECT_THAT(syscalls::fcntl<F_SETFL>(file, asked | O_APPEND), IsOk());
      ASSERT_OK_AND_ASSIGN(int flags, syscalls::fcntl<F_GETFL>(file));
      EXPECT_EQ(flags & (O_SYNC | O_APPEND), opened | O_APPEND);
      EXPECT_THAT(syscalls::fcntl<F_SETFL>(file, asked), IsOk());
    }
  }
}

}  // namespace
}  // namespace dcfs
