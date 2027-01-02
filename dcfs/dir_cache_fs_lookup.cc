// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
// LOOKUP and the listings: OPENDIR, READDIR, READDIRPLUS and RELEASEDIR.

#include <asm-generic/errno.h>
#include <fcntl.h>
#include <sys/stat.h>
#include <sys/types.h>
#include <unistd.h>

#include <algorithm>
#include <array>
#include <cerrno>
#include <cstddef>
#include <cstdint>
#include <initializer_list>
#include <iterator>
#include <limits>
#include <optional>
#include <span>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

#include "absl/algorithm/container.h"
#include "absl/base/nullability.h"
#include "absl/base/thread_annotations.h"
#include "absl/cleanup/cleanup.h"
#include "absl/container/flat_hash_map.h"
#include "absl/container/flat_hash_set.h"
#include "absl/functional/function_ref.h"
#include "absl/log/log.h"
#include "absl/status/status.h"
#include "absl/status/status_macros.h"
#include "absl/status/statusor.h"
#include "absl/strings/str_cat.h"
#include "absl/time/time.h"
#include "absl/types/optional_ref.h"
#include "bedrock/escape.h"
#include "bedrock/ret_check.h"
#include "bedrock/status.h"
#include "dcfs/backing.h"
#include "dcfs/backing_filesystem.h"
#include "dcfs/context.h"
#include "dcfs/dir_cache_fs.h"
#include "dcfs/dir_cache_fs_internal.h"
#include "dcfs/disk_wait.h"
#include "dcfs/fuse_request.h"
#include "dcfs/handle_walks.h"
#include "dcfs/hidden_names.h"
#include "dcfs/interruption_point.h"
#include "dcfs/listing_part.h"
#include "dcfs/metadata_cache.h"
#include "dcfs/open_files.h"
#include "dcfs/protocol_events.h"
#include "dcfs/removed_files.h"
#include "dcfs/sorted_keys.h"
#include "fusewire/fuse_wire.h"

