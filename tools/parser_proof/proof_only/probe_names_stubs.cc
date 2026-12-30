// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
// What a start on NFS does beside the rest (dcfs/hidden_files.h,
// dcfs/backing.h) for harness_probe.cc: its run is noted, and the names that
// earlier runs left are found, as harness_earlier_names.cc proves.
#include <string_view>

#include "absl/status/status.h"
#include "dcfs/backing.h"
#include "dcfs/context.h"
#include "dcfs/hidden_files.h"
#include "tools/parser_proof/io_ghost.h"
#include "tools/parser_proof/proof_only/probe_ghost.h"

namespace dcfs {

// (The class is dcfs's own, which has it as a member.)
// NOLINTNEXTLINE(readability-convert-member-functions-to-static)
absl::Status HiddenFiles::BeginRun() {
  // After it, a run that dies before this one is noted would leave the notes of
  // another boot to pass for this one's.
  Check(!g_probe.started, "noted-after-the-start");
  g_probe.run_noted = true;
  return Either("begin-run") ? AnyDatabaseError() : absl::OkStatus();
}

absl::Status FindNamesOfEarlierRuns(Context &, Request &, HiddenFiles &,
                                    std::string_view boot_id) {
  Check(g_probe.has_root, "names-before-the-root");
  Check(boot_id == "b", "another-boot");
  for (const ProbeAsked &asked : g_probe.asked) {
    Check(asked.row_reads == 0 && !asked.found && !asked.side && !asked.attrs &&
              !asked.xattrs && !asked.listing && !asked.name,
          "read-before-the-names");
  }
  Check(!g_probe.names_unread, "read-before-the-names");
  g_probe.names_found = !Either("find-names");
  return g_probe.names_found ? absl::OkStatus() : AnyErrno();
}

}  // namespace dcfs
