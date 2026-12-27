// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
// What the FUSE device takes as a reply and as a read's buffer, what a program
// gets of an ioctl's reply, what a read-only remount of a FUSE mount does, and
// what the kernel makes of the limits and the stack depth of an INIT reply.
// The server is fusewire/testonly/raw_fuse.h; no dcfs. Read at Linux v6.12,
// v6.18 and v7.3-rc7, and run on each.
#include <fcntl.h>
#include <linux/fs.h>
#include <linux/fuse.h>
#include <linux/stat.h>
#include <sys/mount.h>  // IWYU pragma: keep (MS_* macros)

#include <array>
#include <bit>
#include <cerrno>
#include <cstddef>
#include <cstdint>
#include <future>
#include <memory>
#include <string>
#include <string_view>
#include <vector>

#include "absl/container/fixed_array.h"
#include "absl/functional/function_ref.h"
#include "absl/status/status.h"
#include "absl/status/status_macros.h"
#include "absl/status/status_matchers.h"
#include "absl/status/statusor.h"
#include "absl/strings/str_cat.h"
#include "bedrock/backing_syscalls.h"
#include "bedrock/fd.h"
#include "bedrock/ioctl_requests.h"  // IWYU pragma: keep
#include "bedrock/status.h"
#include "bedrock/testonly/assert_ok_and_assign.h"
#include "bedrock/testonly/files.h"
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

// The errno, 0 for none, of the write of a reply to `unique` whose header has
// `error` and says it is `extra` bytes longer than it is, with `body` after it.
int WriteReply(const RawFuse &fuse, uint64_t unique, int32_t error,
               std::string_view body = "", uint32_t extra = 0) {
  fuse_out_header header = {};
  header.len = static_cast<uint32_t>(sizeof(header) + body.size()) + extra;
  header.error = error;
  header.unique = unique;
  auto head = std::bit_cast<std::array<char, sizeof(header)>>(header);
  std::string bytes =
      absl::StrCat(std::string_view(head.data(), head.size()), body);
  return StatusToErrno(
      BackingWrite(fuse.device(), bytes.data(), bytes.size()).status());
}

// What a STATFS's replies came to.
struct Answered {
  std::vector<int> writes;  // of each reply the server wrote, WriteReply's
  int got = 0;              // the errno the program got
};

// Makes a STATFS of a new mount, whose server answers it with `answer`.
absl::StatusOr<Answered> StatfsAnsweredBy(
    std::string_view name,
    absl::FunctionRef<std::vector<int>(const RawFuse &, uint64_t unique)>
        answer) {
  ASSIGN_OR_RETURN(std::unique_ptr<RawFuse> fuse, RawFuse::Mount(name, {}));
  std::promise<std::vector<int>> writes;
  std::future<std::vector<int>> written = writes.get_future();
  fuse->OnNext(FUSE_STATFS, [&](const RequestHeader &header) {
    writes.set_value(answer(*fuse, header.unique));
    return true;
  });
  absl::Status got = fuse->Serve([&] { return Barrier(*fuse); });
  // The mount's one STATFS has been answered, or none came.
  if (fuse->ActIsDue()) return InternalErrorBuilder() << "no STATFS came";
  return Answered{.writes = written.get(), .got = StatusToErrno(got)};
}

// An error outside -511 to 0, or a length that is not the message's, is
// refused before the request is looked for (fs/fuse/dev.c:fuse_dev_do_write),
// which waits on for a right one.
TEST(FuseReplyFactsTest, AnErrorOutOfRangeLeavesTheRequestWaiting) {
  constexpr int32_t kRefused = -512;
  ASSERT_OK_AND_ASSIGN(
      Answered answered,
      StatfsAnsweredBy("error_range", [](const RawFuse &fuse, uint64_t unique) {
        return std::vector<int>{WriteReply(fuse, unique, 1),
                                WriteReply(fuse, unique, kRefused),
                                WriteReply(fuse, unique, kRefused - 1),
                                WriteReply(fuse, unique, -EIO, "", /*extra=*/1),
                                WriteReply(fuse, unique, kRefused + 1)};
      }));
  EXPECT_THAT(answered.writes, ElementsAre(EINVAL, EINVAL, EINVAL, EINVAL, 0));
  EXPECT_EQ(answered.got, -(kRefused + 1));
}

