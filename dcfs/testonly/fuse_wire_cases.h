// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
// What the tests of the FUSE wire format share: the INIT offers of the tested
// kernels as cases (fuse_init_offers.h), the index of a request type in
// RequestBody, and a spelling of a decoded request to compare two decodings.
#ifndef DCFS_TESTONLY_FUSE_WIRE_CASES_H_
#define DCFS_TESTONLY_FUSE_WIRE_CASES_H_

#include <cstddef>
#include <cstdint>
#include <string>
#include <type_traits>
#include <variant>
#include <vector>

#include "fusewire/fuse_wire.h"

namespace dcfs {

// An INIT offer as the kernel's fuse_init_in carries it, and the stack depth
// DirCacheFS::Init declares for it (dcfs/dir_cache_fs.cc), written out.
struct InitCase {
  std::string name;
  uint32_t minor = 0;
  uint32_t max_readahead = 0;
  uint64_t flags = 0;  // flags | flags2 << 32
  uint32_t max_backing_stack_depth = 0;
};

std::vector<InitCase> InitCases();

// A decoded request spelled out: the op, the node, the caller, the umask of
// MKNOD, MKDIR, CREATE and TMPFILE, then the op's own fields (SETATTR's
// valid bits AttrChanges names, a copy's length). Two decodings that spell
// the same are the same in every field this names.
std::string Describe(const DecodedRequest &request);

// The index of request type `T` in RequestBody (fuse_wire.h), which names a
// request type at run time: RequestBody::index() of a decoded request.
template <typename T, size_t kIndex = 0>
constexpr size_t RequestIndex() {
  if constexpr (std::is_same_v<
                    T, std::variant_alternative_t<kIndex, RequestBody>>) {
    return kIndex;
  } else {
    return RequestIndex<T, kIndex + 1>();
  }
}

}  // namespace dcfs

#endif  // DCFS_TESTONLY_FUSE_WIRE_CASES_H_
