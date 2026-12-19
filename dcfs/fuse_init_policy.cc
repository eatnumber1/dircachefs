// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
#include "dcfs/fuse_init_policy.h"

#include <cstdint>
#include <string_view>
#include <utility>

#include "absl/status/statusor.h"
#include "dcfs/fuse_wire.h"
#include "dcfs/status.h"

namespace dcfs {
namespace {

// libfuse's FUSE_DEFAULT_MAX_PAGES_LIMIT, the pages a write may span when
// the kernel offers FUSE_MAX_PAGES, and FUSE_DEFAULT_MAX_PAGES_PER_REQ, the
// kernel's own limit otherwise (lib/fuse_i.h and lib/fuse_lowlevel.c:
// _do_init, libfuse 3.18.2).
constexpr uint16_t kMaxPages = 256;
constexpr uint32_t kPagesWithoutMaxPages = 32;

}  // namespace

absl::StatusOr<InitChoice> ChooseInit(const InitOffer &offer,
                                      uint32_t max_backing_stack_depth,
                                      uint32_t page_size) {
  InitChoice choice = {.grants = InitGrants(offer), .limits = {}};
  // Required: DirCacheFS::Init's comment says why each is.
  for (auto [flag, name] :
       {std::pair{InitFlag::kPosixAcl, std::string_view("FUSE_POSIX_ACL")},
        std::pair{InitFlag::kDontMask, std::string_view("FUSE_DONT_MASK")},
        std::pair{InitFlag::kHandleKillprivV2,
                  std::string_view("FUSE_HANDLE_KILLPRIV_V2")}}) {
    if (!choice.grants.Grant(flag)) {
      return FailedPreconditionErrorBuilder()
             << "The kernel does not offer " << name
             << ", which dcfs requires; refusing to mount";
    }
  }
  // Granted when offered: libfuse's defaults (ASYNC_READ, AUTO_INVAL_DATA,
  // ASYNC_DIO, READDIRPLUS_AUTO for a filesystem with both readdirs;
  // INIT_EXT; MAX_PAGES; BIG_WRITES, which libfuse sets even unoffered but
  // every supported kernel offers), and DirCacheFS::Init's own.
  for (InitFlag flag :
       {InitFlag::kAsyncRead, InitFlag::kExportSupport, InitFlag::kBigWrites,
        InitFlag::kAutoInvalData, InitFlag::kDoReaddirplus,
        InitFlag::kReaddirplusAuto, InitFlag::kAsyncDio,
        InitFlag::kCacheSymlinks, InitFlag::kInitExt}) {
    choice.grants.Grant(flag);
  }
  bool max_pages = choice.grants.Grant(InitFlag::kMaxPages);
  bool passthrough = choice.grants.Grant(InitFlag::kPassthrough);
  choice.limits = {
      .max_readahead = offer.max_readahead,
      .max_write = (max_pages ? kMaxPages : kPagesWithoutMaxPages) * page_size,
      .max_pages = max_pages ? kMaxPages : uint16_t{0},
      // libfuse's se->conn.time_gran.
      .time_gran = 1,
      // libfuse's max_stack_depth counts the FUSE layer too.
      .max_stack_depth = passthrough ? max_backing_stack_depth + 1 : 0};
  return choice;
}

}  // namespace dcfs
