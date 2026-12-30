// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
// What suspect_stubs.cc keeps for the proofs that have the hidden files of a
// SOURCE on NFS only for the one question whether an object is suspect: the
// server may still change it unseen (HiddenFiles::IsSuspect).
#ifndef TOOLS_PARSER_PROOF_SUSPECT_GHOST_H_
#define TOOLS_PARSER_PROOF_SUSPECT_GHOST_H_

#include <cstdint>
#include <utility>

#include "dcfs/context.h"
#include "dcfs/hidden_name_notes.h"
#include "dcfs/silly_renames.h"
#include "tools/parser_proof/cleared.h"
#include "tools/parser_proof/xattr_context.h"

namespace dcfs {

struct SuspectGhost {
  // The nodeid of the one object that is asked of, and whether it is suspect.
  int64_t id = 0;
  bool is = false;
};
// The stubs' own state is named proof_, which the module keeps (crux.bzl).
extern SuspectGhost g_suspect __asm__("proof_suspect_ghost");

// Hidden files whose members nothing reads but the stubs. Nothing destroys what
// they are made of.
class HiddenFilesOfNothing {
 public:
  void GiveTo(Context &ctx) {
    ctx.hidden_files.emplace(*Cleared(notes_.value), "",
                             std::move(*Cleared(silly_renames_.value)));
  }

 private:
  Storage<HiddenNameNotes> notes_;
  Storage<SillyRenames> silly_renames_;
};

}  // namespace dcfs

#endif  // TOOLS_PARSER_PROOF_SUSPECT_GHOST_H_
