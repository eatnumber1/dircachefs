// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
// The three parts of a read of attributes (dcfs/backing.h: BeginReadAttrs), for
// the proofs of the requests that wait for the second: together they are what
// StatNode or, by a descriptor that is held, ReadAttrsFromFd is, so they answer
// as the stub of that which each proof has.
#include <linux/stat.h>

#include "absl/status/statusor.h"
#include "absl/types/optional_ref.h"
#include "bedrock/fd.h"
#include "dcfs/backing.h"
#include "dcfs/context.h"
#include "dcfs/metadata_cache.h"
#include "ringwork/co.h"
#include "tools/parser_proof/io_ghost.h"
#include "tools/parser_proof/read_attrs_ghost.h"

namespace dcfs {

int g_attrs_read_parts = 0;

absl::StatusOr<AttrsQuestion> BeginReadAttrs(
    Context &, Request &, InodeId id,
    absl::optional_ref<const FileDescriptor> held) {
  Check(g_attrs_read_parts == 0, "read-attributes-parts");
  g_attrs_read_parts = 1;
  return AttrsQuestion{
      .id = id, .snapshot = {}, .held = held.as_pointer(), .row = {}};
}

co::Co<absl::StatusOr<ReachedObject>> AskAttrs(Context &,
                                               const AttrsQuestion &) {
  Check(g_attrs_read_parts == 1, "read-attributes-parts");
  g_attrs_read_parts = 2;
  co_return ReachedObject();
}

// NOLINTBEGIN(performance-unnecessary-value-param): dcfs's own moves from it.
absl::StatusOr<struct statx> EndReadAttrs(
    Context &ctx, Request &request, AttrsQuestion question,
    absl::StatusOr<ReachedObject> answer) {
  Check(g_attrs_read_parts == 2 && answer.ok(), "read-attributes-parts");
  g_attrs_read_parts = 0;
  return question.held != nullptr
             ? ReadAttrsFromFd(ctx, request, question.id, *question.held)
             : StatNode(ctx, request, question.id);
}
// NOLINTEND(performance-unnecessary-value-param)

// It tells the protocol events alone, which these proofs have none of.
void NoteHeldAttrsRead(Context &, InodeId, const struct statx &) {}

}  // namespace dcfs
