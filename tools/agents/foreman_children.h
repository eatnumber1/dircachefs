// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
#ifndef DCFS_TOOLS_AGENTS_FOREMAN_CHILDREN_H_
#define DCFS_TOOLS_AGENTS_FOREMAN_CHILDREN_H_

// The child table of a run, children.json: each child the run owner records
// (formal/foreman.tla Reserve and Spawn) with a handle that a recycled pid
// does not match.

#include <sys/types.h>

#include <string>
#include <string_view>

#include "absl/status/status.h"
#include "absl/status/statusor.h"
#include "tools/agents/foreman.pb.h"

namespace dcfs::foreman {

// Field 22 of /proc/PID/stat, proc_pid_stat(5): "The time the process started
// after system boot", in clock ticks. NotFound for a pid that is not there.
absl::StatusOr<std::string> ProcessStartTicks(pid_t pid);

// Replaces the file at `path` with the table, as protobuf JSON, durably: it is
// written to a file beside it, fsynced and renamed, so a reader sees the old
// table or the new one.
absl::Status WriteChildTable(std::string_view path, const ChildTable &table);

}  // namespace dcfs::foreman

#endif  // DCFS_TOOLS_AGENTS_FOREMAN_CHILDREN_H_
