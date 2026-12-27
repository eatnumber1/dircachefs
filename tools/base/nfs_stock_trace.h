// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
#ifndef TOOLS_BASE_NFS_STOCK_TRACE_H_
#define TOOLS_BASE_NFS_STOCK_TRACE_H_

#include <string>
#include <string_view>

#include "absl/status/statusor.h"

namespace dcfs {

// What a frozen trace shows, one line, or an error when the capture is empty
// or lacks the client's getattr events: a capture that recorded nothing must
// not pass as evidence.
absl::StatusOr<std::string> SummarizeStockNfsTrace(std::string_view trace);

// Runs `command` (arm, freeze, dump, verify or disarm) on a tracefs instance of
// the kernel's own nfs and nfs4 events: 0, or 1 when tracing is unavailable or
// the capture is empty, with the status on stderr.
int RunNfsStockTrace(std::string_view command);

}  // namespace dcfs

#endif  // TOOLS_BASE_NFS_STOCK_TRACE_H_
