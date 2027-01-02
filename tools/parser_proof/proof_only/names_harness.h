// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
// What the harnesses of the requests that change names share
// (harness_rename.cc, harness_link.cc, harness_make.cc and
// harness_tmpfile_row.cc): dcfs with the stubs under it (names_stubs.cc), and
// what is to be true after any such request.
#ifndef TOOLS_PARSER_PROOF_PROOF_ONLY_NAMES_HARNESS_H_
#define TOOLS_PARSER_PROOF_PROOF_ONLY_NAMES_HARNESS_H_

#include <asm-generic/errno.h>
#include <fcntl.h>

#include <cerrno>
#include <cstddef>
#include <type_traits>

#include "absl/random/random.h"
#include "absl/status/status.h"
#include "absl/time/time.h"
#include "bedrock/sqlite.h"
#include "bedrock/status.h"
#include "dcfs/context.h"
#include "dcfs/dir_cache_fs.h"
#include "dcfs/fuse_request.h"
#include "dcfs/metadata_cache.h"
#include "fusewire/fuse_wire.h"
#include "tools/parser_proof/cache_invariant.h"
#include "tools/parser_proof/cleared.h"
#include "tools/parser_proof/io_ghost.h"
#include "tools/parser_proof/names_ghost.h"

#ifdef NFS
#include <cstdint>
#include <limits>
#include <utility>

#include "dcfs/hidden_name_notes.h"
#include "dcfs/silly_renames.h"
#include "tools/parser_proof/nfs_names_ghost.h"
#endif