namespace dcfs {

absl::StatusOr<EntryReply> DirCacheFS::SubvolumeEntry(Request &request,
                                                      InodeId id) {
  ASSIGN_OR_RETURN(FoundSubvolume found, FindSubvolume(ctx_, request, id));
  EntryReply entry{};
  entry.nodeid = found.identity.nodeid;
  entry.generation = found.identity.generation;
  ASSIGN_OR_RETURN(entry.attr, StatOf(found.attr));
  // Never 0, as a stub's StubEntry is, whatever its times and wherever it is:
  // the kernel's reconnection of the decoded directory asks its attributes
  // (fs/exportfs/expfs.c:get_name, vfs_getattr_nosec, Linux v6.18) before it
  // lists the parent, which records the row StubEntry needs. That listing's
  // entry, or below a mountpoint name the lookup after it, replaces this
  // timeout with 0.
  // Pinned: PlainFuseHandlesTest.AForgottenDirectoryIsReconnectedToTheRoot
  entry.attr_timeout = kKernelCacheTimeout;
  entry.entry_timeout = kKernelCacheTimeout;
  return entry;
}

void DirCacheFS::LookAtSides(Request &state, const ProtocolRequest &request) {
  for (Ino ino : {request.ino, request.newparent}) {
    absl::Status looked = LookAtSide(ctx_, state, static_cast<InodeId>(ino));
    if (looked.ok()) continue;
    // (A rename that must know asks again.)
    LOG_EVERY_N_SEC(WARNING, 60)
        << "whether directory " << ino
        << " is below a name of mountpoints= is not known, so nothing of "
           "it is cached until a look finds it: "
        << looked;
  }
}

absl::StatusOr<ino_t> DirCacheFS::MountpointIno(InodeId id) {
  // (A stub's is derived from its subvolume, as its nodeid.)
  if (IsStub(id)) return static_cast<ino_t>(id);
  ASSIGN_OR_RETURN(CachedAttr row, RequireAttr(id));
  return row.backing_ino;
}

absl::StatusOr<bool> DirCacheFS::RefusesTheWalk(Request &request,
                                                FuseRequest &req, InodeId dir,
                                                std::string_view name) {
  if (req.caller_uid() == 0 || KernelSearchesRightly(request, dir)) {
    return false;
  }
  absl::Status asked = AskAsCaller(request, req, dir, X_OK);
  if (asked.ok()) return false;
  // The server's call was interrupted, or the directory is gone.
  int error = StatusToErrno(asked);
  if (error == EINTR || error == ESTALE) return asked;
  // The backing has none so long, so the kernel was told of none.
  if (name.size() > ctx_.name_max) return asked;
  // The kernel detaches every mount on a name that it holds, or below, at any
  // error of a LOOKUP but these two (docs/design.md, "Who gets in").
  // Pinned: FuseRevalidateFactsTest.AFailedLookupDetachesWhatIsMountedOnTheName
  absl::StatusOr<LookupResult> found =
      LookupOrPopulate(ctx_, request, dir, name);
  bool may_be_held =
      !found.ok() || (found->kind != LookupResult::Kind::kNegative &&
                      lookups_.Counted(found->id).has_value());
  if (!may_be_held) return asked;
  LOG_IF(WARNING, error != EACCES)
      << "could not ask the server about a walk through directory " << dir
      << ", answered with ENOMEM to keep the mounts below: " << asked;
  RETURN_IF_ERROR(req.ReplyErrno(ENOMEM));
  return true;
}

absl::Duration DirCacheFS::NegativeTimeoutIn(Request &request, InodeId dir) {
  return IsNeverRecorded(ctx_, dir) || !KernelSearchesRightly(request, dir)
             ? absl::ZeroDuration()
             : kKernelCacheTimeout;
}

absl::Duration DirCacheFS::EntryTimeoutFor(std::string_view name) const {
  return MayHaveNameOfClient(ctx_, name) ? absl::ZeroDuration()
                                         : kKernelCacheTimeout;
}

absl::StatusOr<EntryReply> DirCacheFS::EntryAtName(Request &request,
                                                   InodeId id) {
  if (IsStub(id) && ctx_.mountpoints.Covers(id)) {
    // To find a subvolume is to read more than its root, which what is mounted
    // on the name does not keep in memory, and an error would unmount that. The
    // kernel asks for the attributes before it uses them.
    ASSIGN_OR_RETURN(CachedAttr row, RequireAttr(id));
    return LastKnownEntry(id, row);
  }
  absl::StatusOr<EntryReply> entry = EntryFor(request, id);
  if (entry.ok()) return entry;
  return EntryOfKnownDirectory(id, entry.status());
}

absl::Status DirCacheFS::RecordObjectOfHandle(Request &request, InodeId id) {
  if (!IsDerivedNodeid(id) || removed_.Contains(id) ||
      !ctx_.filesystem.handle_format.has_value() ||
      !absl::IsNotFound(GetAttr(ctx_, id).status())) {
    return absl::OkStatus();
  }
  return RecordByNumber(ctx_, request, opts_.proc_dir, id);
}

absl::Status DirCacheFS::Lookup(Request &request, FuseRequest &req,
                                InodeId parent, std::string_view name) {
  if (name == "." && IsSubvolumeStub(parent)) {
    ASSIGN_OR_RETURN(EntryReply entry, SubvolumeEntry(request, parent));
    return ReplyEntry(request, req, entry);
  }
  if (name == ".") {
    RETURN_IF_ERROR(RecordObjectOfHandle(request, parent));
    ASSIGN_OR_RETURN(EntryReply entry, EntryFor(request, parent));
    return ReplyEntry(request, req, entry);
  }
  if (IsStub(parent)) {
    if (name != "..") return RefuseStub(req, parent, "lookup");
    // A subvolume's row is gone after a wipe: its ".." is found again from
    // its tree id (the kernel reconnecting a directory decoded from a
    // handle, fs/exportfs/expfs.c:reconnect_path).
    // Pinned: FuseHandlesTest.AForgottenDirectoryIsReconnectedToTheRoot
    if (IsSubvolumeStub(parent) &&
        absl::IsNotFound(GetSubvolume(ctx_, parent).status())) {
      ASSIGN_OR_RETURN(InodeId up, SubvolumeParent(ctx_, request, parent));
      ASSIGN_OR_RETURN(EntryReply entry, EntryFor(request, up));
      return ReplyEntry(request, req, entry);
    }
    RETURN_IF_ERROR(RequireAttr(parent).status());  // ESTALE if gone
    ASSIGN_OR_RETURN(SubvolumeRow stub, GetSubvolume(ctx_, parent));
    ASSIGN_OR_RETURN(EntryReply entry, EntryFor(request, stub.parent));
    return ReplyEntry(request, req, entry);
  }
  if (name == "..") {
    ASSIGN_OR_RETURN(InodeId up, ParentOf(ctx_, request, parent));
    ASSIGN_OR_RETURN(EntryReply entry, EntryFor(request, up));
    return ReplyEntry(request, req, entry);
  }

  ASSIGN_OR_RETURN(bool refused, RefusesTheWalk(request, req, parent, name));
  if (refused) return absl::OkStatus();
  ASSIGN_OR_RETURN(LookupResult result,
                   LookupOrPopulate(ctx_, request, parent, name));
  if (result.kind == LookupResult::Kind::kNegative) {
    return req.ReplyNegativeEntry(
        std::min(NegativeTimeoutIn(request, parent), EntryTimeoutFor(name)));
  }
  // LookupOrPopulate never returns kUnknown -- it always resolves to a
  // positive entry, a (possibly freshly-cached) negative one, or a refused
  // boundary with its stub (EntryFor answers a stub from its row).
  RET_CHECK_NE(result.kind, LookupResult::Kind::kUnknown);
  // A lookup of a placeholder's name makes a new one, as btrfs makes one at
  // each lookup that finds no dentry of it (PlaceholderAttr). It replaces
  // the one the kernel holds only once its reply reaches the kernel: a
  // failed lookup leaves the held one, as btrfs does.
  if (IsMadePlaceholder(result.id)) request.remaking_placeholder = result.id;
  // A mountpoint's name (the mount's path walk looks it up): its empty
  // directory (EntryFor).
  if (parent == kRootInode) {
    RETURN_IF_ERROR(NoteInRoot(ctx_, name, result.id));
  }
  ASSIGN_OR_RETURN(EntryReply entry, EntryAtName(request, result.id));
  entry.entry_timeout = std::min(entry.entry_timeout, EntryTimeoutFor(name));
  RETURN_IF_ERROR(ReplyEntry(request, req, entry));
  if (request.remade_placeholder.has_value()) {
    placeholders_.insert_or_assign(result.id, *request.remade_placeholder);
  }
  return absl::OkStatus();
}

void DirCacheFS::StampListing(Request &request, InodeId dir, uint64_t fh,
                              uint32_t flags) {
  // Of a program's own flags the kernel has asked whether it may set this one
  // (fs/namei.c:may_open, fs/fcntl.c:setfl, Linux v6.18). fanotify(7) opens
  // with it unasked, also natively. Read, not pinned: a caller without the
  // right
  if ((flags & O_NOATIME) != 0) return;
  OpenDirectory *open = open_files_.DirectoryOf(fh);
  if (open == nullptr) {
    StampAtime(request, dir);
    return;
  }
  bool failed = open->read_failed || open->stamp_failed;
  if (!StampAtime(request, dir,
                  failed ? SourceReads::kNone : SourceReads::kUntilOneFails)) {
    open->stamp_failed = true;
  }
}

absl::Status DirCacheFS::Opendir(Request &state, FuseRequest &req, InodeId id,
                                 const OpendirRequest &request) {
  bool mountpoint = ctx_.mountpoints.Covers(id);
  // Below a stub dcfs serves nothing, and a mountpoint is listed as empty.
  if (mountpoint && IsStub(id)) return req.ReplyOpen(OpenReply{});
  // Listing any other stub is looking inside the boundary.
  if (IsStub(id)) return RefuseStub(req, id, "opendir");
  // A removed directory can still be opened (by a process whose working
  // directory it was); the kernel itself then answers its reads with
  // ENOENT, as for any removed directory.
  ASSIGN_OR_RETURN(ReplyAttr reply, RequireAttrOrRemoved(state, id));
  ASSIGN_OR_RETURN(reply, FreshAttr(state, id, reply));
  if (!S_ISDIR(reply.attr.st.st_mode)) return req.ReplyErrno(ENOTDIR);
  RETURN_IF_ERROR(AskToRead(state, req, id, reply.attr));
  // A mountpoint opens with nothing behind it (Readdir lists it empty), but for
  // the kernel's walk to what is below it.
  if (mountpoint) {
    if (!HandleWalks::IsWalk(request.flags)) return req.ReplyOpen(OpenReply{});
    uint64_t walk = open_files_.NewHandle();
    walks_.Opened(walk);
    return req.ReplyOpen(OpenReply{.fh = walk, .backing_id = std::nullopt});
  }
  uint64_t handle = open_files_.Open(OpenDirectory{
      .ino = id, .write_errors_seen = SampleWriteError(ctx_, id)});
  return req.ReplyOpen(OpenReply{.fh = handle, .backing_id = std::nullopt});
}

namespace {

constexpr InterruptionPoint kListingBelow("a listing's next name");
constexpr InterruptionPoint kListingParent("a listing's \"..\"");
constexpr InterruptionPoint kRefresh("refreshing a listing's entry");

// The "." or ".." entry of a plain READDIR reply: the directory's (or its
// parent's) backing inode number, as every other entry reports, never its
// nodeid.
struct stat DotStat(const CachedAttr &attr) {
  struct stat st = {};
  st.st_ino = static_cast<ino_t>(attr.backing_ino);
  st.st_mode = S_IFDIR;
  return st;
}

// What a READDIR or READDIRPLUS replies once building its `count` entries
// stopped with `built` (docs/style.md 1.12, the most useful answer): an
// interruption point's EINTR, which comes only once some entries are built
// (OnceListingHasEntries), is OK, those entries being a short listing, a
// valid getdents result (the kernel's own getdents returns one when a
// signal comes after its first entry: fs/readdir.c:366, filldir64; Linux
// v7.3-rc7), which the next call continues from its last offset. Any
// other error, a backing syscall's own EINTR before the first entry
// included, is the reply.
// Pinned: BlockedDiskTest.AGetdentsWithASignalPendingEndsAfterItsFirstEntry
absl::Status ShortListingOnInterrupt(const absl::Status &built, size_t count) {
  if (count > 0 && GetErrnoFromStatus(built).value_or(0) == EINTR) {
    return absl::OkStatus();
  }
  return built;
}

// The interruption point a listing's next backing read passes: none
// before its first entry (as the kernel's getdents delivers one before it
// checks for a signal), `point` once `entries` has one.
template <typename Entry>
std::optional<InterruptionPoint> OnceListingHasEntries(
    const std::vector<Entry> &entries, InterruptionPoint point) {
  if (entries.empty()) return std::nullopt;
  return point;
}

// The ListDir cursor a readdir offset resumes from: offsets 0 and 1 are
// reserved for "." and ".."; real entries start at offset 2 (cursor 0).
int64_t CursorFromOffset(off_t off) { return off >= 2 ? off - 2 : 0; }

// The buffer space a readdir entry named `name` needs, as DirentWriter writes
// it. Used to stop asking the cache (ListDir/GetAttr) for more entries than a
// reply can possibly hold, rather than collecting the whole directory and
// letting ReplyDirs() alone discard what doesn't fit -- that would cost one
// cache read per entry of the directory on every single readdir call,
// quadratic in directory size.
size_t DirEntrySize(std::string_view name) {
  return DirentWriter::Size(name.size());
}

// As DirEntrySize, for a readdirplus entry.
size_t DirEntryPlusSize(std::string_view name) {
  return DirentWriter::PlusSize(name.size());
}

// How many rows a listing reads per query: one more than a reply of `budget`
// bytes can hold at the smallest entry (a one-byte name).
int64_t RowsToRead(size_t budget,
                   absl::FunctionRef<size_t(std::string_view)> entry_size) {
  return static_cast<int64_t>(budget / entry_size("a")) + 1;
}

}  // namespace

absl::StatusOr<DirCacheFS::KnownRows> DirCacheFS::ListKnown(
    InodeId dir, int64_t cursor, int64_t end, ListingOf of, size_t room,
    absl::FunctionRef<size_t(std::string_view)> entry_size,
    absl::optional_ref<const DirectoryReading> reading) {
  KnownRows known = {.listed = {}, .room = room, .full = false};
  RETURN_IF_ERROR(ListEntries(
      ctx_, dir, cursor, of,
      [&](std::string_view name, InodeId child, int64_t next_cursor,
          const CachedAttr *absl_nullable attr,
          const ListedAs *absl_nullable listed) -> absl::StatusOr<bool> {
        if (next_cursor > end) return false;
        if (reading.has_value() && !reading->names.contains(name)) return true;
        // Stop once the reply is full: the kernel will call again from the
        // cursor this entry's offset encodes.
        size_t size = entry_size(name);
        known.full = size > known.room;
        if (known.full) return false;
        known.listed.push_back({.name = std::string(name),
                                .child = child,
                                .next_cursor = next_cursor,
                                .attr = attr != nullptr
                                            ? std::optional<CachedAttr>(*attr)
                                            : std::nullopt,
                                .alone = {}});
        if (listed != nullptr) {
          known.listed.back().alone = {.name = std::string(name),
                                       .ino = listed->ino,
                                       .type = listed->type};
        }
        known.room -= size;
        return true;
      },
      RowsToRead(room, entry_size)));
  return known;
}

absl::Status DirCacheFS::ResolveForListing(
    Request &request, InodeId dir, const std::vector<UnknownRow> &unknown,
    size_t room, absl::FunctionRef<size_t(std::string_view)> entry_size,
    bool has_entry, Resolved &resolved) {
  size_t count = NamesToProbe(unknown.size(), room, [&](size_t i) {
    return entry_size(unknown[i].name);
  });
  std::vector<std::string> names;
  names.reserve(count);
  for (size_t i = 0; i < count; ++i) names.push_back(unknown[i].name);
  resolved.probed += names.size();
  // Never interrupted before the listing has an entry: an empty reply is its
  // end. (So unknown names that are gone are resolved up to one that is there.
  // They are of changes that were not recorded, so there are few.)
  absl::StatusOr<ResolvedNames> resolves =
      ResolveNames(ctx_, request, dir, names, has_entry);
  if (!resolves.ok()) {
    // The directory's own failure: the backing's listing gives no name either.
    // One that is gone has no row any more: ENOENT, as getdents64 says of it
    // (fs/readdir.c:iterate_dir, Linux v7.3).
    // Pinned: HeldDescriptorFactsTest.AHeldDirectoryThatWasRemovedIsENOENT
    RETURN_IF_ERROR(GetAttr(ctx_, dir).status());
    return std::move(resolves).status();
  }
  ResolvedNames &found = *resolves;
  // One that is there needs its row, whose number is its offset. One that is
  // gone needs none (the cache's disk may be full), unless a change of the
  // directory since may have made it.
  if (found.changed) {
    // TODO(coroutines): wait for what kept them from being recorded instead.
    resolved.stopped = ProducedErrnoToStatus(
        EAGAIN, absl::StrCat("Directory ", dir, " changed while ",
                             EscapeBytes(names.front()),
                             " was resolved for a listing of it"));
    return absl::OkStatus();
  }
  for (size_t i = 0; i < found.results.size(); ++i) {
    if (found.results[i].kind != LookupResult::Kind::kNegative) continue;
    resolved.gone.insert(absl::c_upper_bound(resolved.gone, unknown[i].name),
                         unknown[i].name);
  }
  resolved.stopped = std::move(found.stopped);
  return absl::OkStatus();
}

absl::StatusOr<std::vector<UnknownRow>> DirCacheFS::UnknownFrom(
    InodeId dir, int64_t cursor, int64_t limit, const Resolved &resolved) {
  ASSIGN_OR_RETURN(
      std::vector<UnknownRow> unknown,
      ListUnknownRows(ctx_, dir, cursor, limit + std::ssize(resolved.gone),
                      resolved.of));
  std::erase_if(unknown, [&](const UnknownRow &row) {
    return absl::c_binary_search(resolved.gone, row.name);
  });
  return unknown;
}

absl::StatusOr<ListingState> DirCacheFS::StateFrom(InodeId dir, int64_t cursor,
                                                   const Resolved &resolved) {
  ASSIGN_OR_RETURN(ListingState state,
                   GetListingState(ctx_, dir, cursor, resolved.of));
  if (!state.first_unknown.has_value() || resolved.gone.empty()) return state;
  ASSIGN_OR_RETURN(
      std::vector<UnknownRow> unknown,
      UnknownFrom(dir, *state.first_unknown - 1, /*limit=*/1, resolved));
  state.first_unknown = std::nullopt;
  if (!unknown.empty()) state.first_unknown = unknown.front().cursor;
  return state;
}

absl::StatusOr<ListingState> DirCacheFS::StateAfterResolving(
    Request &request, InodeId dir, int64_t cursor, Resolved &resolved) {
  ASSIGN_OR_RETURN(ListingState state, StateFrom(dir, cursor, resolved));
  if (state.complete) return state;
  if (resolved.waiting_since.has_value()) {
    ASSIGN_OR_RETURN(int64_t epoch, DirEpoch(ctx_, dir));
    if (epoch == *resolved.waiting_since) return state;
  }
  // `dir` was found changed, or gone: not every name has a row now, and any
  // that has may be unknown again.
  resolved.gone.clear();
  // Whatever stopped the listing is asked again, of what `dir` holds now.
  resolved.stopped = ReadOn(request, dir, resolved);
  if (IsReadFailure(resolved.stopped)) return resolved.stopped;
  return StateFrom(dir, cursor, resolved);
}

absl::StatusOr<ListingState> DirCacheFS::FirstListingState(Request &request,
                                                           InodeId dir,
                                                           int64_t cursor,
                                                           Resolved &resolved) {
  ASSIGN_OR_RETURN(ListingState state,
                   GetListingState(ctx_, dir, cursor, resolved.of));
  if (state.complete) return state;
  ASSIGN_OR_RETURN(resolved.waiting_since, ReadingWaits(ctx_, dir));
  if (resolved.waiting_since.has_value()) return state;
  return StateAfterReading(request, dir, cursor, resolved);
}

absl::StatusOr<ListingState> DirCacheFS::StateAfterReading(Request &request,
                                                           InodeId dir,
                                                           int64_t cursor,
                                                           Resolved &resolved) {
  RETURN_IF_ERROR(ReadOn(request, dir, resolved));
  return StateFrom(dir, cursor, resolved);
}

absl::Status DirCacheFS::ReadOn(Request &request, InodeId dir,
                                Resolved &resolved) {
  ASSIGN_OR_RETURN(bool every_name, ListUntilComplete(ctx_, request, dir));
  resolved.has_read = true;
  resolved.waiting_since = std::nullopt;
  if (!every_name) {
    ASSIGN_OR_RETURN(resolved.waiting_since, DirEpoch(ctx_, dir));
  }
  return absl::OkStatus();
}

absl::StatusOr<std::vector<UnknownRow>> DirCacheFS::UnknownToList(
    InodeId dir, const ListingState &state, const KnownRows &known,
    const Resolved &resolved,
    absl::FunctionRef<size_t(std::string_view)> entry_size) {
  if (!state.first_unknown.has_value() || known.full) {
    return std::vector<UnknownRow>();
  }
  // (A round probes no more, whatever room the reply has: NamesToProbe.)
  return UnknownFrom(dir, *state.first_unknown - 1,
                     std::min<int64_t>(RowsToRead(known.room, entry_size),
                                       kProbesOfOneRequest),
                     resolved);
}

absl::StatusOr<std::vector<DirCacheFS::Listed>> DirCacheFS::ListCached(
    Request &request, InodeId dir, int64_t cursor, ListingOf of, size_t budget,
    absl::FunctionRef<size_t(std::string_view)> entry_size) {
  // A readdir reply is built from the cached dentries (its offsets are
  // their rowids), so it needs the names recorded, not just read. The first
  // request for an incomplete directory reads a part of its names, and checks
  // again; one after it does only where the parts before have no name left to
  // give. Only another
  // request can keep that population from being recorded (a guard event of
  // `dir`, or its epoch moving, between the population's snapshot and its
  // commit: see CanFill). Today nothing else runs; under coroutines
  // the kernel's lock on `dir`, held across a READDIR, keeps out every
  // mutation of its names (formal/README.md, KernelDirLock), not every
  // guard event of `dir`. A listing that could not be recorded is
  // reported (EAGAIN), not populated again.
  // TODO(coroutines): wait for what kept it from being recorded instead.
  RETURN_IF_ERROR(AskAgainForNamesOfClient(ctx_, dir));
  Resolved resolved = {.of = of};
  ASSIGN_OR_RETURN(ListingState state,
                   FirstListingState(request, dir, cursor, resolved));

  // Now every name there has a row, or every one that the reading has come to,
  // but some may be unknown, as a listed one is to a listing of kObjects
  // (docs/design.md, "Readdir"). A round takes the known names before the first
  // unknown one that it has not found gone; if the reply has room for that too,
  // the round resolves it and those after it for the next. (It looks from
  // `cursor` each time: formal/listing_two.tla, "asked_is_known".) Each round
  // resolves a name or is the last. So is the one after kProbesOfOneRequest
  // probes, if the reply has a name: a short one, which the next request
  // continues. Invariants (formal/listing.tla): no name is given from behind an
  // unknown one, and the reply is empty only if every name after `cursor` is
  // known or was just found gone. No syscall comes between a round's look for
  // unknown names and its walk, nor from the last one to the return, so no name
  // can become unknown in between (formal/README.md, readdirplus_unlocked).
  while (true) {
    int64_t end =
        state.first_unknown.value_or(std::numeric_limits<int64_t>::max());
    ASSIGN_OR_RETURN(KnownRows known,
                     ListKnown(dir, cursor, end, of, budget, entry_size,
                               /*reading=*/std::nullopt));
    ASSIGN_OR_RETURN(std::vector<UnknownRow> unknown,
                     UnknownToList(dir, state, known, resolved, entry_size));
    ListingStep step = NextStep(
        {.of_names = of == ListingOf::kNames,
         .complete = state.complete,
         .has_read = resolved.has_read,
         .probed = resolved.probed,
         .stopped = !resolved.stopped.ok(),
         .has_name = !known.listed.empty(),
         .is_full = known.full,
         .unknown_next = !unknown.empty(),
         .unknown_fits = !unknown.empty() &&
                         entry_size(unknown.front().name) <= known.room});
    if (step == ListingStep::kReadOn) {
      ASSIGN_OR_RETURN(state,
                       StateAfterReading(request, dir, cursor, resolved));
      continue;
    }
    if (step == ListingStep::kReply) {
      // Model: ReaddirStep (or the readdir's Arrive) serving.
      ctx_.events->ListChecked(ctx_, dir, true);
      return std::move(known.listed);
    }
    if (step == ListingStep::kFail) {
      ctx_.events->ListChecked(ctx_, dir, false);
      return resolved.stopped;
    }
    RETURN_IF_ERROR(ResolveForListing(request, dir, unknown, known.room,
                                      entry_size, !known.listed.empty(),
                                      resolved));
    if (IsReadFailure(resolved.stopped)) return resolved.stopped;
    ASSIGN_OR_RETURN(state,
                     StateAfterResolving(request, dir, cursor, resolved));
  }
}

absl::StatusOr<std::vector<DirCacheFS::Listed>> DirCacheFS::ListAlone(
    InodeId dir, int64_t cursor, size_t budget,
    absl::FunctionRef<size_t(std::string_view)> entry_size,
    const DirectoryReading &reading,
    absl::FunctionRef<bool(std::string_view)> leave_out) {
  std::vector<Listed> listed;
  size_t room = budget;
  while (true) {
    // The known names before the next unknown one, and that.
    ASSIGN_OR_RETURN(std::vector<UnknownRow> unknown,
                     ListUnknownRows(ctx_, dir, cursor, /*limit=*/1));
    int64_t end = unknown.empty() ? std::numeric_limits<int64_t>::max()
                                  : unknown.front().cursor;
    ASSIGN_OR_RETURN(KnownRows known,
                     ListKnown(dir, cursor, end, ListingOf::kObjects, room,
                               entry_size, reading));
    absl::c_move(known.listed, std::back_inserter(listed));
    room = known.room;
    if (known.full || unknown.empty()) return listed;
    cursor = end;
    auto alone = reading.names.find(unknown.front().name);
    if (alone == reading.names.end()) continue;
    if (leave_out(alone->first)) continue;
    size_t size = entry_size(alone->first);
    if (size > room) return listed;
    room -= size;
    listed.push_back(
        {.name = alone->first, .next_cursor = end, .alone = alone->second});
  }
}

absl::StatusOr<std::vector<DirCacheFS::Listed>> DirCacheFS::ListFrom(
    Request &request, InodeId dir, off_t off, ListingOf of, size_t budget,
    absl::FunctionRef<size_t(std::string_view)> entry_size,
    OpenDirectory &open) {
  int64_t cursor = CursorFromOffset(off);
  if (!open.read_failed) {
    return ListCached(request, dir, cursor, of, budget, entry_size);
  }
  if (off == 0 || !open.reading.has_value()) {
    ASSIGN_OR_RETURN(open.reading, ReadNamesAlone(ctx_, request, dir, cursor));
  }
  // Whose file cannot be read to tell whether the name is dcfs's own.
  auto may_be_hidden = [this](std::string_view name) {
    return ctx_.hidden_files.has_value() && MayBeHiddenName(name);
  };
  return ListAlone(dir, cursor, budget, entry_size, *open.reading,
                   may_be_hidden);
}

absl::StatusOr<std::optional<InodeId>> DirCacheFS::ParentToList(
    Request &request, InodeId dir, const OpenDirectory &open,
    std::optional<InterruptionPoint> interruption_point) {
  if (open.read_failed) return CachedParentOf(ctx_, dir);
  return ParentOf(ctx_, request, dir, interruption_point);
}

namespace {

// Whether a listing gives "." and "..": not if the backing's own failed before
// them.
bool GivesDots(absl::optional_ref<const DirectoryReading> reading) {
  return !reading.has_value() || reading->end.ok() ||
         reading->dot_dot.has_value();
}

// The ".." of a directory whose parent the cache does not know, as `reading`
// has it.
struct stat UnknownParent(absl::optional_ref<const DirectoryReading> reading) {
  struct stat st = {};
  if (reading.has_value()) st.st_ino = reading->dot_dot.value_or(0);
  st.st_mode = S_IFDIR;
  return st;
}

// The name alone, as readdir(2) has it: the kernel looks it up if it is used,
// as it does a stub's (AppendDirEntriesPlus).
EntryReply NameAlone(const BackingDirent &dirent) {
  EntryReply entry{};
  entry.attr.st_ino = dirent.ino;
  entry.attr.st_mode = dirent.type;
  return entry;
}

}  // namespace

absl::Status DirCacheFS::AppendDirEntries(Request &request, InodeId dir,
                                          off_t off,
                                          const std::vector<Listed> &listed,
                                          const OpenDirectory &open,
                                          std::vector<FuseDirEntry> &entries) {
  bool dots = GivesDots(open.reading);
  if (dots && off < 1) {
    ASSIGN_OR_RETURN(CachedAttr attr, RequireAttr(dir));
    entries.push_back({.name = ".", .stbuf = DotStat(attr), .off = 1});
  }
  if (dots && off < 2) {
    // The root is its own parent (ParentOf), as a mount's root is: what is
    // above --source is not part of the tree dcfs serves.
    ASSIGN_OR_RETURN(
        std::optional<InodeId> parent,
        ParentToList(request, dir, open,
                     OnceListingHasEntries(entries, kListingParent)));
    struct stat up = UnknownParent(open.reading);
    if (parent.has_value()) {
      ASSIGN_OR_RETURN(CachedAttr attr, RequireAttr(*parent));
      up = DotStat(attr);
    }
    entries.push_back({.name = "..", .stbuf = up, .off = 2});
  }
  for (const Listed &e : listed) {
    if (e.alone.has_value()) {
      entries.push_back({.name = e.name,
                         .stbuf = NameAlone(*e.alone).attr,
                         .off = e.next_cursor + 2});
      continue;
    }
    // A stub's backing_ino is its nodeid (SubvolumeRow). Rows with valid
    // attributes came with the listing; the rest are read as before.
    std::optional<CachedAttr> attr = e.attr;
    if (!attr.has_value()) {
      ASSIGN_OR_RETURN(attr, RequireAttr(e.child));
    }
    struct stat st = {};
    st.st_ino = attr->backing_ino;
    st.st_mode = attr->st.st_mode;
    entries.push_back({.name = e.name, .stbuf = st, .off = e.next_cursor + 2});
  }
  return absl::OkStatus();
}

absl::StatusOr<EntryReply> DirCacheFS::EntryToList(
    Request &request, InodeId id, OpenDirectory &open,
    std::optional<InterruptionPoint> interruption_point) {
  CachedAttr row = {};
  if (open.read_failed) {
    ASSIGN_OR_RETURN(row, RequireAttr(id));
  }
  if (!open.read_failed || row.valid) {
    absl::StatusOr<EntryReply> entry =
        EntryFor(request, id, interruption_point);
    if (entry.ok() || CarriedErrno(entry.status()) == EINTR) return entry;
    ASSIGN_OR_RETURN(row, RequireAttr(id));
    LogUnread(id, entry.status());
    open.read_failed |= IsReadFailure(entry.status());
  }
  EntryReply name_alone{};
  name_alone.attr.st_ino = row.backing_ino;
  name_alone.attr.st_mode = row.st.st_mode;
  return name_alone;
}

absl::Status DirCacheFS::AppendDotsPlus(
    Request &request, InodeId dir, off_t off, OpenDirectory &open,
    std::vector<FuseDirEntryPlus> &entries) {
  if (!GivesDots(open.reading)) return absl::OkStatus();
  if (off < 1) {
    ASSIGN_OR_RETURN(EntryReply entry,
                     EntryToList(request, dir, open,
                                 OnceListingHasEntries(entries, kRefresh)));
    entries.push_back({.name = ".", .entry = entry, .off = 1});
  }
  if (off < 2) {
    ASSIGN_OR_RETURN(
        std::optional<InodeId> parent,
        ParentToList(request, dir, open,
                     OnceListingHasEntries(entries, kListingParent)));
    EntryReply entry{};
    entry.attr = UnknownParent(open.reading);
    if (parent.has_value()) {
      ASSIGN_OR_RETURN(entry,
                       EntryToList(request, *parent, open,
                                   OnceListingHasEntries(entries, kRefresh)));
    }
    entries.push_back({.name = "..", .entry = entry, .off = 2});
  }
  return absl::OkStatus();
}

absl::Status DirCacheFS::AppendDirEntriesPlus(
    Request &request, InodeId dir, off_t off, const std::vector<Listed> &listed,
    OpenDirectory &open, std::vector<FuseDirEntryPlus> &entries) {
  RETURN_IF_ERROR(AppendDotsPlus(request, dir, off, open, entries));
  // EntryToList may refresh an entry's attributes (syscalls; a fill, guarded on
  // its own). Only entries that fit the reply were listed, so nothing is
  // refreshed for an entry the reply then drops.
  bool searched_rightly = KernelSearchesRightly(request, dir);
  for (const Listed &e : listed) {
    if (e.alone.has_value()) {
      entries.push_back({.name = e.name,
                         .entry = NameAlone(*e.alone),
                         .off = e.next_cursor + 2});
      continue;
    }
    std::optional<InterruptionPoint> point =
        OnceListingHasEntries(entries, kRefresh);
    // Before its entry: a mountpoint's is its empty directory.
    if (dir == kRootInode) RETURN_IF_ERROR(NoteInRoot(ctx_, e.name, e.child));
    absl::StatusOr<EntryReply> entry =
        [&]() ABSL_EXCLUSIVE_LOCKS_REQUIRED(
            kMayWaitForDisk) -> absl::StatusOr<EntryReply> {
      // By its name alone: its attributes are read from the backing when the
      // kernel asks for them, which it does of the mount over it instead.
      if (ctx_.mountpoints.Covers(e.child)) {
        EntryReply name{};
        ASSIGN_OR_RETURN(name.attr.st_ino, MountpointIno(e.child));
        name.attr.st_mode = S_IFDIR;
        return name;
      }
      if (e.attr.has_value()) {
        return EntryForAttr(request, e.child, *e.attr, point);
      }
      return EntryToList(request, e.child, open, point);
    }();
    // Its object was found gone: the reply ends before the name, unknown now.
    if (!entry.ok() && CarriedErrno(RequireAttr(e.child).status()) == ESTALE) {
      return absl::OkStatus();
    }
    RETURN_IF_ERROR(entry.status());
    entry->entry_timeout = std::min(
        NameTimeoutIn(dir, *entry, searched_rightly), EntryTimeoutFor(e.name));
    entries.push_back(
        {.name = e.name, .entry = *entry, .off = e.next_cursor + 2});
  }
  return absl::OkStatus();
}

namespace {

bool IsDotOrDotDot(std::string_view name) {
  return name == "." || name == "..";
}

// Whether `name` in `dir` is a hidden name of dcfs's own, or is of a file that
// cannot be read to tell.
bool IsNotShown(Context &ctx, Request &request, InodeId dir,
                std::string_view name)
    ABSL_EXCLUSIVE_LOCKS_REQUIRED(kMayWaitForDisk) {
  if (!MayBeHiddenName(name)) return false;
  absl::StatusOr<LookupResult> found =
      LookupOrPopulate(ctx, request, dir, name);
  return !found.ok() || found->kind == LookupResult::Kind::kNegative;
}

}  // namespace

absl::StatusOr<std::vector<BackingDirent>> DirCacheFS::NamesBelow(
    Request &request, InodeId dir, off_t off, size_t size, uint32_t flags) {
  for (;;) {
    ASSIGN_OR_RETURN(std::vector<BackingDirent> listed,
                     ReadDirectoryFrom(ctx_, request, dir, off, size, flags));
    if (!ctx_.hidden_files.has_value() || listed.empty()) return listed;
    off = listed.back().next;
    std::vector<BackingDirent> shown;
    for (BackingDirent &dirent : listed) {
      if (IsNotShown(ctx_, request, dir, dirent.name)) continue;
      shown.push_back(std::move(dirent));
    }
    // A reply with no name is the listing's end.
    if (!shown.empty()) return shown;
  }
}

namespace {

// ReadNamesAlone, without the names that no listing shows.
absl::StatusOr<DirectoryReading> ReadShownNames(Context &ctx, Request &request,
                                                InodeId dir, int64_t cursor)
    ABSL_EXCLUSIVE_LOCKS_REQUIRED(kMayWaitForDisk) {
  ASSIGN_OR_RETURN(DirectoryReading reading,
                   ReadNamesAlone(ctx, request, dir, cursor));
  for (const std::string &name : SortedKeys(reading.names)) {
    if (IsNotShown(ctx, request, dir, name)) reading.names.erase(name);
  }
  return reading;
}

}  // namespace

absl::StatusOr<std::vector<BackingDirent>> DirCacheFS::NamesOfLate(
    Request &request, InodeId dir, uint64_t fh, off_t off, size_t size) {
  OpenDirectory *found = open_files_.DirectoryOf(fh);
  OpenDirectory unopened = {.ino = dir};
  OpenDirectory &open = found != nullptr ? *found : unopened;
  int64_t cursor = CursorFromOffset(off);
  // The names of a failed listing (ListFrom) may have hidden ones among them.
  if (off == 0 || open.read_failed || !open.reading.has_value()) {
    ASSIGN_OR_RETURN(open.reading, ReadShownNames(ctx_, request, dir, cursor));
    open.read_failed = false;
  }
  const DirectoryReading &reading = *open.reading;
  std::vector<BackingDirent> names;
  if (off < 1 && GivesDots(reading)) {
    ASSIGN_OR_RETURN(ino_t dot, MountpointIno(dir));
    names.push_back({.name = ".", .ino = dot, .type = S_IFDIR, .next = 1});
  }
  if (off < 2 && reading.dot_dot.has_value()) {
    ino_t up = *reading.dot_dot;
    // The root is its own parent, as in any listing (AppendDirEntries).
    if (dir == kRootInode) {
      ASSIGN_OR_RETURN(up, MountpointIno(dir));
    }
    names.push_back({.name = "..", .ino = up, .type = S_IFDIR, .next = 2});
  }
  ASSIGN_OR_RETURN(std::vector<Listed> listed,
                   ListAlone(dir, cursor, size, DirEntrySize, reading,
                             [](std::string_view) { return false; }));
  for (const Listed &row : listed) {
    names.push_back(reading.names.at(row.name));
    names.back().next = row.next_cursor + 2;
  }
  if (names.empty()) RETURN_IF_ERROR(reading.end);
  return names;
}

absl::StatusOr<std::vector<BackingDirent>> DirCacheFS::NamesUnrecorded(
    Request &request, InodeId dir, uint64_t fh, off_t off, size_t size,
    uint32_t flags) {
  if (ctx_.mountpoints.Below(dir)) {
    return NamesBelow(request, dir, off, size, flags);
  }
  return NamesOfLate(request, dir, fh, off, size);
}

absl::Status DirCacheFS::ReaddirBelow(Request &request, FuseRequest &req,
                                      InodeId dir, uint64_t fh, size_t size,
                                      off_t off, uint32_t flags) {
  ASSIGN_OR_RETURN(std::vector<BackingDirent> listed,
                   NamesUnrecorded(request, dir, fh, off, size, flags));
  std::vector<FuseDirEntry> entries;
  size_t used = 0;
  for (const BackingDirent &dirent : listed) {
    used += DirEntrySize(dirent.name);
    if (used > size) break;
    struct stat listed_as{};
    listed_as.st_ino = dirent.ino;
    // A subvolume's stub shows a number of its own, by which the kernel finds
    // the name of one it opens by handle.
    if (S_ISDIR(dirent.type) &&
        ctx_.filesystem.empty_subvolume_dir_ino.has_value() &&
        !IsDotOrDotDot(dirent.name)) {
      listed_as.st_ino = ListedBelow(request, dir, dirent).attr.st_ino;
    }
    listed_as.st_mode = dirent.type;
    entries.push_back(
        {.name = dirent.name, .stbuf = listed_as, .off = dirent.next});
  }
  return req.ReplyDirs(entries, size);
}

EntryReply DirCacheFS::ListedBelow(Request &request, InodeId dir,
                                   const BackingDirent &dirent) {
  if (IsDotOrDotDot(dirent.name)) return NameAlone(dirent);
  // (Of one that cannot be read, the kernel's own look-up answers why.)
  absl::StatusOr<EntryReply> found = EntryBelow(request, dir, dirent.name);
  return found.ok() && found->nodeid != 0 ? *found : NameAlone(dirent);
}

absl::Status DirCacheFS::ReaddirplusBelow(Request &request, FuseRequest &req,
                                          InodeId dir, uint64_t fh, size_t size,
                                          off_t off, uint32_t flags) {
  std::vector<FuseDirEntryPlus> entries;
  absl::Cleanup settle = [&] {
    for (const FuseDirEntryPlus &e : entries) {
      SettlePlaceholder(static_cast<InodeId>(e.entry.nodeid));
    }
  };
  ASSIGN_OR_RETURN(std::vector<BackingDirent> listed,
                   NamesUnrecorded(request, dir, fh, off, size, flags));
  size_t used = 0;
  for (const BackingDirent &dirent : listed) {
    used += DirEntryPlusSize(dirent.name);
    if (used > size) break;
    if (!entries.empty() &&
        !CheckInterrupted(ctx_, request, kListingBelow).ok()) {
      break;
    }
    entries.push_back({.name = dirent.name,
                       .entry = ListedBelow(request, dir, dirent),
                       .off = dirent.next});
  }
  return ReplyListed(request, req, entries, size);
}

absl::StatusOr<std::optional<std::pair<InodeId, ino_t>>> DirCacheFS::HeldChild(
    Request &request, InodeId mountpoint, const BackingDirent &dirent) {
  // By the inode number; a subvolume's, its tree id, may be a directory's too.
  ASSIGN_OR_RETURN(std::vector<InodeId> rows,
                   RowsOfBackingNumber(ctx_, dirent.ino));
  rows.push_back(static_cast<InodeId>(kSubvolumeNodeidBase + dirent.ino));
  if (absl::c_none_of(
          rows, [&](InodeId id) { return lookups_.Counted(id).has_value(); })) {
    return std::nullopt;
  }
  ASSIGN_OR_RETURN(EntryReply entry,
                   EntryBelow(request, mountpoint, dirent.name));
  auto child = static_cast<InodeId>(entry.nodeid);
  if (!KernelHolds(entry)) return std::nullopt;
  return std::pair(child, entry.attr.st_ino);
}

std::optional<FuseDirEntryPlus> DirCacheFS::EntryOfWalk(
    Request &request, InodeId mountpoint, const BackingDirent &dirent) {
  FuseDirEntryPlus listed = {
      .name = dirent.name, .entry = NameAlone(dirent), .off = dirent.next};
  if (IsDotOrDotDot(dirent.name)) return listed;
  absl::StatusOr<std::optional<std::pair<InodeId, ino_t>>> child =
      HeldChild(request, mountpoint, dirent);
  if (!child.ok()) {
    LOG_EVERY_N_SEC(WARNING, 60)
        << "a file handle from below a name of mountpoints= may get "
           "ESTALE this time: "
        << EscapeBytes(dirent.name) << ": " << child.status();
    return std::nullopt;
  }
  if (!child->has_value()) return std::nullopt;
  const auto &[id, ino] = **child;
  listed.entry.attr.st_ino = ino;
  walks_.Listed(static_cast<Ino>(mountpoint), dirent.name,
                static_cast<Ino>(id));
  return listed;
}

absl::Status DirCacheFS::ReaddirOfWalk(Request &request, FuseRequest &req,
                                       InodeId mountpoint, size_t size,
                                       off_t off, bool plus) {
  std::vector<FuseDirEntryPlus> entries;
  size_t used = 0;
  // An empty reply is the end of the listing, so the names that none of the
  // kernel's children has are read past here. (One entry fits any reply: the
  // kernel offers a page or more.)
  while (entries.empty()) {
    ASSIGN_OR_RETURN(std::vector<BackingDirent> listed,
                     ReadDirectoryFrom(ctx_, request, mountpoint, off, size,
                                       /*flags=*/0));
    if (listed.empty()) break;
    for (const BackingDirent &dirent : listed) {
      off = dirent.next;
      std::optional<FuseDirEntryPlus> entry =
          EntryOfWalk(request, mountpoint, dirent);
      if (!entry.has_value()) continue;
      used += DirEntryPlusSize(entry->name);
      if (used > size) break;
      entries.push_back(*std::move(entry));
    }
  }
  if (plus) return req.ReplyDirsPlus(entries, size);
  std::vector<FuseDirEntry> plain;
  plain.reserve(entries.size());
  for (const FuseDirEntryPlus &e : entries) {
    plain.push_back({.name = e.name, .stbuf = e.entry.attr, .off = e.off});
  }
  return req.ReplyDirs(plain, size);
}

absl::Status DirCacheFS::Readdir(Request &request, FuseRequest &req,
                                 InodeId dir, uint64_t fh, size_t size,
                                 off_t off, uint32_t flags) {
  if (walks_.IsOpen(fh)) {
    return ReaddirOfWalk(request, req, dir, size, off, /*plus=*/false);
  }
  if (ctx_.mountpoints.Covers(dir)) {
    // Its "." and "..", as an empty directory lists, with the inode
    // numbers a stat of each shows (MountpointEntry; SOURCE's root's, as
    // any listing's DotStat).
    std::vector<FuseDirEntry> entries;
    if (off < 1) {
      struct stat dot = {};
      ASSIGN_OR_RETURN(dot.st_ino, MountpointIno(dir));
      dot.st_mode = S_IFDIR;
      entries.push_back({.name = ".", .stbuf = dot, .off = 1});
    }
    if (off < 2) {
      ASSIGN_OR_RETURN(CachedAttr root, RequireAttr(kRootInode));
      entries.push_back({.name = "..", .stbuf = DotStat(root), .off = 2});
    }
    return req.ReplyDirs(entries, size);
  }
  if (IsStub(dir)) return RefuseStub(req, dir, "readdir");
  if (IsNeverRecorded(ctx_, dir)) {
    return ReaddirBelow(request, req, dir, fh, size, off, flags);
  }
  std::vector<FuseDirEntry> entries;
  RETURN_IF_ERROR(ListForOpen(
      dir, fh,
      DiskRef<absl::Status(OpenDirectory &)>(
          [&](OpenDirectory &open)
              ABSL_EXCLUSIVE_LOCKS_REQUIRED(kMayWaitForDisk) {
                entries.clear();
                return ListNames(request, dir, size, off, open, entries);
              })));
  // The access time is stamped in the cache, wherever the listing came from: at
  // each reply, the last and empty one too, as each getdents64 does natively
  // (MountRuleTest.EachPartOfAListingStampsAsNatively compares the two).
  StampListing(request, dir, fh, flags);
  return req.ReplyDirs(entries, size);
}

absl::Status DirCacheFS::ListForOpen(
    InodeId dir, uint64_t fh, DiskRef<absl::Status(OpenDirectory &)> list) {
  OpenDirectory *found = open_files_.DirectoryOf(fh);
  OpenDirectory unopened = {.ino = dir};
  OpenDirectory &open = found != nullptr ? *found : unopened;
  absl::Status listed = list(open);
  if (open.read_failed || !IsReadFailure(listed)) return listed;
  // The directory is gone: so says the failure.
  if (!GetAttr(ctx_, dir).ok()) return listed;
  LogUnread(dir, listed);
  open.read_failed = true;
  return list(open);
}

absl::Status DirCacheFS::ListNames(Request &request, InodeId dir, size_t size,
                                   off_t off, OpenDirectory &open,
                                   std::vector<FuseDirEntry> &entries) {
  size_t used = 0;
  if (off < 1) used += DirEntrySize(".");
  if (off < 2) used += DirEntrySize("..");
  // First, before any syscall: see ListCached.
  ASSIGN_OR_RETURN(std::vector<Listed> listed,
                   ListFrom(request, dir, off, ListingOf::kNames,
                            size > used ? size - used : 0, DirEntrySize, open));
  // Between the failure and the reply: an interrupt after some entries
  // were built replies those.
  absl::Status built =
      AppendDirEntries(request, dir, off, listed, open, entries);
  RETURN_IF_ERROR(ShortListingOnInterrupt(built, entries.size()));
  if (entries.empty() && open.reading.has_value()) return open.reading->end;
  return absl::OkStatus();
}

absl::Status DirCacheFS::ListPlus(Request &request, InodeId dir, size_t size,
                                  off_t off, OpenDirectory &open,
                                  std::vector<FuseDirEntryPlus> &entries) {
  size_t used = 0;
  if (off < 1) used += DirEntryPlusSize(".");
  if (off < 2) used += DirEntryPlusSize("..");
  // An empty reply would be the end of the listing, so one whose first name was
  // found gone is made again, with what the name leads to now. This tries no
  // failed call again: each turn has taken a row that a name of `dir` led to,
  // and a row written in its place was just read from the backing, so it does
  // not go again without a change from outside.
  std::vector<Listed> listed;
  do {
    // First, before any syscall: see ListCached.
    ASSIGN_OR_RETURN(listed, ListFrom(request, dir, off, ListingOf::kObjects,
                                      size > used ? size - used : 0,
                                      DirEntryPlusSize, open));
    // Between the failure and the reply: an interrupt after some entries
    // were built replies those.
    RETURN_IF_ERROR(ShortListingOnInterrupt(
        AppendDirEntriesPlus(request, dir, off, listed, open, entries),
        entries.size()));
  } while (entries.empty() && !listed.empty());
  if (entries.empty() && open.reading.has_value()) return open.reading->end;
  return absl::OkStatus();
}

absl::Status DirCacheFS::Readdirplus(Request &request, FuseRequest &req,
                                     InodeId dir, uint64_t fh, size_t size,
                                     off_t off, uint32_t flags) {
  if (walks_.IsOpen(fh)) {
    return ReaddirOfWalk(request, req, dir, size, off, /*plus=*/true);
  }
  if (ctx_.mountpoints.Covers(dir)) {
    // Its "." and "..", as an empty directory lists; the kernel links
    // neither (fs/fuse/readdir.c:fuse_direntplus_link, Linux v6.18), so no
    // lookup is counted.
    // Pinned: FuseRequestFactsTest.ReaddirplusCountsNoLookupForDotOrDotDot
    std::vector<FuseDirEntryPlus> entries;
    if (off < 1) {
      EntryReply entry{};
      ASSIGN_OR_RETURN(entry.attr.st_ino, MountpointIno(dir));
      entry.attr.st_mode = S_IFDIR;
      entries.push_back({.name = ".", .entry = entry, .off = 1});
    }
    if (off < 2) {
      ASSIGN_OR_RETURN(EntryReply entry, EntryFor(request, kRootInode));
      entries.push_back({.name = "..", .entry = entry, .off = 2});
    }
    return req.ReplyDirsPlus(entries, size);
  }
  if (IsStub(dir)) return RefuseStub(req, dir, "readdirplus");
  if (IsNeverRecorded(ctx_, dir)) {
    return ReaddirplusBelow(request, req, dir, fh, size, off, flags);
  }
  std::vector<FuseDirEntryPlus> entries;
  // The placeholders listed in a reply that did not reach the kernel go.
  auto drop = [&] {
    for (const FuseDirEntryPlus &e : entries) {
      SettlePlaceholder(static_cast<InodeId>(e.entry.nodeid));
    }
    entries.clear();
  };
  absl::Cleanup settle = drop;
  RETURN_IF_ERROR(ListForOpen(
      dir, fh,
      DiskRef<absl::Status(OpenDirectory &)>(
          [&](OpenDirectory &open)
              ABSL_EXCLUSIVE_LOCKS_REQUIRED(kMayWaitForDisk) {
                drop();
                return ListPlus(request, dir, size, off, open, entries);
              })));
  // As for Readdir: once a reply, however often ListPlus listed for it.
  StampListing(request, dir, fh, flags);
  return ReplyListed(request, req, entries, size);
}

absl::Status DirCacheFS::ReplyListed(Request &request, FuseRequest &req,
                                     std::vector<FuseDirEntryPlus> &entries,
                                     size_t size) {
  RETURN_IF_ERROR(req.ReplyDirsPlus(entries, size));
  // The kernel counts a lookup for every entry in the reply with a nonzero
  // nodeid except "." and ".." (fuse_direntplus_link), whether or not it
  // fits the caller's buffer (it sends FORGET for those it cannot link).
  // Every entry collected above fits the reply (checked as it was listed),
  // so all of them were sent. A nodeid given its row back by the listing
  // answers from the row (as at ReplyEntry).
  SettleReinstated(request);
  for (const FuseDirEntryPlus &e : entries) {
    if (e.name != "." && e.name != ".." && e.entry.nodeid != 0) {
      CountLookup(static_cast<InodeId>(e.entry.nodeid));
      NoteLifetime(static_cast<InodeId>(e.entry.nodeid), LifetimeStep::kLookup);
    }
  }
  return absl::OkStatus();
}

absl::Status DirCacheFS::Releasedir(FuseRequest &req, InodeId id,
                                    const ReleasedirRequest &request) {
  // (A mountpoint's open has no entry.)
  open_files_.CloseDirectory(request.fh);
  walks_.Released(request.fh);
  // Few directories have one, and there may be many open ones to look at. (A
  // reading of the names stays: nfsd opens and closes the directory for each
  // request of a listing.)
  if (ctx_.dirty.write_errors.contains(id) &&
      !open_files_.IsDirectoryOpen(id)) {
    EndWriteErrors(ctx_, id);
  }
  return req.ReplyErrno(0);
}

}  // namespace dcfs
