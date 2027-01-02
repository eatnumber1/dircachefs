// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
#ifndef TOOLS_PARSER_PROOF_STAMP_LISTING_GHOST_H_
#define TOOLS_PARSER_PROOF_STAMP_LISTING_GHOST_H_

// What the stubs under the proof of a listing's stamp (stamp_listing_stubs.cc,
// harness_stamp_listing.cc) are given, and what they note.

#include <cstdint>

#include "absl/base/nullability.h"
#include "dcfs/context.h"
#include "dcfs/open_files.h"
#include "dcfs/reply_attr.h"

namespace dcfs {

struct StampListingGhost {
  // The listing's own.
  const Request *absl_nullable request = nullptr;
  InodeId dir = 0;
  uint64_t handle = 0;
  // The open directory of `handle`, if there is one.
  OpenDirectory *absl_nullable open = nullptr;
  // What StampAtime answers, how often it ran, and the last SourceReads.
  bool source_reads_it = false;
  int stamps = 0;
  int reads = 0;
};
extern StampListingGhost g_stamp;

}  // namespace dcfs

#endif  // TOOLS_PARSER_PROOF_STAMP_LISTING_GHOST_H_
