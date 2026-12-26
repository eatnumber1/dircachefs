// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
#include "dcfs/subvolume.h"

#include <cerrno>
#include <climits>
#include <cstddef>
#include <cstdint>

#include "absl/status/statusor.h"
#include "absl/strings/str_cat.h"
#include "bedrock/status.h"

namespace dcfs {

uint32_t SubvolumeGeneration(const SubvolumeUuid &uuid) {
  uint32_t fold = 0;
  for (size_t i = 0; i < uuid.size(); ++i) {
    fold ^= static_cast<uint32_t>(uuid[i]) << (CHAR_BIT * (i % sizeof(fold)));
  }
  return fold == 0 ? kZeroUuidGeneration : fold;
}

absl::StatusOr<SubvolumeIdentity> DeriveSubvolumeIdentity(
    const SubvolumeInfo &info) {
  if (info.tree_id >= kPlaceholderNodeidBase - kSubvolumeNodeidBase) {
    return ProducedErrnoToStatus(
        ENOTSUP, absl::StrCat("Subvolume tree id ", info.tree_id,
                              " is at or above 2^62, past the range of "
                              "subvolume nodeids"));
  }
  return SubvolumeIdentity{.nodeid = kSubvolumeNodeidBase + info.tree_id,
                           .generation = SubvolumeGeneration(info.uuid)};
}

}  // namespace dcfs
