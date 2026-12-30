// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
// The call of a member function of SyncPoint through absl::bind_front and
// absl::FunctionRef (dcfs/sync_point.cc:Look), for crux, which cannot ask a
// function's address whether it is odd: what a call through a pointer to a
// member asks first, for a virtual one's sake. The same call here, without the
// question: none of these is virtual.
#include <cstddef>

#include "absl/base/nullability.h"
#include "tools/parser_proof/io_ghost.h"

namespace dcfs {

// NOLINTBEGIN(misc-use-internal-linkage): the linker resolves these names.

// What bind_front keeps, as it lies in memory: the pointer to a member (a
// function's address, and what is added to the object's: Itanium C++ ABI, 2.3),
// then the object, the Context and the Request. The answer's room is passed
// before them.
using Member = void(void *absl_nonnull answer, void *absl_nonnull point,
                    void *absl_nonnull ctx, void *absl_nonnull request,
                    const void *absl_nonnull row);
struct BoundMember {
  void *absl_nonnull function;
  ptrdiff_t adjustment;
  void *absl_nonnull point;
  void *absl_nonnull ctx;
  void *absl_nonnull request;
};

void CallMember(void *absl_nonnull answer, const BoundMember &bound, const void *absl_nonnull row) __asm__(
    "_ZN4absl12lts_2026081719functional_internal12InvokeObjectIRNSt3__114__"
    "bind_front_tIMN4dcfs9SyncPointEFNS0_8StatusOrINS6_6LookedEEERNS5_"
    "7ContextERNS5_7RequestERKNS5_8DirtyRowEEJPS6_NS3_17reference_"
    "wrapperISA_EENSK_ISC_EEEEES9_JSG_EEET0_NS1_7VoidPtrEDpNS1_8ForwardTI"
    "T1_E4typeE");
void CallMember(void *absl_nonnull answer, const BoundMember &bound,
                const void *absl_nonnull row) {
  Check(bound.adjustment == 0, "a-base-classs-member");
  reinterpret_cast<Member *>(bound.function)(answer, bound.point, bound.ctx,
                                             bound.request, row);
}
// NOLINTEND(misc-use-internal-linkage)

}  // namespace dcfs
