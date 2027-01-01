// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
#include "dcfs/testonly/list_and_probe.h"

#include <cstdint>
#include <limits>
#include <vector>

#include "absl/status/status.h"
#include "absl/status/status_macros.h"
#include "absl/status/statusor.h"
#include "dcfs/backing.h"
#include "dcfs/context.h"
#include "dcfs/metadata_cache.h"
#include "dcfs/testonly/own_request.h"

namespace dcfs {

absl::Status ListAndProbe(Context &ctx, InodeId dir) {
  OwnRequest request;
  Populated populated = {.waits = true};
  while (populated.waits) {
    ASSIGN_OR_RETURN(populated, PopulateDirectory(ctx, request, dir));
    ASSIGN_OR_RETURN(
        std::vector<UnknownRow> unknown,
        ListUnknownRows(ctx, dir, 0, std::numeric_limits<int64_t>::max()));
    for (const UnknownRow &row : unknown) {
      RETURN_IF_ERROR(LookupOrPopulate(ctx, request, dir, row.name).status());
    }
  }
  return absl::OkStatus();
}

}  // namespace dcfs
