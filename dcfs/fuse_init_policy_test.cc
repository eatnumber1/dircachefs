// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
// The INIT reply dcfs chooses for an offer.
#include "dcfs/fuse_init_policy.h"

#include <linux/fuse.h>

#include <cstdint>
#include <string_view>
#include <utility>

#include "absl/status/status.h"
#include "absl/status/status_matchers.h"
#include "absl/status/statusor.h"
#include "fusewire/fuse_wire.h"
#include "fusewire/init_choice.h"
#include "gmock/gmock.h"
#include "gtest/gtest.h"

namespace dcfs {
namespace {

using ::absl_testing::IsOk;
using ::absl_testing::StatusIs;
using ::testing::HasSubstr;

// chosen: a 4 KiB page, a stack depth of 1 and a 128 KiB read-ahead.
constexpr uint32_t kPageSize = 4096;
constexpr uint32_t kDepth = 1;
constexpr uint32_t kReadahead = 131072;
// libfuse's FUSE_DEFAULT_MAX_PAGES_LIMIT (lib/fuse_i.h, libfuse 3.18.2).
constexpr uint16_t kMaxPages = 256;
// What dcfs grants when everything is offered (the design note's section
// 1.3).
constexpr uint64_t kGranted =
    FUSE_ASYNC_READ | FUSE_EXPORT_SUPPORT | FUSE_BIG_WRITES | FUSE_DONT_MASK |
    FUSE_AUTO_INVAL_DATA | FUSE_DO_READDIRPLUS | FUSE_READDIRPLUS_AUTO |
    FUSE_ASYNC_DIO | FUSE_POSIX_ACL | FUSE_MAX_PAGES | FUSE_CACHE_SYMLINKS |
    FUSE_HANDLE_KILLPRIV_V2 | FUSE_INIT_EXT | FUSE_PASSTHROUGH;
// Offered and never granted: locks, ATOMIC_O_TRUNC, WRITEBACK_CACHE,
// PARALLEL_DIROPS, SETXATTR_EXT, the splices, OVER_IO_URING,
// REQUEST_TIMEOUT and the rest.
constexpr uint64_t kNotGranted =
    FUSE_POSIX_LOCKS | FUSE_ATOMIC_O_TRUNC | FUSE_FLOCK_LOCKS |
    FUSE_SPLICE_READ | FUSE_SPLICE_WRITE | FUSE_SPLICE_MOVE |
    FUSE_WRITEBACK_CACHE | FUSE_NO_OPEN_SUPPORT | FUSE_PARALLEL_DIROPS |
    FUSE_HANDLE_KILLPRIV | FUSE_EXPLICIT_INVAL_DATA | FUSE_SETXATTR_EXT |
    FUSE_SECURITY_CTX | FUSE_CREATE_SUPP_GROUP | FUSE_OVER_IO_URING |
    FUSE_REQUEST_TIMEOUT | FUSE_HAS_RESEND | FUSE_ALLOW_IDMAP;

// kGranted without `flag`: 64 bits wide before it is complemented, as the
// header's lower flags are ints.
constexpr uint64_t GrantedWithout(uint64_t flag) { return kGranted & ~flag; }

InitOffer Offer(uint64_t flags) {
  return {.major = kFuseProtocolMajor,
          .minor = kFuseProtocolMinor,
          .max_readahead = kReadahead,
          .flags = flags};
}

TEST(FuseInitPolicyTest, EveryOfferedFlagDcfsWantsIsGrantedAndNoOther) {
  absl::StatusOr<InitChoice> choice =
      ChooseInit(Offer(kGranted | kNotGranted), kDepth, kPageSize,
                 SymlinkRereads::kKernel);
  ASSERT_THAT(choice, IsOk());
  EXPECT_EQ(choice->grants.flags(), kGranted);
  EXPECT_EQ(choice->limits.max_readahead, kReadahead);
  EXPECT_EQ(choice->limits.max_write, kMaxPages * kPageSize);
  EXPECT_EQ(choice->limits.max_pages, kMaxPages);
  EXPECT_EQ(choice->limits.time_gran, 1u);
  EXPECT_EQ(choice->limits.max_stack_depth, kDepth + 1);
}

// Every bit, those no kernel names yet among them
// (docs/rules/design/older-build-newer-kernel.md).
TEST(FuseInitPolicyTest, AFlagDcfsDoesNotKnowIsNotGranted) {
  absl::StatusOr<InitChoice> choice = ChooseInit(
      Offer(~uint64_t{0}), kDepth, kPageSize, SymlinkRereads::kKernel);
  ASSERT_THAT(choice, IsOk());
  EXPECT_EQ(choice->grants.flags(), kGranted);
}

TEST(FuseInitPolicyTest, WithoutPassthroughNoStackDepthIsNamed) {
  absl::StatusOr<InitChoice> choice =
      ChooseInit(Offer(GrantedWithout(FUSE_PASSTHROUGH)), kDepth, kPageSize,
                 SymlinkRereads::kKernel);
  ASSERT_THAT(choice, IsOk());
  EXPECT_EQ(choice->grants.flags(), GrantedWithout(FUSE_PASSTHROUGH));
  EXPECT_EQ(choice->limits.max_stack_depth, 0u);
}

TEST(FuseInitPolicyTest, WithoutMaxPagesAWriteIsTheKernelsDefault) {
  // libfuse's FUSE_DEFAULT_MAX_PAGES_PER_REQ.
  constexpr uint32_t kDefaultPages = 32;
  absl::StatusOr<InitChoice> choice =
      ChooseInit(Offer(GrantedWithout(FUSE_MAX_PAGES)), kDepth, kPageSize,
                 SymlinkRereads::kKernel);
  ASSERT_THAT(choice, IsOk());
  EXPECT_EQ(choice->grants.flags(), GrantedWithout(FUSE_MAX_PAGES));
  EXPECT_EQ(choice->limits.max_pages, 0);
  EXPECT_EQ(choice->limits.max_write, kDefaultPages * kPageSize);
}

TEST(FuseInitPolicyTest, TheKernelKeepsNoTargetWhoseReadsDcfsAnswers) {
  absl::StatusOr<InitChoice> choice =
      ChooseInit(Offer(kGranted), kDepth, kPageSize, SymlinkRereads::kDcfs);
  ASSERT_THAT(choice, IsOk());
  EXPECT_EQ(choice->grants.flags(), GrantedWithout(FUSE_CACHE_SYMLINKS));
}

// libfuse sets BIG_WRITES even when the kernel does not offer it; dcfs
// grants only what is offered. No supported kernel leaves it out (every
// recorded offer has it: dcfs/testonly/fuse_init_offers.h), so the two never
// differ on the wire; this pins what ChooseInit does if one did.
TEST(FuseInitPolicyTest, BigWritesIsGrantedOnlyWhenOffered) {
  absl::StatusOr<InitChoice> choice =
      ChooseInit(Offer(GrantedWithout(FUSE_BIG_WRITES)), kDepth, kPageSize,
                 SymlinkRereads::kKernel);
  ASSERT_THAT(choice, IsOk());
  EXPECT_EQ(choice->grants.flags(), GrantedWithout(FUSE_BIG_WRITES));
}

TEST(FuseInitPolicyTest, AnOfferWithoutARequiredFlagIsRefused) {
  using Flag = std::pair<uint64_t, std::string_view>;
  for (auto [flag, name] :
       {Flag{FUSE_POSIX_ACL, "FUSE_POSIX_ACL"},
        Flag{FUSE_DONT_MASK, "FUSE_DONT_MASK"},
        Flag{FUSE_HANDLE_KILLPRIV_V2, "FUSE_HANDLE_KILLPRIV_V2"}}) {
    SCOPED_TRACE(name);
    EXPECT_THAT(
        ChooseInit(Offer(GrantedWithout(flag)), kDepth, kPageSize,
                   SymlinkRereads::kKernel),
        StatusIs(absl::StatusCode::kFailedPrecondition, HasSubstr(name)));
  }
}

}  // namespace
}  // namespace dcfs