// A body that is not the request's, or one after an error, is refused once the
// request is found (the same function), and the request ends with EIO: a
// second reply finds none. The body after the error is of the right size, so
// that only the error can be what refuses it.
TEST(FuseReplyFactsTest, AWrongBodyEndsTheRequestWithEio) {
  for (int32_t error : {-ENOENT, 0}) {
    ASSERT_OK_AND_ASSIGN(
        Answered answered,
        StatfsAnsweredBy(
            error == 0 ? "short_body" : "error_with_a_body",
            [error](const RawFuse &fuse, uint64_t unique) {
              std::string body(kFuseStatfsOutSize - (error == 0 ? 1 : 0), '\0');
              return std::vector<int>{WriteReply(fuse, unique, error, body),
                                      WriteReply(fuse, unique, -ENOENT)};
            }));
    EXPECT_THAT(answered.writes, ElementsAre(EINVAL, ENOENT)) << error;
    EXPECT_EQ(answered.got, EIO) << error;
  }
}

// A read needs a buffer of the largest WRITE that the INIT reply allows, with
// its two headers, whatever is queued (fs/fuse/dev.c:fuse_dev_do_read).
TEST(FuseReplyFactsTest, ABufferBelowTheLargestWriteIsEinval) {
  ASSERT_OK_AND_ASSIGN(std::unique_ptr<RawFuse> fuse,
                       RawFuse::Mount("read_buffer", {}));
  ASSERT_THAT(fuse->Serve([&] { return Barrier(*fuse); }), IsOk());
  constexpr size_t kNeeded =
      sizeof(fuse_in_header) + sizeof(fuse_write_in) + kMaxWrite;
  absl::FixedArray<char> buffer(kNeeded);
  auto read = [&](size_t size) {
    return StatusToErrno(
        BackingRead(fuse->device(), buffer.data(), size).status());
  };
  EXPECT_EQ(read(kNeeded - 1), EINVAL);
  EXPECT_EQ(read(kNeeded), EAGAIN);
}

// An ioctl's reply has a result of its own, and the program gets both an error
// there and the bytes after it (fs/fuse/ioctl.c:fuse_do_ioctl).
TEST(FuseReplyFactsTest, AnIoctlsErrorComesWithItsBytes) {
  ASSERT_OK_AND_ASSIGN(std::unique_ptr<RawFuse> fuse,
                       RawFuse::Mount("ioctl_result", {}));
  constexpr uint32_t kVersion = 0x01020304;
  fuse->OnNext(FUSE_IOCTL, [&](const RequestHeader &header) {
    auto out = std::bit_cast<std::array<char, sizeof(kVersion)>>(kVersion);
    fuse->Send(header.unique,
               EncodeIoctl(-EBUSY, std::string_view(out.data(), out.size())));
    return true;
  });
  uint32_t version = 0;
  absl::Status got = fuse->Serve([&]() -> absl::Status {
    ASSIGN_OR_RETURN(FileDescriptor file,
                     BackingOpenat(DirFd::kCwd, fuse->In("f"), O_RDONLY));
    return BackingIoctl<FS_IOC_GETVERSION>(file, &version).status();
  });
  EXPECT_EQ(StatusToErrno(got), EBUSY) << got;
  EXPECT_EQ(version, kVersion);
}

// `mount -o remount,ro` of a FUSE mount: EBUSY while a file of it is open for
// writing (fs/namespace.c:sb_prepare_remount_readonly), else a success that
// asks the server for nothing (fs/fuse/inode.c:fuse_reconfigure, whose
// fuse_sync_fs asks no server of /dev/fuse): it hears only the FORGETs of what
// no program holds (fs/super.c:reconfigure_super's shrink_dcache_sb). A new
// writer is refused after it.
TEST(FuseReplyFactsTest, AReadOnlyRemountIsRefusedToAWriterAndSendsNoSync) {
  ASSERT_OK_AND_ASSIGN(std::unique_ptr<RawFuse> fuse,
                       RawFuse::Mount("read_only_remount", {}));
  auto open = [&](int flags) {
    return fuse->Serve(
        [&] { return BackingOpenat(DirFd::kCwd, fuse->In("f"), flags); });
  };
  auto barrier = [&] { return fuse->Serve([&] { return Barrier(*fuse); }); };
  auto remount = [&] {
    return StatusToErrno(fuse->Serve([&] {
      return BackingMount(nullptr, fuse->mountpoint(), nullptr,
                          MS_REMOUNT | MS_RDONLY, nullptr);
    }));
  };
  {
    ASSERT_OK_AND_ASSIGN(FileDescriptor writer, open(O_WRONLY));
    EXPECT_EQ(remount(), EBUSY);
    // Its FLUSH is answered.
    ASSERT_THAT(fuse->Serve([&] { return writer.Close(); }), IsOk());
  }
  ASSERT_THAT(barrier(), IsOk());
  size_t before = fuse->LogSize();
  EXPECT_EQ(remount(), 0);
  // A request queued before the barrier's is read before it.
  ASSERT_THAT(barrier(), IsOk());
  std::vector<uint32_t> sent;
  for (const DecodedRequest &request : fuse->Decoded(before)) {
    if (request.header.opcode != FUSE_FORGET) {
      sent.push_back(request.header.opcode);
    }
  }
  EXPECT_THAT(sent, ElementsAre(uint32_t{FUSE_STATFS})) << "the barrier's";
  EXPECT_EQ(StatusToErrno(open(O_WRONLY).status()), EROFS);
}