namespace dcfs {

#ifdef NFS
inline constexpr bool kIsNfs = true;
#else
inline constexpr bool kIsNfs = false;
#endif

template <typename T>
union Storage {
  Storage() : none() {}
  Storage(const Storage &) = delete;
  Storage &operator=(const Storage &) = delete;
  Storage(Storage &&) = delete;
  Storage &operator=(Storage &&) = delete;
  ~Storage() {}
  char none;
  T value;
};

// How many links an object has, and as many or more by its row, but for a
// directory's, which may count any (cache_invariant.h).
inline void AnyLinks(size_t at) {
  g_names.objects[at].links = Any32("links");
  Assume(g_names.objects[at].links > 0);
#ifdef NFS
  // Fewer than a statx can say: a name of the client's may be counted too.
  Assume(g_names.objects[at].links < std::numeric_limits<uint32_t>::max());
#endif
  g_names.db.rows[at].links = Any32("cached-links");
  Assume(Any(g_names.objects[at].is_dir,
             g_names.db.rows[at].links >= g_names.objects[at].links));
}

// What dcfs has in memory of the object that a request takes a name from. A
// directory's open is not kept, and dcfs asks only after such an object's.
inline void AnyUse(Object &object) {
  object.open = !object.is_dir && Either("open-in-dcfs");
  object.unseen = object.unseen || object.open;
  object.counted = Either("held-by-the-kernel");
  g_names.renames_held = Either("renames-held-files");
  object.hold_fails = Either("hold-refused");
}

// Whether the NFS client may have made a name of its own of the object, or in
// it. Before AnyKnowledge.
inline void MayBeSuspect(size_t at) {
  Object &object = g_names.objects[at];
  object.suspect = kIsNfs && Either("suspect");
  // An earlier request may have ended after it noted that.
  object.known_though_late =
      object.suspect && !object.unseen && Either("known-though-late");
  object.unseen =
      object.unseen || (object.suspect && !object.known_though_late);
}
// ... so that nothing of it is recorded, which no mutation owns then. After
// AnyKnowledge.
inline void MayBeLate([[maybe_unused]] size_t at) {
#ifdef NFS
  Object &object = g_names.objects[at];
  bool late = object.known_though_late || (object.suspect && Either("late"));
  g_nfs_names.late[at] = late;
  object.owned = object.owned && !late;
#endif
}

// Whether another change overlaps the object's, whether one of its times is no
// time, and whether the database knows its attributes.
inline void AnyKnowledge(size_t at) {
  Object &object = g_names.objects[at];
  object.owned = Either("owned");
  object.no_times = Either("no-times");
  object.unrecorded =
      object.unseen && !object.written && Either("unrecorded-open");
  g_names.db.rows[at].known = (!object.unseen || object.unrecorded) &&
                              (!object.suspect || object.known_though_late) &&
                              Either("known");
}

// Whether the row of a directory is gone before the request.
inline void MayBeForgotten(size_t at) {
  if (!Either("directory-forgotten")) return;
  g_names.db.rows[at].present = false;
  g_names.objects[at].forgotten = true;
}

// What the database says of a name: what it holds, or nothing.
inline void MayKnowTheName(size_t name) {
  if (!Either("cached-name") ||
      !g_names.db.rows[g_names.directory[name]].present) {
    return;
  }
  InodeId holds = g_names.holds[name];
  g_names.db.dentries[name] = {.kind = holds == 0
                                           ? LookupResult::Kind::kNegative
                                           : LookupResult::Kind::kFound,
                               .id = holds};
}

#ifdef NFS
// Whether the object may be one of the two that a name which dcfs took is of,
// as the rename that took it left them.
inline bool MayHoldTaken(size_t at) {
  const Object &object = g_names.objects[at];
  return All(object.suspect, !object.known_though_late,
             g_names.db.dirty_rows[at].dirty,
             g_names.on_disk.dirty_rows[at].dirty);
}

// SOURCE's hidden files, whose own state is the stubs' (nfs_names_stubs.cc).
inline void PutHiddenFiles(Context &ctx) {
  Storage<HiddenNameNotes> notes;
  Storage<SillyRenames> silly_renames;
  ctx.hidden_files.emplace(*Cleared(notes.value), "",
                           std::move(*Cleared(silly_renames.value)));
  for (size_t at : {kOldDirectory, kNewDirectory}) {
    NfsDirectory &directory = g_nfs_names.directories[at];
    directory.waits = !directory.quiet && Either("a-name-waits");
    directory.time_kept = Either("time-kept");
    // (Of a rename it is the object that the new name holds.)
    bool is_there = !g_names.makes_an_object && !g_names.one_object &&
                    !g_names.objects[kDestination].is_dir;
#ifdef WAIT_FOR_THE_OBJECT
    // (A bit for each of the two directories, a run for each set.)
    bool waits_for_it = ((WAIT_FOR_THE_OBJECT >> at) & 1) != 0;
    Assume(Any(!waits_for_it, is_there));
    directory.waits = Any(directory.waits, waits_for_it);
    directory.waits_for_the_object = waits_for_it;
#else
    directory.waits_for_the_object =
        directory.waits && is_there && Either("waits-for-the-object");
#endif
    Assume(Any(!directory.waits_for_the_object,
               g_names.objects[kDestination].links != 0));
    directory.taken =
        !directory.none_taken && MayHoldTaken(at) && Either("a-taken-name");
    directory.taken_from_the_object = directory.taken && is_there &&
                                      MayHoldTaken(kDestination) &&
                                      Either("taken-from-the-object");
  }
}
#endif

// `call` of a DirCacheFS over the stubs, with a request.
template <typename Call>
absl::Status Serve(Call call) {
  Storage<sqlite3::Connection> db;
  Storage<std::remove_reference_t<decltype(Context::mounts)>> mounts;
  Storage<absl::BitGen> numbers;
  Storage<Context> ctx;
  NamesKernel kernel;
  new (Cleared(ctx.value))
      Context{.db = db.value, .mounts = mounts.value, .rng = numbers.value};
  ctx.value.kernel_cache = &kernel;
  ctx.value.filesystem.checks_the_requester = Either("checks-the-requester");
  ctx.value.filesystem.removal_renames_held_files = g_names.renames_held;
#ifdef NFS
  PutHiddenFiles(ctx.value);
#endif
  Storage<DirCacheFS> fs;
  Storage<DirCacheFS::Options> options;
  new (&options.value) DirCacheFS::Options();
  options.value.max_held_fds = 1;
  new (&fs.value) DirCacheFS(ctx.value, options.value, absl::UnixEpoch());
  Storage<FuseRequest> request;
  // Any caller, which dcfs asks for by the request's header; and the directory
  // of the first name, by which a reply with an entry goes.
  new (Cleared(request.value)) FuseRequest(
      NoSink(), DecodedRequest{.header = {.nodeid = kIds[kOldDirectory],
                                          .uid = Any32("uid"),
                                          .gid = Any32("gid"),
                                          .pid = Any32("pid")},
                               .body = {}});
  absl::Status answer = call(fs.value, request.value);
#ifdef NFS
  Check(!ctx.value.hidden_files->Changing(), "change-not-ended");
#endif
  return answer;
}

// What the cache may say after a request in which no statement failed, it says:
// a name whose directory no other change overlapped...
inline void CheckNameIsRecorded(size_t name) {
  using Kind = LookupResult::Kind;
  const NamesDatabase &db = g_names.db;
  InodeId holds = g_names.holds[name];
  size_t directory = g_names.directory[name];
  if (holds == kUnseen || !g_names.objects[directory].owned ||
      !db.rows[directory].present) {
    return;
  }
  if (holds != 0 && !db.rows[PlaceOf(holds)].present) return;
  Kind kind = holds == 0 ? Kind::kNegative : Kind::kFound;
  Check(db.dentries[name].kind == kind, "name-not-recorded");
}
// ... an object that none overlapped and that could be read...
inline void CheckObjectIsRecorded(const Object &object, const Row &row) {
  // (Of a rename that does nothing, too, phase 1 made them unknown.)
  if (!object.dirty || !row.present) return;
  if (object.links != 0) {
    Check((row.known && row.fresh) || !object.owned || object.unread ||
              object.unseen,
          "attributes-not-recorded");
    // Of one that may be written unseen, the links.
    Check(row.links == object.links || !object.owned || object.unread ||
              object.suspect,
          "links-not-recorded");
    return;
  }
  // Not read, a file is known to be gone only by its row's count; and so is one
  // whose link that is left may be a name of the NFS client's.
  bool unsure = Any(object.unread, object.suspect) && !object.is_dir &&
                object.counted_links > 1;
  Check(object.open || unsure, "row-left");
}
// ... and that a link is gone, of a file that could not be read too.
inline void CheckLinkIsCountedOff(const Object &object, const Row &row) {
  if (!object.dirty || object.is_dir || !object.unread || object.no_times ||
      !row.present) {
    return;
  }
  Check(row.links < object.counted_links, "link-not-counted-off");
}

// After any request.
inline void CheckIsOver(const absl::Status &answer) {
  Check(g_names.replied || !answer.ok(), "no-reply");
  Check(!g_names.begun || g_names.asked || g_names.open_refused,
        "forgotten-for-nothing");
  CheckTheNamesAreTrue();
}

// What the caller is told.
inline int ToldErrno(const absl::Status &answer) {
  return g_names.replied ? g_names.errnum : StatusToErrno(answer);
}

// Of a request that gives one name, what the caller is told if the syscall was
// not made or says that it did nothing: that errno. But where the name may be
// there, a program is told ESTALE, on which the kernel asks for it again, of
// any other than one that says what is so. (So is a program whose CREATE finds
// something there and does not ask for a new file: it is to open that. A CREATE
// tells no ELOOP of the backing, as something is there: EEXIST.)
inline void CheckErrorOfMaking(const absl::Status &answer) {
  if (g_names.done) return;
  int error = g_names.error;
  bool is_a_create = g_names.opens_what_it_makes;
  bool to_open = All(is_a_create, (g_names.flags & O_EXCL) == 0);
  bool not_opened = g_names.makes_an_object && g_names.open_refused;
  bool asks_again = All(g_names.asked, g_names.by_a_program, !not_opened,
                        !g_names.found_absent, Any(error != EEXIST, to_open),
                        error != ENOENT);
  bool is_a_loop = All(is_a_create, error == ELOOP, !g_names.no_caller);
  if (is_a_loop) error = EEXIST;
  if (asks_again) error = ESTALE;
#ifdef NFS
  // The server has it: nobody makes the call again.
  if (g_nfs_names.is_there && !g_names.found_absent && error != ESTALE) {
    error = EEXIST;
  }
#endif
  Check(ToldErrno(answer) == error, "another-errno");
}

// After a request that gives one name and answers with an entry. Whether it was
// sent. (An entry whose write failed is as one that was not: the connection has
// ended.)
inline bool CheckAfterMaking(const absl::Status &answer) {
  CheckIsOver(answer);
  bool success = g_names.entry_replied;
  bool gone_again = CarriedErrno(answer) == ENOENT && g_names.holds[0] == 0;
  Check(
      !g_names.done || success || CarriedErrno(answer) == EEXIST || gone_again,
      "answer");
  // One that the syscall denies, though it is there: on EEXIST the kernel
  // forgets that the name is absent, and on ESTALE it asks again. (An ENOENT is
  // taken to be true: no known backing filesystem answers it of a name that it
  // made.)
  bool looks_again = CarriedErrno(answer) == EEXIST ||
                     CarriedErrno(answer) == ESTALE ||
                     CarriedErrno(answer) == ENOENT;
#ifdef NFS
  if (g_names.asked) CheckNameWasPrepared(0);
  // (A new object without a row is noted when it gets one.)
  Check(!g_names.asked || (g_names.makes_an_object && !success) ||
            g_nfs_names.late_noted[kDestination],
        "late-name-not-noted");
  CheckTimeIsTheServers(0);
#endif
  Check(g_names.done || !g_names.objects[kOldDirectory].changed ||
            !g_names.by_a_program || looks_again,
        "denied-though-made");
  Check(!g_names.known_dirty || g_names.db.rows[kDestination].born,
        "taken-as-dirty");
  Check(g_names.entry_sent == g_names.lookup_counted, "lookup-not-counted");
  Check(g_names.objects[kOldDirectory].dropped ||
            !g_names.objects[kOldDirectory].changed,
        "not-dropped");
  // An entry brings the kernel the object's attributes.
  const Object &made = g_names.objects[kDestination];
  Check(made.dropped || success || !made.changed, "made-not-dropped");
  Check(!g_names.done || g_names.makes_an_object ||
            g_names.taken_from[1] != nullptr,
        "still-unnamed");
  if (!success || g_names.failed) return success;
  // Without a read of the object itself nothing is recorded, of its directory
  // neither.
  if (made.unreadable) return success;
  CheckNameIsRecorded(0);
  Check(!g_names.db.rows[kDestination].born || g_names.known_dirty,
        "not-taken-as-dirty");
  for (size_t at : {kOldDirectory, kDestination}) {
    CheckObjectIsRecorded(g_names.objects[at], g_names.db.rows[at]);
  }
  return success;
}

// After any other request, answered with `answer`. Whether it says that all is
// done. `takes_a_name`: from the object at kDestination.
inline bool CheckAfter(const absl::Status &answer, bool takes_a_name) {
  CheckIsOver(answer);
  bool success = g_names.replied && g_names.errnum == 0;
  Check(success == g_names.done, "answer");
  for (size_t at = 0; at < kObjects; ++at) {
    const Object &object = g_names.objects[at];
    Check(!object.changed || object.dropped, "not-dropped");
  }
  const Object &taken = g_names.objects[kDestination];
  bool row_gone = !g_names.db.rows[kDestination].present;
  if (row_gone && taken.counted && !g_names.renames_held &&
      !taken.hold_refused && !taken.forgotten) {
    Check(taken.kept, "not-kept-for-the-kernel");
  }
  if (!success || g_names.failed) return success;
  for (size_t name = 0; name < (g_names.one_name ? 1 : kNames); ++name) {
    CheckNameIsRecorded(name);
  }
  for (size_t at = 0; at < kObjects; ++at) {
    CheckObjectIsRecorded(g_names.objects[at], g_names.db.rows[at]);
  }
  if (takes_a_name) {
    CheckLinkIsCountedOff(taken, g_names.db.rows[kDestination]);
  }
  return success;
}

}  // namespace dcfs

#endif  // TOOLS_PARSER_PROOF_PROOF_ONLY_NAMES_HARNESS_H_
