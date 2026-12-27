// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
#include "test/qemu/guest/reclaim.h"

#include <string>
#include <string_view>
#include <vector>

#include "absl/status/status.h"
#include "absl/status/status_macros.h"
#include "absl/strings/str_split.h"
#include "absl/strings/strip.h"
#include "bedrock/status.h"
#include "bedrock/subprocess.h"

namespace dcfs {

absl::Status NothingReclaimed() {
  for (std::string_view variable : CallersEnvironment()) {
    if (!absl::ConsumePrefix(&variable, "RECLAIM_BASE=")) continue;
    // The pages scanned, then the slabs, which drop_caches counts too.
    std::vector<std::string> counts = absl::StrSplit(variable, ' ');
    std::vector<std::string> argv = {"testutil", "reclaim-check",
                                     counts.front()};
    ASSIGN_OR_RETURN(ProgramRun run,
                     RunProgram("/test/data/testutil", argv, Capture::kOutput));
    if (run.wait_status == 0) return absl::OkStatus();
    return FailedPreconditionErrorBuilder() << run.output;
  }
  return InternalErrorBuilder() << "guest/init exported no RECLAIM_BASE";
}

}  // namespace dcfs
