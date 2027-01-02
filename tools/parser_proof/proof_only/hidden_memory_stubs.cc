// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
// The notes in the database (dcfs/hidden_name_notes.h) for
// harness_hidden_memory.cc: a note is made or refused.
#include <cerrno>
#include <span>
#include <string_view>

#include "absl/status/status.h"
#include "bedrock/sqlite.h"
#include "bedrock/status.h"
#include "dcfs/hidden_name_notes.h"
#include "tools/parser_proof/hidden_memory_ghost.h"

namespace dcfs {

HiddenMemoryGhost g_hidden_memory;

namespace {

absl::Status Noted() {
  if (g_hidden_memory.refuses) return ErrnoToStatus(EIO, "note");
  return absl::OkStatus();
}

}  // namespace

// NOLINTBEGIN(readability-convert-member-functions-to-static): the class says
// what they are.
absl::Status HiddenNameNotes::NoteLate(sqlite3::Connection & /*db*/,
                                       std::span<const LateObject> /*objects*/,
                                       std::string_view /*boot_id*/) {
  return Noted();
}
absl::Status HiddenNameNotes::Take(const TakenName & /*taken*/) {
  return Noted();
}
absl::Status HiddenNameNotes::GiveBack() { return Noted(); }
// NOLINTEND(readability-convert-member-functions-to-static)

}  // namespace dcfs
