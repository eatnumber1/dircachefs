// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
// What each tested kernel offers in FUSE_INIT, as
// test/qemu/guest/kernel_facts_fuse_init_test.cc pins it on every kernel
// the guests run, and as dcfs/testonly/fuse_wire_cases.cc's INIT cases
// take it: the offers dcfs's INIT reply is compared with libfuse's for.
// Includes the protocol header of //third_party/linux_uapi, so not for a
// translation unit that includes libfuse's fuse_kernel.h.
#ifndef DCFS_TESTONLY_FUSE_INIT_OFFERS_H_
#define DCFS_TESTONLY_FUSE_INIT_OFFERS_H_

#include <linux/fuse.h>

#include <cstdint>
#include <optional>
#include <string_view>

namespace dcfs {

// One kernel's offer.
struct InitOfferFacts {
  uint32_t minor = 0;
  uint32_t max_readahead = 0;
  uint64_t flags = 0;
};

// The flags all three tested kernels offer: the fixed set of
// fs/fuse/inode.c:fuse_send_init (Linux v6.12), with FUSE_PASSTHROUGH
// (CONFIG_FUSE_PASSTHROUGH is on in every guest kernel), and without
// FUSE_OVER_IO_URING (the fuse module's enable_uring is off) or the DAX
// flags (no CONFIG_FUSE_DAX).
inline constexpr uint64_t kOfferedFrom612 =
    FUSE_ASYNC_READ | FUSE_POSIX_LOCKS | FUSE_ATOMIC_O_TRUNC |
    FUSE_EXPORT_SUPPORT | FUSE_BIG_WRITES | FUSE_DONT_MASK | FUSE_SPLICE_WRITE |
    FUSE_SPLICE_MOVE | FUSE_SPLICE_READ | FUSE_FLOCK_LOCKS |
    FUSE_HAS_IOCTL_DIR | FUSE_AUTO_INVAL_DATA | FUSE_DO_READDIRPLUS |
    FUSE_READDIRPLUS_AUTO | FUSE_ASYNC_DIO | FUSE_WRITEBACK_CACHE |
    FUSE_NO_OPEN_SUPPORT | FUSE_PARALLEL_DIROPS | FUSE_HANDLE_KILLPRIV |
    FUSE_POSIX_ACL | FUSE_ABORT_ERROR | FUSE_MAX_PAGES | FUSE_CACHE_SYMLINKS |
    FUSE_NO_OPENDIR_SUPPORT | FUSE_EXPLICIT_INVAL_DATA |
    FUSE_HANDLE_KILLPRIV_V2 | FUSE_SETXATTR_EXT | FUSE_INIT_EXT |
    FUSE_SECURITY_CTX | FUSE_CREATE_SUPP_GROUP | FUSE_HAS_EXPIRE_ONLY |
    FUSE_DIRECT_IO_ALLOW_MMAP | FUSE_PASSTHROUGH | FUSE_NO_EXPORT_SUPPORT |
    FUSE_HAS_RESEND | FUSE_ALLOW_IDMAP;

// The read-ahead every offer names: the new mount's s_bdi->ra_pages in
// bytes (fs/fuse/inode.c:fuse_send_init), a fresh bdi's default,
// VM_READAHEAD_PAGES, 128 KiB (include/linux/pagemap.h, Linux v7.3-rc7).
inline constexpr uint32_t kReadahead = 128 * 1024;

// The protocol minor of each tested kernel (include/uapi/linux/fuse.h of
// v6.12, v6.18 and v7.3).
inline constexpr uint32_t kMinor612 = 41;
inline constexpr uint32_t kMinor618 = 45;
inline constexpr uint32_t kMinor73 = 46;

// The offers measured on the tested kernels (6.12.122, 6.18.68 and 7.3.9,
// 2026-12-19), by the kernel's "major.minor". Linux 6.15 added
// FUSE_REQUEST_TIMEOUT (protocol 7.43), which dcfs never grants.
inline std::optional<InitOfferFacts> RecordedInitOffer(
    std::string_view series) {
  if (series == "6.12") {
    return InitOfferFacts{.minor = kMinor612,
                          .max_readahead = kReadahead,
                          .flags = kOfferedFrom612};
  }
  if (series == "6.18") {
    return InitOfferFacts{.minor = kMinor618,
                          .max_readahead = kReadahead,
                          .flags = kOfferedFrom612 | FUSE_REQUEST_TIMEOUT};
  }
  if (series == "7.3") {
    return InitOfferFacts{.minor = kMinor73,
                          .max_readahead = kReadahead,
                          .flags = kOfferedFrom612 | FUSE_REQUEST_TIMEOUT};
  }
  return std::nullopt;
}

}  // namespace dcfs

#endif  // DCFS_TESTONLY_FUSE_INIT_OFFERS_H_