// An INIT reply whose max_background and congestion_threshold are 0 leaves the
// kernel its own (fs/fuse/inode.c:process_init_limits), which fusectl shows.
TEST(FuseReplyFactsTest, ALimitOfZeroLeavesTheKernelItsOwn) {
  ASSERT_OK_AND_ASSIGN(std::unique_ptr<RawFuse> fuse,
                       RawFuse::Mount("zero_limits", {}));
  // Its INIT has been answered once a request after it has.
  ASSERT_THAT(fuse->Serve([&] { return Barrier(*fuse); }), IsOk());
  ASSERT_OK_AND_ASSIGN(struct statx stx,
                       BackingStatx(DirFd::kCwd, fuse->mountpoint(),
                                    AT_STATX_DONT_SYNC, STATX_BASIC_STATS));
  std::string fusectl = absl::StrCat(TestTmp(), "/fusectl");
  ASSERT_THAT(Mkdir(fusectl), IsOk());
  ASSERT_THAT(BackingMount("fusectl", fusectl, "fusectl", 0, nullptr), IsOk());
  std::string connection = absl::StrCat(fusectl, "/", stx.stx_dev_minor);
  EXPECT_THAT(ReadFileToString(absl::StrCat(connection, "/max_background")),
              IsOkAndHolds("12\n"));
  EXPECT_THAT(
      ReadFileToString(absl::StrCat(connection, "/congestion_threshold")),
      IsOkAndHolds("9\n"));
  EXPECT_THAT(BackingUmount2(fusectl, 0), IsOk());
}

// The stacking depth of a FUSE superblock is the max_stack_depth its server
// declared (fs/fuse/inode.c:process_init_reply): an overlayfs, one deeper than
// its deepest layer, is EINVAL over one of 2, the most the kernel allows
// (fs/overlayfs/super.c:ovl_get_layers, FILESYSTEM_MAX_STACK_DEPTH).
TEST(FuseReplyFactsTest, TheDeclaredStackDepthIsTheSuperblocks) {
  std::vector<int> mounted;
  for (uint32_t depth : {1u, 2u}) {
    std::string name = absl::StrCat("depth_", depth);
    ASSERT_OK_AND_ASSIGN(
        std::unique_ptr<RawFuse> fuse,
        RawFuse::Mount(name, {.passthrough = true, .max_stack_depth = depth}));
    ASSERT_THAT(fuse->Serve([&] { return Barrier(*fuse); }), IsOk());
    std::string other = absl::StrCat(TestTmp(), "/", name, "_other");
    std::string over = absl::StrCat(TestTmp(), "/", name, "_over");
    ASSERT_THAT(Mkdir(other), IsOk());
    ASSERT_THAT(Mkdir(over), IsOk());
    std::string layers =
        absl::StrCat("lowerdir=", fuse->mountpoint(), ":", other);
    absl::Status mount = fuse->Serve([&] {
      return BackingMount("overlay", over, "overlay", 0, layers.c_str());
    });
    mounted.push_back(StatusToErrno(mount));
    if (mount.ok()) {
      EXPECT_THAT(fuse->Serve([&] { return BackingUmount2(over, 0); }), IsOk());
    }
  }
  EXPECT_THAT(mounted, ElementsAre(0, EINVAL));
}

}  // namespace
}  // namespace dcfs
