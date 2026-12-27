// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
#ifndef DCFS_HIDDEN_NAMES_H_
#define DCFS_HIDDEN_NAMES_H_
// The names that dcfs gives removed files where the server forgets a file with
// its last name (NFS; BackingFilesystem::removal_renames_held_files), so that
// whoever still has the file keeps it (formal/nfs_removal.tla). Why they are
// needed:
// Pinned: NfsFactsTest.ARemovedFileWithoutANameIsGone (row F3158)

#include <cstdint>
#include <string>
#include <string_view>

#include "dcfs/file_handle.h"
#include "dcfs/sip_hash.h"

namespace dcfs {

// The secret by which a cache knows the names it made. Never logged.
struct HiddenNameKey {
  SipHashKey bytes = {};
};

// What a hidden name is of. The number alone does not tell that dcfs made it:
// a server gives a removed file's number to a new file, which may be a restored
// copy with the old hidden name, but it has another handle. And a copy of the
// tree by hard links (cp -al) has the name, with the same file, in another
// directory.
// Pinned: NfsFactsTest.AReusedNumberHasAnotherHandle
struct HiddenNameFile {
  uint64_t ino = 0;
  // The handle that a later run will read for the name in `directory`. An
  // export with subtree_check puts the directory that a file was found in into
  // its handle: a file that was found in another directory, or moved to this
  // one, has another handle there in the next run, whose IsHiddenName says no.
  // The name then stays, as a file like any other (row F3075).
  FileHandle handle;
  // The handle of the directory that the name is in.
  FileHandle directory;
};

// The hidden name of `file`: its inode number, `random`, and a checksum of all
// that `file` says and of `random`, which only who has `key` can make. `random`
// needs no secrecy, but no two names of one file in one directory may share it.
// A later run has to know the name, so what goes in, and in which order, never
// changes.
std::string MakeHiddenName(const HiddenNameKey &key, const HiddenNameFile &file,
                           uint64_t random);

// Whether `name` begins as every hidden name does: if not, it is none, whatever
// its file is.
bool MayBeHiddenName(std::string_view name);

// Whether MakeHiddenName made `name` of `file`.
bool IsHiddenName(const HiddenNameKey &key, std::string_view name,
                  const HiddenNameFile &file);

}  // namespace dcfs

#endif  // DCFS_HIDDEN_NAMES_H_
