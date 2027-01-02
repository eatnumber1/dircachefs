// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
// The edge of dcfs for the proof of a listing (harness_listing.cc): the
// metadata cache, what reads a directory and resolves its names, the entries of
// objects and the reply. Each stub is the contract of the function that it is
// linked over, for the directory of listing_ghost.h, and fails if that says so.
#include <asm-generic/errno.h>
#include <sys/stat.h>
#include <sys/types.h>

#include <cerrno>
#include <cstddef>
#include <cstdint>
#include <initializer_list>
#include <iterator>
#include <optional>
#include <span>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

#include "absl/algorithm/container.h"
#include "absl/base/nullability.h"
#include "absl/status/status.h"
#include "absl/status/statusor.h"
#include "bedrock/status.h"
#include "dcfs/backing.h"
#include "dcfs/context.h"
#include "dcfs/fuse_request.h"
#include "dcfs/interruption_point.h"
#include "dcfs/metadata_cache.h"
#include "dcfs/open_files.h"
#include "fusewire/fuse_wire.h"
#include "tools/parser_proof/io_ghost.h"
#include "tools/parser_proof/listing_ghost.h"

namespace dcfs {

ListingGhost g_listing;

namespace {

absl::Status Failed(absl::Status status) {
  g_listing.error = StatusToErrno(status);
  return status;
}
absl::Status Gone() { return ErrnoToStatus(ESTALE, ""); }

absl::Status StatusOf(Failure failure) {
  if (failure == Failure::kCache) {
    int code = static_cast<int>(Any32("database-code"));
    Assume(code > 0 &&
           code <= static_cast<int>(absl::StatusCode::kUnauthenticated));
    // (NotFound is a row that is not there.)
    Assume(code != static_cast<int>(absl::StatusCode::kNotFound));
    return {static_cast<absl::StatusCode>(code), ""};
  }
  if (failure == Failure::kCacheErrno) {
    return ProducedErrnoToStatus(Either("no-memory") ? ENOMEM : EIO, "");
  }
  if (failure == Failure::kInterrupt) return ErrnoToStatus(EINTR, "");
  if (failure == Failure::kGone) return Gone();
  absl::Status status = AnyErrno();
  int error = StatusToErrno(status);
  Assume(error != EINTR && error != ESTALE);
  Assume(ProducedByDcfs(status) == (failure == Failure::kOwn));
  return status;
}

// Whether this call fails, which can only in one of `ways`.
bool Fails(std::initializer_list<Failure> ways) {
  Failure way = g_listing.failure == Failure::kCacheErrno ? Failure::kCache
                                                          : g_listing.failure;
  if (!absl::c_linear_search(ways, way)) return false;
  ++g_listing.calls;
  if (g_listing.calls != g_listing.failing_call) return false;
  g_listing.failed = true;
  if (g_listing.after == After::kDirectoryGone) {
    g_listing.db.has_directory = false;
  }
  return true;
}
absl::Status AsItFails(std::initializer_list<Failure> ways) {
  if (!Fails(ways)) return absl::OkStatus();
  return Failed(StatusOf(g_listing.failure));
}
absl::Status OfTheCache() { return AsItFails({Failure::kCache}); }

bool HasRow(InodeId id) {
  return id != g_listing.gone &&
         (id != g_listing.directory || g_listing.db.has_directory);
}
int64_t RowOf(size_t name) { return static_cast<int64_t>(name) + 1; }
InodeId ChildOf(size_t name) {
  return kFirstListedChild + static_cast<InodeId>(name);
}
uint64_t NumberOf(InodeId id) {
  return static_cast<uint64_t>(id) + kNumbersFrom;
}

bool IsProbed(NameRow row, ListingOf of) {
  return row == NameRow::kUnknown ||
         (row == NameRow::kListed && of == ListingOf::kObjects);
}

void ChecksTheDirectory(InodeId dir) {
  Check(dir == g_listing.directory, "another-directory");
}

// The root is its own parent.
InodeId UpOf(InodeId dir) { return dir == kRootInode ? kRootInode : kListedUp; }

// An object is read: none may be, once a read for this open has failed.
void ReadsAnObject() {
  g_listing.read_after_failure |=
      (g_listing.failed && g_listing.failure == Failure::kBacking) ||
      (g_listing.open != nullptr && g_listing.open->read_failed);
}

// A call of `id`'s own, which may find it gone.
absl::Status OfTheObject(InodeId id, bool has_entries) {
  bool failed_before = g_listing.failed;
  ReadsAnObject();
  // (A call of the backing's may give EINTR itself, before the first entry
  // too.)
  absl::Status failed =
      AsItFails({Failure::kCache, Failure::kBacking, Failure::kOwn,
                 Failure::kGone, Failure::kInterrupt});
  if (failed.ok() || failed_before) return failed;
  if (g_listing.failure == Failure::kInterrupt) {
    g_listing.interrupted_with_entries = has_entries;
  }
  if (g_listing.after == After::kNameGone ||
      g_listing.after == After::kReplaced) {
    g_listing.gone = id;
    for (size_t name = 0; name < kListedNames; ++name) {
      if (id != ChildOf(name)) continue;
      g_listing.name_was_gone = true;
      g_listing.there[name] = g_listing.after == After::kReplaced;
      g_listing.db.rows[name] = NameRow::kUnknown;
    }
  }
  return failed;
}

CachedAttr AttrOf(InodeId id) {
  CachedAttr attr{};
  attr.backing_ino = NumberOf(id);
  attr.st.st_ino = NumberOf(id);
  attr.st.st_mode = id < kFirstListedChild ? S_IFDIR : S_IFREG;
  attr.valid = id < kFirstListedChild && g_listing.db.knows_directories;
  return attr;
}

EntryReply EntryOf(InodeId id) {
  EntryReply entry{};
  entry.nodeid = static_cast<uint64_t>(id);
  for (size_t name = 0; name < kListedNames; ++name) {
    g_listing.made[name] |= id == ChildOf(name);
  }
  entry.attr.st_ino = NumberOf(id);
  entry.attr.st_mode = AttrOf(id).st.st_mode;
  return entry;
}

// Reads `name` as the directory's own listing has it.
void ReadName(size_t name) {
  NameRow &row = g_listing.db.rows[name];
  if (row == NameRow::kNone && g_listing.there[name]) row = NameRow::kListed;
  bool known = row == NameRow::kKnown || row == NameRow::kKnownWell ||
               row == NameRow::kListed;
  if (known && !g_listing.there[name]) row = NameRow::kUnknown;
}

// An interruption point, which only a reply with an entry has.
absl::Status Interrupted(bool has_entry) {
  if (!has_entry) return absl::OkStatus();
  absl::Status stopped = AsItFails({Failure::kInterrupt});
  g_listing.interrupted_with_entries |= !stopped.ok();
  return stopped;
}

// The look at the directory before its names: it finds what changed behind
// dcfs. Whether it changes again meanwhile, so that nothing can be recorded.
bool FindsTheDirectoryChanged() {
  if (g_listing.changed_behind) {
    g_listing.changed_behind = false;
    g_listing.db.complete = false;
    ++g_listing.db.epoch;
  }
  if (!g_listing.changes_meanwhile) return false;
  g_listing.failed = true;
  g_listing.error = EAGAIN;
  return true;
}

// The reading of the names alone.
absl::Status FailsToRead() {
  if (g_listing.failed && g_listing.after == After::kUnreadable) {
    return Failed(StatusOf(Failure::kBacking));
  }
  return AsItFails({Failure::kCache, Failure::kBacking, Failure::kOwn,
                    Failure::kInterrupt, Failure::kGone});
}
// Whether it ends with an error after the first name. One of two names always
// does: the stand-in of absl's hash table holds one entry.
bool IsCutShort() {
  return g_listing.after == After::kCutShort ||
         g_listing.after == After::kCutBeforeDots ||
         (g_listing.there[0] && g_listing.there[1]);
}
void EndsBeforeDots(DirectoryReading &reading, absl::Status end) {
  g_listing.dots_unread = true;
  g_listing.read_error = StatusToErrno(end);
  reading.dot_dot = std::nullopt;
  reading.end = std::move(end);
}

// Once, as each reading has one beginning.
void IsReadAnewMeanwhile() {
  if (!g_listing.read_anew_meanwhile) return;
  g_listing.read_anew_meanwhile = false;
  for (NameRow &row : g_listing.db.rows) {
    if (row != NameRow::kNone) row = NameRow::kUnknown;
  }
}

LookupResult LookAt(size_t name, bool records) {
  LookupResult found;
  bool there = g_listing.there[name];
  if (records && (there || !g_listing.keeps_gone_unknown)) {
    g_listing.db.rows[name] = there ? NameRow::kKnown : NameRow::kNone;
  }
  found.kind =
      there ? LookupResult::Kind::kFound : LookupResult::Kind::kNegative;
  if (!there) return found;
  found.id = ChildOf(name);
  if (g_listing.gone == found.id) g_listing.gone = 0;
  return found;
}

}  // namespace

// NOLINTBEGIN(misc-use-internal-linkage): dcfs's own names.

absl::Status AskAgainForNamesOfClient(Context &, InodeId dir) {
  ChecksTheDirectory(dir);
  return OfTheCache();
}

absl::StatusOr<ListingState> GetListingState(Context &, InodeId dir,
                                             int64_t cursor, ListingOf of) {
  ChecksTheDirectory(dir);
  if (absl::Status failed = OfTheCache(); !failed.ok()) return failed;
  ListingState state = {.complete = g_listing.db.complete,
                        .first_unknown = std::nullopt};
  for (size_t name = 0; name < kListedNames; ++name) {
    if (RowOf(name) > cursor && !state.first_unknown.has_value() &&
        IsProbed(g_listing.db.rows[name], of)) {
      state.first_unknown = RowOf(name);
    }
  }
  return state;
}

absl::StatusOr<std::optional<int64_t>> ReadingWaits(Context &, InodeId dir) {
  ChecksTheDirectory(dir);
  if (absl::Status failed = OfTheCache(); !failed.ok()) return failed;
  if (g_listing.waits) return std::optional<int64_t>(g_listing.db.epoch);
  return std::optional<int64_t>();
}
absl::StatusOr<int64_t> DirEpoch(Context &, InodeId dir) {
  ChecksTheDirectory(dir);
  if (absl::Status failed = OfTheCache(); !failed.ok()) return failed;
  return g_listing.db.epoch;
}

absl::StatusOr<bool> ListUntilComplete(Context &, Request &, InodeId dir) {
  ChecksTheDirectory(dir);
  absl::Status failed =
      AsItFails({Failure::kCache, Failure::kBacking, Failure::kOwn,
                 Failure::kInterrupt, Failure::kGone});
  if (!failed.ok()) return failed;
  for (size_t name = 0; name < kListedNames; ++name) {
    bool is_new = g_listing.db.rows[name] == NameRow::kNone;
    ReadName(name);
    if (g_listing.in_parts && is_new && name + 1 < kListedNames) return false;
  }
  g_listing.db.complete = true;
  return true;
}

absl::Status ListEntries(Context &, InodeId dir, int64_t cursor, ListingOf of,
                         ListNamesCallback cb, int64_t) {
  ChecksTheDirectory(dir);
  if (absl::Status failed = OfTheCache(); !failed.ok()) return failed;
  for (size_t name = 0; name < kListedNames; ++name) {
    NameRow row = g_listing.db.rows[name];
    if (RowOf(name) <= cursor || row == NameRow::kNone || IsProbed(row, of)) {
      continue;
    }
    bool listed = row == NameRow::kListed;
    CachedAttr attr = AttrOf(ChildOf(name));
    attr.valid = true;
    ListedAs as = {.ino = NumberOf(ChildOf(name)), .type = S_IFREG};
    absl::StatusOr<bool> more = cb(
        kNamesThere[name], listed ? 0 : ChildOf(name), RowOf(name),
        row == NameRow::kKnownWell ? &attr : nullptr, listed ? &as : nullptr);
    if (!more.ok()) return more.status();
    if (!*more) break;
  }
  return absl::OkStatus();
}

absl::StatusOr<std::vector<UnknownRow>> ListUnknownRows(Context &, InodeId dir,
                                                        int64_t cursor,
                                                        int64_t limit,
                                                        ListingOf of) {
  ChecksTheDirectory(dir);
  if (absl::Status failed = OfTheCache(); !failed.ok()) return failed;
  std::vector<UnknownRow> unknown;
  for (size_t name = 0; name < kListedNames; ++name) {
    if (RowOf(name) > cursor && IsProbed(g_listing.db.rows[name], of) &&
        std::ssize(unknown) < limit) {
      unknown.push_back(
          {.cursor = RowOf(name), .name = std::string(kNamesThere[name])});
    }
  }
  return unknown;
}

absl::StatusOr<ResolvedNames> ResolveNames(Context &, Request &, InodeId parent,
                                           std::span<const std::string> names,
                                           bool has_entry) {
  ChecksTheDirectory(parent);
  ReadsAnObject();
  if (absl::Status stopped = Interrupted(has_entry); !stopped.ok()) {
    return ResolvedNames{.stopped = std::move(stopped)};
  }
  // (An EINTR of the backing's own here is told, whatever the reply has.)
  absl::Status unopened =
      AsItFails({Failure::kCache, Failure::kBacking, Failure::kOwn,
                 Failure::kGone, Failure::kInterrupt});
  if (!unopened.ok()) return unopened;
  ResolvedNames resolved;
  resolved.changed = FindsTheDirectoryChanged();
  IsReadAnewMeanwhile();
  for (const std::string &wanted : names) {
    // (An interruption point, or an EINTR of the backing's own.)
    resolved.stopped =
        AsItFails({Failure::kCache, Failure::kBacking, Failure::kOwn,
                   Failure::kGone, Failure::kInterrupt});
    if (!resolved.stopped.ok()) {
      g_listing.interrupted_with_entries |=
          has_entry && g_listing.failure == Failure::kInterrupt;
      break;
    }
    size_t name = wanted == kNamesThere[0] ? 0 : 1;
    has_entry |= g_listing.there[name];
    resolved.results.push_back(LookAt(name, /*records=*/!resolved.changed));
  }
  return resolved;
}

absl::StatusOr<CachedAttr> GetAttr(Context &, InodeId id) {
  if (!HasRow(id)) {
    return absl::Status(absl::StatusCode::kNotFound, "");
  }
  if (absl::Status failed = OfTheCache(); !failed.ok()) return failed;
  return AttrOf(id);
}

absl::StatusOr<DirectoryReading> ReadNamesAlone(Context &, Request &,
                                                InodeId dir, int64_t) {
  ChecksTheDirectory(dir);
  g_listing.read_alone = true;
  g_listing.read = {};
  g_listing.read_error = 0;
  g_listing.dots_unread = false;
  DirectoryReading reading;
  absl::Status failed = FailsToRead();
  if (!failed.ok()) {
    if (!IsReadFailure(failed) || !HasRow(dir)) return failed;
    EndsBeforeDots(reading, std::move(failed));
    return reading;
  }
  reading.dot_dot = NumberOf(UpOf(dir));
  for (size_t name = 0; name < kListedNames; ++name) {
    if (!g_listing.there[name]) continue;
    if (g_listing.db.rows[name] == NameRow::kNone) {
      g_listing.db.rows[name] = NameRow::kUnknown;
    }
    if (IsCutShort() && name > 0) continue;
    g_listing.read[name] = true;
    BackingDirent dirent;
    dirent.name = std::string(kNamesThere[name]);
    dirent.ino = NumberOf(ChildOf(name));
    dirent.type = S_IFREG;
    reading.names.emplace(std::string(kNamesThere[name]), std::move(dirent));
  }
  if (!IsCutShort()) return reading;
  absl::Status end = StatusOf(Failure::kBacking);
  if (g_listing.after == After::kCutBeforeDots) {
    EndsBeforeDots(reading, std::move(end));
    return reading;
  }
  g_listing.read_error = StatusToErrno(end);
  reading.end = std::move(end);
  return reading;
}

absl::StatusOr<std::optional<InodeId>> CachedParentOf(Context &, InodeId dir) {
  ChecksTheDirectory(dir);
  if (absl::Status failed = OfTheCache(); !failed.ok()) return failed;
  if (!g_listing.has_parent) return std::optional<InodeId>();
  return std::optional<InodeId>(UpOf(dir));
}
absl::StatusOr<InodeId> ParentOf(Context &, Request &, InodeId dir,
                                 std::optional<InterruptionPoint> point) {
  ChecksTheDirectory(dir);
  absl::Status failed = OfTheObject(dir, point.has_value());
  if (!failed.ok()) return failed;
  return UpOf(dir);
}

absl::Status NoteInRoot(Context &, std::string_view, InodeId) {
  return OfTheCache();
}
bool MayHaveNameOfClient(const Context &, std::string_view) { return false; }
bool IsNeverRecorded(const Context &, InodeId) { return false; }
bool MayWarnUnread(Context &) { return false; }

namespace {
// One whose attributes the row has: nothing is read (FreshAttr).
absl::StatusOr<EntryReply> KnownEntry(InodeId id,
                                      std::initializer_list<Failure> ways) {
  absl::Status failed = AsItFails(ways);
  if (!failed.ok()) return failed;
  return EntryOf(id);
}
}  // namespace

absl::StatusOr<EntryReply>
EntryFor(void *absl_nonnull, Request &, InodeId id, std::optional<InterruptionPoint> point) __asm__(
    "_ZN4dcfs10DirCacheFS8EntryForERNS_7RequestElNSt3__18optionalINS_17Inter"
    "ruptionPointEEE");
absl::StatusOr<EntryReply> EntryFor(void *absl_nonnull, Request &, InodeId id,
                                    std::optional<InterruptionPoint> point) {
  // (It reads the row.)
  if (AttrOf(id).valid) {
    return KnownEntry(id, {Failure::kCache, Failure::kOwn});
  }
  absl::Status failed = OfTheObject(id, point.has_value());
  if (!failed.ok()) return failed;
  return EntryOf(id);
}
absl::StatusOr<EntryReply>
EntryForAttr(void *absl_nonnull, Request &, InodeId id, CachedAttr attr, std::optional<InterruptionPoint> point) __asm__(
    "_ZN4dcfs10DirCacheFS12EntryForAttrERNS_7RequestElNS_10CachedAttrENSt3__"
    "18optionalINS_17InterruptionPointEEE");
absl::StatusOr<EntryReply> EntryForAttr(void *absl_nonnull, Request &,
                                        InodeId id, CachedAttr attr,
                                        std::optional<InterruptionPoint>) {
  Check(attr.valid && attr.backing_ino == NumberOf(id), "another-row");
  return KnownEntry(id, {Failure::kOwn});
}

bool Searches(void *absl_nonnull, Request &, InodeId dir) __asm__(
    "_ZN4dcfs10DirCacheFS21KernelSearchesRightlyERNS_7RequestEl");
bool Searches(void *absl_nonnull, Request &, InodeId dir) {
  ChecksTheDirectory(dir);
  return true;
}
void Stamp(void *absl_nonnull, Request &, InodeId dir, uint64_t, uint32_t) __asm__(
    "_ZN4dcfs10DirCacheFS12StampListingERNS_7Reques"
    "tElmj");
void Stamp(void *absl_nonnull, Request &, InodeId dir, uint64_t,
           uint32_t flags) {
  Check(flags == g_listing.flags, "another-flags");
  ChecksTheDirectory(dir);
  ++g_listing.stamped;
}
void Count(void *absl_nonnull,
           InodeId) __asm__("_ZN4dcfs10DirCacheFS11CountLookupEl");
void Count(void *absl_nonnull, InodeId) {
  Check(g_listing.replies == 1 && !g_listing.reply_failed,
        "counts-what-was-not-told");
  ++g_listing.counted;
}
bool Settle(void *absl_nonnull, Request &) __asm__(
    "_ZN4dcfs10DirCacheFS16SettleReinstatedERNS_7RequestE");
bool Settle(void *absl_nonnull, Request &) {
  return Either("reinstated-row-read");
}
void Settle(void *absl_nonnull,
            InodeId) __asm__("_ZN4dcfs10DirCacheFS17SettlePlaceholderEl");
void Settle(void *absl_nonnull, InodeId) {}
void Note(void *absl_nonnull, InodeId, uint32_t, uint64_t) __asm__(
    "_ZN4dcfs10DirCacheFS12NoteLifetimeElNS_12LifetimeStepEm");
void Note(void *absl_nonnull, InodeId, uint32_t, uint64_t) {}
// NOLINTEND(misc-use-internal-linkage)

namespace {
// An entry of the reply, as the kernel gets it.
struct Shown {
  std::string_view name;
  uint64_t number;
  mode_t mode;
  off_t next;
};

// TODO(F3290): a parent that the cache does not know has the number 0 in the
// reply in which the directory's own attributes could not be read.
bool IsUnknown(InodeId id, uint64_t number) {
  const OpenDirectory *open = g_listing.open;
  return id == kListedUp && !g_listing.has_parent && number == 0 &&
         open != nullptr && open->read_failed && !open->reading.has_value();
}

void GivenDot(const Shown &shown, InodeId id, bool &given, off_t next) {
  Check(!g_listing.dots_unread, "a-dot-made-up");
  Check(shown.number == NumberOf(id) || IsUnknown(id, shown.number),
        "another-number");
  Check(S_ISDIR(shown.mode), "another-type");
  Check(shown.next == next, "another-offset");
  Check(!given, "a-name-twice");
  given = true;
}
void Given(const Shown &shown) {
  if (shown.name == ".") {
    GivenDot(shown, g_listing.directory, g_listing.dot, 1);
    return;
  }
  if (shown.name == "..") {
    GivenDot(shown, UpOf(g_listing.directory), g_listing.dot_dot, 2);
    return;
  }
  size_t i = shown.name == kNamesThere[0] ? 0 : 1;
  Check(shown.name == kNamesThere[i], "another-name");
  Check(g_listing.may_be_given[i], "a-name-made-up");
  Check(shown.number == NumberOf(ChildOf(i)), "another-number");
  Check(S_ISREG(shown.mode), "another-type");
  // (Its row's number, behind the two dots'.)
  Check(shown.next == RowOf(i) + 2, "another-offset");
  Check(!g_listing.given[i], "a-name-twice");
  if (i == 0 && g_listing.given[1]) g_listing.out_of_order = true;
  g_listing.given[i] = true;
}
absl::Status Reply(size_t size, size_t used) {
  Check(size == g_listing.room, "another-room");
  Check(used <= size, "too-long");
  Check(g_listing.replies == 0, "a-second-reply");
  ++g_listing.replies;
  absl::Status failed = AsItFails({Failure::kOwn});
  g_listing.reply_failed = !failed.ok();
  return failed;
}
}  // namespace

// NOLINTBEGIN(readability-convert-member-functions-to-static): each class is
// dcfs's own, whose member it is.
OpenDirectory *absl_nullable OpenFiles::DirectoryOf(uint64_t) {
  return g_listing.open;
}
absl::Status FuseRequest::ReplyDirs(std::span<FuseDirEntry> entries,
                                    size_t size) {
  for (const FuseDirEntry &entry : entries) {
    Given({.name = entry.name,
           .number = entry.stbuf.st_ino,
           .mode = entry.stbuf.st_mode,
           .next = entry.off});
  }
  return Reply(size, entries.size() * kShortEntry);
}
absl::Status FuseRequest::ReplyDirsPlus(std::span<FuseDirEntryPlus> entries,
                                        size_t size) {
  for (const FuseDirEntryPlus &entry : entries) {
    Given({.name = entry.name,
           .number = entry.entry.attr.st_ino,
           .mode = entry.entry.attr.st_mode,
           .next = entry.off});
    if (entry.name == "." || entry.name == ".." || entry.entry.nodeid == 0) {
      continue;
    }
    size_t i = entry.name == kNamesThere[0] ? 0 : 1;
    Check(std::cmp_equal(entry.entry.nodeid, ChildOf(i)), "another-object");
    Check(g_listing.made[i], "an-object-that-was-not-read");
    ++g_listing.entries;
  }
  return Reply(size, entries.size() * kShortEntryPlus);
}
// NOLINTEND(readability-convert-member-functions-to-static)

}  // namespace dcfs
