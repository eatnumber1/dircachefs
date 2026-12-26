// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
// A fault for the guests' trace validation of nodeids (formal/lifetime.tla,
// test/qemu/BUILD.bazel's TRACE_DAEMON_FAULTS): each FORGET, single or in a
// batch, takes one lookup more off the nodeid than the kernel forgot, as if
// DirCacheFS::Forget miscounted. Linked, with -Wl,--wrap of
// DirCacheFS::Forget and DirCacheFS::ForgetMulti (their mangled names, see
// dcfs/BUILD.bazel), only into //dcfs:main_static_traced_fault_forget_one_more,
// whose nodeid traces lifetime.tla must reject at the FORGET: the kernel
// held fewer lookups than the line forgets.

#include <cstdint>
#include <span>
#include <vector>

#include "dcfs/metadata_cache.h"
#include "fusewire/fuse_wire.h"

namespace dcfs {

class DirCacheFS;
class FuseRequest;

// The wrapped member functions, `this` first (the Itanium C++ ABI's order).
void RealForget(
    DirCacheFS *fs, FuseRequest &req, InodeId id,
    uint64_t
        nlookup) asm("__real__ZN4dcfs10DirCacheFS6ForgetERNS_11FuseRequestElm");
void RealForgetMulti(DirCacheFS *fs, FuseRequest &req, std::span<const ForgetOne> forgets) asm(
    "__real__ZN4dcfs10DirCacheFS11ForgetMultiERNS_11FuseRequestENSt3__14span"
    "IKNS_9ForgetOneELm18446744073709551615EEE");

// NOLINTBEGIN(misc-use-internal-linkage): the linker resolves these names,
// so they must be external
void WrapForget(
    DirCacheFS *fs, FuseRequest &req, InodeId id,
    uint64_t
        nlookup) asm("__wrap__ZN4dcfs10DirCacheFS6ForgetERNS_11FuseRequestElm");
void WrapForgetMulti(DirCacheFS *fs, FuseRequest &req, std::span<const ForgetOne> forgets) asm(
    "__wrap__ZN4dcfs10DirCacheFS11ForgetMultiERNS_11FuseRequestENSt3__14span"
    "IKNS_9ForgetOneELm18446744073709551615EEE");
// NOLINTEND(misc-use-internal-linkage)

void WrapForget(DirCacheFS *fs, FuseRequest &req, InodeId id,
                uint64_t nlookup) {
  RealForget(fs, req, id, nlookup + 1);
}

void WrapForgetMulti(DirCacheFS *fs, FuseRequest &req,
                     std::span<const ForgetOne> forgets) {
  std::vector<ForgetOne> more(forgets.begin(), forgets.end());
  for (ForgetOne &one : more) ++one.nlookup;
  RealForgetMulti(fs, req, more);
}

}  // namespace dcfs
