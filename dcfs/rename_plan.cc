// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
#include "dcfs/rename_plan.h"

#include <linux/fs.h>

#include <cstdint>
#include <optional>

namespace dcfs {

bool RenameTakesFlags(uint32_t flags) {
  constexpr uint32_t kKnown =
      RENAME_NOREPLACE | RENAME_EXCHANGE | RENAME_WHITEOUT;
  if ((flags & ~kKnown) != 0) return false;
  return (flags & RENAME_EXCHANGE) == 0 || flags == RENAME_EXCHANGE;
}

std::optional<RenamePlan> PlanRename(const RenameNames &names, uint32_t flags) {
  bool exchange = (flags & RENAME_EXCHANGE) != 0;
  if (exchange && !names.dst.has_value()) return std::nullopt;

  RenamePlan plan;
  plan.does_nothing = names.dst == names.src;
  if (!plan.does_nothing) plan.displaced = names.dst;
  plan.replaced = plan.displaced.has_value() && !exchange;
  if (exchange || plan.does_nothing) {
    plan.old_name = RenamePlan::OldName::kDestination;
  } else if ((flags & RENAME_WHITEOUT) != 0) {
    plan.old_name = RenamePlan::OldName::kUnknown;
  }

  bool two_directories = names.newparent != names.parent;
  plan.read_again.Add(names.parent);
  if (two_directories) plan.read_again.Add(names.newparent);
  plan.read_again.Add(names.src);
  if (plan.displaced.has_value() && !plan.replaced) {
    plan.read_again.Add(*plan.displaced);
  }
  plan.changed.Add(names.parent);
  plan.changed.Add(names.src);
  if (two_directories) plan.changed.Add(names.newparent);
  if (plan.displaced.has_value()) plan.changed.Add(*plan.displaced);
  return plan;
}

}  // namespace dcfs
