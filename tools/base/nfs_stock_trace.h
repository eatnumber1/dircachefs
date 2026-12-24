// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
#ifndef TOOLS_BASE_NFS_STOCK_TRACE_H_
#define TOOLS_BASE_NFS_STOCK_TRACE_H_

#include <stddef.h>

#ifdef __cplusplus
#include <string>
#include <string_view>

#include "absl/base/nullability.h"
#include "absl/status/statusor.h"

namespace dcfs {

// What a frozen trace shows, one line, or an error when the capture is empty
// or lacks the client's getattr events: a capture that recorded nothing must
// not pass as evidence.
absl::StatusOr<std::string> SummarizeStockNfsTrace(std::string_view trace);

// The command of testutil's nfs-trace (arm, freeze, dump, verify or disarm)
// as an exit status; failures print their status to stderr.
int RunNfsStockTrace(std::string_view command);

}  // namespace dcfs

extern "C" {
int NfsStockTrace(const void *absl_nonnull command, size_t command_size);
}
#else
int NfsStockTrace(const void *command, size_t command_size);
#endif

#endif  // TOOLS_BASE_NFS_STOCK_TRACE_H_
