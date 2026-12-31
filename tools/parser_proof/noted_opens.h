// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
// What dcfs has in memory of the opens of a file (DirCacheFS::holds_ and
// written_), for the proofs of the requests that read it, which set it.
#ifndef TOOLS_PARSER_PROOF_NOTED_OPENS_H_
#define TOOLS_PARSER_PROOF_NOTED_OPENS_H_

#include <type_traits>
#include <utility>

#include "dcfs/change_clock.h"
#include "dcfs/dir_cache_fs.h"
#include "dcfs/file_holds.h"
#include "dcfs/metadata_cache.h"
#include "dcfs/open_files.h"
#include "dcfs/written_files.h"

namespace dcfs {

// DirCacheFS's private members: an explicit instantiation may name them
// ([temp.spec.general]).
template <typename Tag, auto kMember>
struct Expose {
  friend constexpr auto MemberOf(Tag) { return kMember; }
};
struct HoldsTag {};
constexpr auto MemberOf(HoldsTag);
template struct Expose<HoldsTag, &DirCacheFS::holds_>;
struct OpenForWriteTag {};
constexpr auto MemberOf(OpenForWriteTag);
template struct Expose<OpenForWriteTag, &FileHolds::writing_>;
struct OpenFilesHeldTag {};
constexpr auto MemberOf(OpenFilesHeldTag);
template struct Expose<OpenFilesHeldTag, &FileHolds::held_>;
struct WrittenTag {};
constexpr auto MemberOf(WrittenTag);
template struct Expose<WrittenTag, &DirCacheFS::written_>;

struct BackingFilesTag {};
constexpr auto MemberOf(BackingFilesTag);
template struct Expose<BackingFilesTag, &OpenFiles::files_>;

// An open file's record in OpenFiles, with its key.
using OpenRecord =
    std::remove_reference_t<decltype(std::declval<OpenFiles &>().*
                                     MemberOf(BackingFilesTag()))>::value_type;

inline void NoteOpen(DirCacheFS &fs, InodeId id) {
  ((fs.*MemberOf(HoldsTag())).*MemberOf(OpenFilesHeldTag())).insert(id);
}
inline void NoteOpenForWriting(DirCacheFS &fs, InodeId id) {
  ((fs.*MemberOf(HoldsTag())).*MemberOf(OpenForWriteTag())).insert(id);
}
inline void NoteWritten(DirCacheFS &fs, InodeId id) {
  ChangeClock answers;
  (fs.*MemberOf(WrittenTag())).Add(AnswerMark(answers, id), id);
}

// Whether what the file read as is noted, for its last FORGET to compare with.
inline bool IsNotedAsReleased(DirCacheFS &fs, InodeId id) {
  return (fs.*MemberOf(WrittenTag())).ReleasedOf(id).has_value();
}

}  // namespace dcfs

#endif  // TOOLS_PARSER_PROOF_NOTED_OPENS_H_
