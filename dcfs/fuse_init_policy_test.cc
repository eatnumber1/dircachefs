// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
// The INIT reply dcfs chooses for an offer, and what a kernel makes of it.
#include "dcfs/fuse_init_policy.h"

#include <linux/fuse.h>

#include <algorithm>
#include <cstddef>
#include <cstdint>
#include <string_view>
#include <utility>

#include "absl/status/status.h"
#include "absl/status/status_matchers.h"
#include "absl/status/statusor.h"
#include "bedrock/proof/proved_test.h"
#include "bedrock/span_of.h"
#include "dcfs/read_buffer.h"
#include "fusewire/fuse_wire.h"
#include "fusewire/init_choice.h"
#include "gmock/gmock.h"
#include "gtest/gtest.h"

namespace dcfs {
namespace {

using ::absl_testing::StatusIs;
using ::testing::HasSubstr;

constexpr int kUpper = 32;  // where flags2 begins
constexpr uint32_t kSmallestPage = 4096;
constexpr uint32_t kLargestPage = 65536;
// include/linux/fs.h:FILESYSTEM_MAX_STACK_DEPTH.
constexpr uint32_t kMaxStackDepth = 2;
// fs/fuse/fuse_i.h:FUSE_DEFAULT_MAX_PAGES_PER_REQ.
constexpr uint32_t kPagesPerRequest = 32;
// libfuse's FUSE_DEFAULT_MAX_PAGES_LIMIT (lib/fuse_i.h, libfuse 3.18.2).
constexpr uint32_t kMaxPages = 256;
constexpr uint32_t kMinimumMaxWrite = 4096;

// The three that dcfs refuses to serve without (DirCacheFS::Init says why).
constexpr uint64_t kRequired =
    FUSE_POSIX_ACL | FUSE_DONT_MASK | FUSE_HANDLE_KILLPRIV_V2;

// All that an answer may grant: the flags dcfs is written for. Any other, one
// of a later kernel too (docs/rules/design/older-build-newer-kernel.md), may
// change what the kernel sends (SETXATTR_EXT makes a request longer,
// SECURITY_CTX and CREATE_SUPP_GROUP add extensions), leave out (an open, with
// NO_OPEN_SUPPORT), keep to itself (WRITEBACK_CACHE), send at once
// (PARALLEL_DIROPS) or make of an answer (ASYNC_DIO, EIO of a short write), and
// dcfs would not know.
constexpr uint64_t kWrittenFor =
    kRequired | FUSE_ASYNC_READ | FUSE_EXPORT_SUPPORT | FUSE_BIG_WRITES |
    FUSE_AUTO_INVAL_DATA | FUSE_DO_READDIRPLUS | FUSE_READDIRPLUS_AUTO |
    FUSE_MAX_PAGES | FUSE_CACHE_SYMLINKS | FUSE_INIT_EXT | FUSE_PASSTHROUGH;

InitOffer Offer(uint64_t flags, uint32_t max_readahead) {
  // SessionLoop::AnswerInit has checked major and minor before (ChooseInit
  // reads neither).
  return {.major = kFuseProtocolMajor,
          .minor = kFuseProtocolMinor,
          .max_readahead = max_readahead,
          .flags = flags};
}

// Any flags that the decoder can give: the upper ones only with FUSE_INIT_EXT
// (proved in fusewire: proofs/proof_only/harness_ops.cc, FUSE_INIT). The
// required ones have a value of their own, for the native run, whose few
// values of 64 bits seldom have all three.
uint64_t AnyFlags() {
  uint64_t flags = Any64("flags");
  if (Either("required offered")) flags |= kRequired;
  if ((flags & FUSE_INIT_EXT) == 0) flags &= (uint64_t{1} << kUpper) - 1;
  return flags;
}

// The flags a kernel reads in an answer: flags2 only where the answer has
// FUSE_INIT_EXT. This and the next two are written after
// fs/fuse/inode.c:process_init_reply (Linux v6.12, v6.18 and v7.3-rc7, which
// differ in nothing here).
uint64_t FlagsRead(const fuse_init_out &out) {
  uint64_t flags = out.flags;
  if ((flags & FUSE_INIT_EXT) != 0) flags |= uint64_t{out.flags2} << kUpper;
  return flags;
}

// The stack depth a kernel takes passthrough with, 0 for none.
uint32_t PassthroughDepth(const fuse_init_out &out) {
  bool takes = (FlagsRead(out) & FUSE_PASSTHROUGH) != 0 &&
               out.max_stack_depth > 0 &&
               out.max_stack_depth <= kMaxStackDepth &&
               (FlagsRead(out) & FUSE_WRITEBACK_CACHE) == 0;
  return takes ? out.max_stack_depth : 0;
}

void ExpectLimits(const fuse_init_out &out, uint32_t page_size,
                  CloseOrder close_order) {
  bool max_pages = (FlagsRead(out) & FUSE_MAX_PAGES) != 0;
  SOMETIMES(!max_pages);
  EXPECT_EQ(out.max_pages, (max_pages ? kMaxPages : 0));
  // A WRITE is as long as its pages, no more and no less.
  uint32_t pages =
      max_pages ? std::max<uint32_t>(out.max_pages, 1) : kPagesPerRequest;
  EXPECT_EQ(out.max_write, pages * page_size);
  EXPECT_TRUE(out.max_write >= kMinimumMaxWrite);
  // fs/fuse/dev.c:fuse_dev_do_read refuses a read with less room.
  size_t room = ReadBufferSize(page_size);
  EXPECT_TRUE(room >= FUSE_MIN_READ_BUFFER);
  EXPECT_TRUE(room >=
              sizeof(fuse_in_header) + sizeof(fuse_write_in) + out.max_write);
  // 0 leaves the kernel's own; a request timeout would end the connection.
  bool kept = close_order == CloseOrder::kKept &&
              (FlagsRead(out) & FUSE_PASSTHROUGH) != 0;
  SOMETIMES(kept);
  EXPECT_EQ(out.max_background, (kept ? UINT16_MAX : 0));
  EXPECT_EQ(out.congestion_threshold, 0);
  EXPECT_EQ(out.request_timeout, 0);
  EXPECT_EQ(out.map_alignment, 0);
  EXPECT_EQ(out.time_gran, 1U);
}

// `granted` is what dcfs grants of the offer, and `backing_depth` the
// backing's.
void ExpectAnswer(const InitChoice &choice, const InitOffer &offer,
                  uint64_t granted, uint32_t backing_depth, uint32_t page_size,
                  CloseOrder close_order) {
  auto body = EncodeInit(choice.grants, choice.limits);
  static_assert(sizeof(body) == sizeof(fuse_init_out));
  auto out = Load<fuse_init_out>(body);
  // Else the mount has a connection error; and from minor 23 on the answer is
  // the whole struct (fs/fuse/inode.c:fuse_new_init sends for one).
  EXPECT_EQ(out.major, uint32_t{FUSE_KERNEL_VERSION});
  EXPECT_EQ(out.minor, uint32_t{FUSE_KERNEL_MINOR_VERSION});
  EXPECT_EQ(FlagsRead(out), granted);
  // Passthrough wherever it is offered, unless the backing is stacked as deep
  // as the kernel allows: then it is off, and nobody is told.
  bool offered = (offer.flags & FUSE_PASSTHROUGH) != 0;
  uint32_t depth =
      offered && backing_depth < kMaxStackDepth ? backing_depth + 1 : 0;
  SOMETIMES(depth > 0);
  EXPECT_EQ(PassthroughDepth(out), depth);
  EXPECT_EQ(out.max_stack_depth, (offered ? backing_depth + 1 : 0));
  EXPECT_EQ(out.max_readahead, offer.max_readahead);
  ExpectLimits(out, page_size, close_order);
}

// Trusted, not proved: that DirCacheFS::Init asks with the machine's page size,
// the backing's depth and its rule for access times, and says that the order of
// closes is kept exactly where the backing is NFS; and that SessionLoop sends
// these bytes.
PROVED_TEST(FuseInitPolicyTest, EveryKernelReadsTheAnswerAsDcfsMeantIt) {
  InitOffer offer = Offer(AnyFlags(), Any32("readahead"));
  uint32_t page_size =
      kSmallestPage *
      (Any32UpTo("page over 4 KiB", (kLargestPage / kSmallestPage) - 1) + 1);
  // A backing is stacked no deeper than a kernel allows a file system to be.
  uint32_t backing_depth = Any32UpTo("depth", kMaxStackDepth);
  bool keeps = Either("the kernel keeps targets");
  bool acls = Either("the source has ACLs");
  CloseOrder close_order =
      Either("closes in order") ? CloseOrder::kKept : CloseOrder::kMayBePassed;
  absl::StatusOr<InitChoice> choice =
      ChooseInit(offer, backing_depth, page_size,
                 keeps ? SymlinkRereads::kKernel : SymlinkRereads::kDcfs,
                 acls ? PosixAcls::kKernel : PosixAcls::kNobody, close_order);
  uint64_t required = kRequired;
  if (!acls) required &= ~uint64_t{FUSE_POSIX_ACL};
  bool serves = (offer.flags & required) == required;
  EXPECT_EQ(choice.ok(), serves);
  SOMETIMES(choice.ok());
  SOMETIMES(!choice.ok());
  // BIG_WRITES too only when offered, which libfuse sets always.
  uint64_t granted = offer.flags & kWrittenFor;
  if (!keeps) granted &= ~uint64_t{FUSE_CACHE_SYMLINKS};
  if (!acls) granted &= ~uint64_t{FUSE_POSIX_ACL};
  if (choice.ok()) {
    ExpectAnswer(*choice, offer, granted, backing_depth, page_size,
                 close_order);
  }
}

TEST(FuseInitPolicyTest, ARefusalNamesTheFlagThatIsMissing) {
  using Flag = std::pair<uint64_t, std::string_view>;
  for (auto [flag, name] :
       {Flag{FUSE_POSIX_ACL, "FUSE_POSIX_ACL"},
        Flag{FUSE_DONT_MASK, "FUSE_DONT_MASK"},
        Flag{FUSE_HANDLE_KILLPRIV_V2, "FUSE_HANDLE_KILLPRIV_V2"}}) {
    SCOPED_TRACE(name);
    EXPECT_THAT(
        ChooseInit(Offer(kWrittenFor & ~flag, 0), 1, kSmallestPage,
                   SymlinkRereads::kKernel, PosixAcls::kKernel,
                   CloseOrder::kMayBePassed),
        StatusIs(absl::StatusCode::kFailedPrecondition, HasSubstr(name)));
  }
}

}  // namespace
}  // namespace dcfs
