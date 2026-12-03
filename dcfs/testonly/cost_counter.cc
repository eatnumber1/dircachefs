// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
#include "dcfs/testonly/cost_counter.h"

#include <string>
#include <string_view>

#include "absl/strings/str_cat.h"
#include "absl/types/source_location.h"
#include "dcfs/backing_syscalls.h"
#include "dcfs/context.h"
#include "dcfs/protocol_events.h"
#include "dcfs/testonly/invariant_checker.h"

namespace dcfs::testonly {

void CostCounter::SqliteStep(std::string_view sql) {
  if (!sql.starts_with(InvariantChecker::kSqlMarker)) ++counts_.steps;
}

void CostCounter::SqliteTransaction(bool durable) {
  ++counts_.transactions;
  if (durable) ++counts_.durable_transactions;
}

void CostCounter::BackingCall(Context &ctx, std::string_view what,
                              absl::SourceLocation site) {
  ++counts_.backing_calls;
}

void CostCounter::CacheMadeDurable(Context & /*ctx*/) {
  ++counts_.cache_durable_points;
  Write();
}

void CostCounter::CheckRequestBegin(Context &ctx, const events::Bookkeeping &fs,
                                    const events::Request &request) {
  ++counts_.requests[std::string(OpName(request.op))];
}

void CostCounter::CheckRequestEnd(Context &ctx, const events::Bookkeeping &fs,
                                  const events::Request &request) {
  Write();
}

void CostCounter::CheckRunStarted(Context &ctx) { Write(); }

void CostCounter::Write() const {
  if (!fd_.has_value()) return;
  const std::string text = Text();
  // Best effort: a reader sees the last complete write.
  (void)backing::Pwrite(*fd_, text.data(), text.size(), 0);
}

std::string CostCounter::Text() const {
  std::string text = absl::StrCat(
      "steps ", counts_.steps, "\ntransactions ", counts_.transactions,
      "\ndurable_transactions ", counts_.durable_transactions,
      "\nbacking_calls ", counts_.backing_calls, "\ncache_durable_points ",
      counts_.cache_durable_points, "\n");
  for (const auto &[op, n] : counts_.requests) {
    absl::StrAppend(&text, "request.", op, " ", n, "\n");
  }
  return text;
}

}  // namespace dcfs::testonly
