// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
// The undo of a create's open, where nobody else has the file open, as
// harness_give_back.cc proves it: what it needs is checked. What it leaves is
// checked there; here the tables stay as they are.
#include <string_view>

#include "dcfs/change_clock.h"
#include "dcfs/context.h"
#include "dcfs/dir_cache_fs.h"
#include "dcfs/metadata_cache.h"
#include "tools/parser_proof/failed_create_state.h"
#include "tools/parser_proof/io_ghost.h"
#include "tools/parser_proof/make_ghost.h"
#include "tools/parser_proof/open_file_state.h"
#include "tools/parser_proof/open_ghost.h"

namespace dcfs {

void DirCacheFS::GiveBackFailedOpen(Request &, const AnswerMark &, InodeId id,
                                    bool writable, HoldRow row) {
  Check(id == kId && !g_make.given_back, "given-back-twice");
  Check(row == HoldRow::kMaybeWritten, "hold-row-of-nothing");
  Check(BackingFiles(*this).find(kId)->second->held_before == g_make.held_on,
        "others-hold-ended");
  Check(writable == !g_make.only_reads, "undone-as-another");
  EachClauseOfAFailedCreate(
      *this, writable, g_make.reads_move_nothing,
      [](bool holds, std::string_view name) { Check(holds, name.data()); });
  g_make.given_back = true;
  g_make.was_written = Written(*this).Contains(kId);
  g_make.begins = g_open.begins;
}

}  // namespace dcfs
