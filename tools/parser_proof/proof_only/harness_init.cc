// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
// crux-llvm harness for the answer to INIT: for whatever flags a kernel offers,
// dcfs refuses exactly the offers that lack a flag it requires, and what it
// answers else (ChooseInit, then EncodeInit) connects every kernel dcfs serves,
// and is read there as dcfs meant it. What a kernel makes of an answer is
// written here after fs/fuse/inode.c:process_init_reply (Linux v6.12, v6.18 and
// v7.3-rc7, which differ in nothing below), with the kernel's own names of the
// flags (linux/fuse.h). What is assumed and what is trusted, main() says.
#include <linux/fuse.h>

#include <algorithm>
#include <cstddef>
#include <cstdint>

#include "absl/status/statusor.h"
#include "bedrock/span_of.h"
#include "dcfs/fuse_init_policy.h"
#include "fusewire/fuse_wire.h"
#include "fusewire/init_choice.h"
#include "tools/parser_proof/crucible.h"
#include "tools/parser_proof/harness_common.h"

namespace dcfs {
namespace {

constexpr int kUpper = 32;  // where flags2 begins
// include/linux/fs.h:FILESYSTEM_MAX_STACK_DEPTH.
constexpr uint32_t kMaxStackDepth = 2;
// fs/fuse/fuse_i.h:FUSE_DEFAULT_MAX_PAGES_PER_REQ.
constexpr uint32_t kPagesPerRequest = 32;
constexpr uint32_t kMinimumMaxWrite = 4096;

// The three that dcfs refuses to serve without (DirCacheFS::Init says why).
constexpr uint64_t kRequired =
    FUSE_POSIX_ACL | FUSE_DONT_MASK | FUSE_HANDLE_KILLPRIV_V2;

// All that an answer may grant: the flags dcfs is written for. Any other, one
// of a later kernel too, may change what the kernel sends (SETXATTR_EXT makes a
// request longer, SECURITY_CTX and CREATE_SUPP_GROUP add extensions), leave out
// (an open, with NO_OPEN_SUPPORT), keep to itself (WRITEBACK_CACHE) or send at
// once (PARALLEL_DIROPS), and dcfs would not know.
constexpr uint64_t kWrittenFor =
    kRequired | FUSE_ASYNC_READ | FUSE_EXPORT_SUPPORT | FUSE_BIG_WRITES |
    FUSE_AUTO_INVAL_DATA | FUSE_DO_READDIRPLUS | FUSE_READDIRPLUS_AUTO |
    FUSE_ASYNC_DIO | FUSE_MAX_PAGES | FUSE_CACHE_SYMLINKS | FUSE_INIT_EXT |
    FUSE_PASSTHROUGH;

// The flags a kernel reads in an answer: flags2 only where the answer has
// FUSE_INIT_EXT.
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

void CheckLimits(const fuse_init_out &out, uint32_t page_size) {
  uint32_t pages = (FlagsRead(out) & FUSE_MAX_PAGES) != 0
                       ? std::max<uint32_t>(out.max_pages, 1)
                       : kPagesPerRequest;
  // A WRITE is as long as its pages, no more and no less.
  Check(out.max_write == pages * page_size, "max-write");
  Check(out.max_write >= kMinimumMaxWrite, "max-write-taken");
  // fs/fuse/dev.c:fuse_dev_do_read refuses a read with less room.
  Check(ReadBufferSize(page_size) >=
            std::max<size_t>(
                FUSE_MIN_READ_BUFFER,
                sizeof(fuse_in_header) + sizeof(fuse_write_in) + out.max_write),
        "read-buffer");
  // 0 leaves the kernel's own; a request timeout would end the connection.
  Check(out.max_background == 0 && out.congestion_threshold == 0 &&
            out.request_timeout == 0 && out.map_alignment == 0,
        "limits-unset");
  Check(out.time_gran == 1, "time-gran");
}

void CheckAnswer(const InitChoice &choice, const InitOffer &offer,
                 uint32_t backing_depth, uint32_t page_size,
                 SymlinkRereads rereads) {
  auto body = EncodeInit(choice.grants, choice.limits);
  static_assert(sizeof(body) == sizeof(fuse_init_out));
  auto out = Load<fuse_init_out>(body);
  // Else the mount has a connection error; and from minor 23 on the answer is
  // the whole struct (fs/fuse/inode.c:fuse_new_init sends for one).
  Check(out.major == FUSE_KERNEL_VERSION, "major");
  Check(out.minor == FUSE_KERNEL_MINOR_VERSION, "minor");
  uint64_t read = FlagsRead(out);
  Check((read & ~offer.flags) == 0, "granted-unoffered");
  Check((read & kRequired) == kRequired, "required");
  Check((read & ~kWrittenFor) == 0, "not-written-for");
  // Passthrough wherever it is offered, unless the backing is stacked as deep
  // as the kernel allows: then it is off, and nobody is told.
  bool offered = (offer.flags & FUSE_PASSTHROUGH) != 0;
  uint32_t depth =
      offered && backing_depth < kMaxStackDepth ? backing_depth + 1 : 0;
  Check(PassthroughDepth(out) == depth, "passthrough");
  bool keeps = (read & FUSE_CACHE_SYMLINKS) != 0;
  Check(keeps == (rereads == SymlinkRereads::kKernel &&
                  (offer.flags & FUSE_CACHE_SYMLINKS) != 0),
        "symlinks");
  Check(out.max_readahead == offer.max_readahead, "max-readahead");
  CheckLimits(out, page_size);
}

}  // namespace
}  // namespace dcfs

