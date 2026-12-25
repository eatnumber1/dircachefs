// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
// crux-llvm harness for the header of an answer to a request: for every int
// that is said to be an errno, the answer that FuseRequest::ReplyErrno sends
// (ReplyError::IfError, then EncodeErrorReply, or EncodeReplyHeader for no
// error) is one that no kernel's fuse_dev_do_write refuses, and says that
// errno, or ERANGE where a kernel would refuse it; and so is the header of a
// success with a body of any size that `len` can hold. Which are refused, the
// kernel's own conditions say (reply_rules.h, from the table), and nothing of
// dcfs's. It is the header alone: whether the body has the size the request
// asked for, fuse_copy_out_args judges next, and no proof here does. What is
// assumed and what is trusted, main() says.
#include <linux/fuse.h>

#include <algorithm>
#include <cerrno>
#include <cstddef>
#include <cstdint>
#include <limits>
#include <optional>

#include "dcfs/fuse_wire.h"
#include "dcfs/span_of.h"
#include "tools/parser_proof/crucible.h"
#include "tools/parser_proof/harness_common.h"
#include "tools/parser_proof/reply_rules.h"

namespace dcfs {
namespace {

// FUSE_INT_REQ_BIT (fs/fuse/dev.c, Linux v7.3-rc7).
constexpr uint64_t kInterruptBit = 1;

// An answer with an error is a header and no more, by the type of what makes
// it: the kernel asks that where `oh.error` is set (`nbytes != sizeof(oh)`, the
// table's rule error-is-the-header-alone).
static_assert(sizeof(EncodeErrorReply(0, ReplyError::Of<EIO>())) ==
              sizeof(fuse_out_header));

// No kernel refuses the answer of `nbytes` bytes that starts with `header`.
void CheckTaken(const fuse_out_header &header, size_t nbytes) {
  for (bool refused : WriteRefusals(header, nbytes)) Check(!refused, "refused");
}

// Whether every kernel takes an answer that says `errnum`, as an error. The
// least int is none it can be sent: what is sent is its negative.
bool KernelsTake(int errnum, uint64_t unique) {
  if (errnum == std::numeric_limits<int>::min()) return false;
  fuse_out_header header = {
      .len = sizeof(header), .error = -errnum, .unique = unique};
  return std::ranges::none_of(WriteRefusals(header, sizeof(header)),
                              [](bool refused) { return refused; });
}

// `errnum`'s answer: the errno itself where the kernels take it, ERANGE where
// one doesn't, and for 0 a success.
void CheckErrno(int errnum, uint64_t unique) {
  std::optional<ReplyError> error = ReplyError::IfError(errnum);
  Check(error.has_value() == (errnum != 0), "is-an-error");
  if (!error.has_value()) return;
#ifdef VACUITY_REFUSE
  Check(false, "vacuity-refuse");
#endif
  auto reply = EncodeErrorReply(unique, *error);
  auto header = Load<fuse_out_header>(reply);
  int want = KernelsTake(errnum, unique) ? errnum : ERANGE;
  Check(header.error == -want, "error");
  Check(header.unique == unique, "error-unique");
  Check(header.len == reply.size(), "error-len");
  CheckTaken(header, reply.size());
}

void CheckSuccess(uint32_t body, uint64_t unique) {
  auto reply = EncodeReplyHeader(unique, body);
  auto header = Load<fuse_out_header>(reply);
  Check(header.error == 0, "success-error");
  Check(header.unique == unique, "success-unique");
  Check(header.len == reply.size() + body, "success-len");
  CheckTaken(header, reply.size() + body);
#ifdef VACUITY_ACCEPT
  Check(false, "vacuity-accept");
#endif
}

}  // namespace
}  // namespace dcfs

int main() {
  auto unique = static_cast<uint64_t>(dcfs::CrucibleInt64("unique"));
  // Assumed: the unique is a request's. 0 makes a notification of the answer,
  // and the lowest bit an INTERRUPT's.
  //
  // Trusted, not proved: that dcfs answers with the unique of the request it
  // read, and no INTERRUPT; and that each of its two senders, FuseRequest
  // (SendBody, SendError) and SessionLoop (INIT, DESTROY, a refused request),
  // writes the header and the body whose size it encoded, and nothing more.
  dcfs::Assume(unique != 0 && (unique & dcfs::kInterruptBit) == 0);
  // SendBody cuts the size to 32 bits before this. No body comes near: it is no
  // longer than its request asked for, which is at most max_pages pages (1 MiB,
  // ChooseInit) or XATTR_SIZE_MAX.
  auto body = static_cast<uint32_t>(dcfs::CrucibleInt64("body"));
  dcfs::Assume(body <=
               std::numeric_limits<uint32_t>::max() - sizeof(fuse_out_header));
  dcfs::CheckErrno(static_cast<int>(dcfs::CrucibleInt64("errnum")), unique);
  dcfs::CheckSuccess(body, unique);
  return 0;
}
