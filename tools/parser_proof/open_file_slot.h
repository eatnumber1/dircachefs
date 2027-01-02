// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
// An open file's slot in dcfs's table (OpenFiles::files_), as it lies in
// memory, for the stubs of the table's find: nothing makes or destroys it, and
// its descriptor is a number.
#ifndef TOOLS_PARSER_PROOF_OPEN_FILE_SLOT_H_
#define TOOLS_PARSER_PROOF_OPEN_FILE_SLOT_H_

#include <array>

#include "absl/base/nullability.h"
#include "dcfs/held.h"
#include "dcfs/metadata_cache.h"
#include "dcfs/open_files.h"

namespace dcfs {

// A HeldBox<BackingFile>: the file, which begins with its FileDescriptor (the
// rest zero: no registration, no writer), then how many have it, the table.
struct alignas(HeldBox<BackingFile>) RawOpenFile {
  int fd = -1;
  std::array<char, sizeof(BackingFile) - sizeof(int)> rest = {};
  int holders = 1;
};
static_assert(sizeof(RawOpenFile) == sizeof(HeldBox<BackingFile>));

struct OpenFileSlot {
  InodeId id;
  RawOpenFile *absl_nonnull file;
};

// A removed object's slot in dcfs's table (RemovedFiles::table_): its
// descriptor is that of a file that nobody has open. (harness_setattr.cc checks
// its size: what includes the table here would define the find that the stubs
// define.)
struct RemovedSlot {
  InodeId id = 0;
  CachedAttr row;
  RawOpenFile *absl_nullable fd = nullptr;
  bool named = false;
};

}  // namespace dcfs

#endif  // TOOLS_PARSER_PROOF_OPEN_FILE_SLOT_H_