int main() {
  // Trusted, not proved: SessionLoop::AnswerInit has checked major and minor
  // before (ChooseInit reads neither).
  dcfs::InitOffer offer{
      .major = FUSE_KERNEL_VERSION,
      .minor = FUSE_KERNEL_MINOR_VERSION,
      .max_readahead = static_cast<uint32_t>(dcfs::CrucibleInt64("readahead")),
      .flags = static_cast<uint64_t>(dcfs::CrucibleInt64("flags"))};
  // Assumed: the upper flags came with FUSE_INIT_EXT. The decoder joins them
  // only then (proved: harness_ops.cc, FUSE_INIT).
  dcfs::Assume((offer.flags >> dcfs::kUpper) == 0 ||
               (offer.flags & FUSE_INIT_EXT) != 0);
  // Assumed: a page is 4 KiB to 64 KiB, and the backing is stacked no deeper
  // than a kernel allows a file system to be.
  auto page_size = static_cast<uint32_t>(dcfs::CrucibleInt64("page_size"));
  constexpr uint32_t kSmallestPage = 4096;
  constexpr uint32_t kLargestPage = 65536;
  dcfs::Assume(page_size >= kSmallestPage && page_size <= kLargestPage &&
               page_size % kSmallestPage == 0);
  auto depth = static_cast<uint32_t>(dcfs::CrucibleInt64("depth"));
  dcfs::Assume(depth <= dcfs::kMaxStackDepth);
  dcfs::SymlinkRereads rereads = dcfs::CrucibleInt64("rereads") == 0
                                     ? dcfs::SymlinkRereads::kKernel
                                     : dcfs::SymlinkRereads::kDcfs;
  // Trusted, not proved: that DirCacheFS::Init asks with the machine's page
  // size, the backing's depth and its rule for access times, and that
  // SessionLoop sends these bytes.
  absl::StatusOr<dcfs::InitChoice> choice =
      dcfs::ChooseInit(offer, depth, page_size, rereads);
  bool serves = (offer.flags & dcfs::kRequired) == dcfs::kRequired;
  dcfs::Check(choice.ok() == serves, "verdict");
#ifdef VACUITY_REFUSE
  dcfs::Check(choice.ok(), "vacuity-refuse");
#endif
#ifdef VACUITY_ACCEPT
  dcfs::Check(!choice.ok(), "vacuity-accept");
#endif
  if (choice.ok()) {
    dcfs::CheckAnswer(*choice, offer, depth, page_size, rereads);
  }
  return 0;
}
