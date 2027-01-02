// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
// The edge of dcfs for the proof of a start's probe and re-read
// (harness_probe.cc): StartRun, which has a proof of its own
// (harness_start_run.cc), the metadata cache and the backing filesystem. Each
// stub is the contract of the function it is linked over: any answer that it
// may give, failures included, and its change of the ghost (probe_ghost.h).
#include <linux/stat.h>
#include <sys/statvfs.h>

#include <cstddef>
#include <cstdint>
#include <memory>
#include <optional>
#include <span>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

#include "absl/base/nullability.h"
#include "absl/functional/function_ref.h"
#include "absl/status/status.h"
#include "absl/status/statusor.h"
#include "absl/time/time.h"
#include "bedrock/clock_reading.h"
#include "bedrock/fd.h"
#include "bedrock/file_clock.h"
#include "bedrock/proof/crucible.h"
#include "bedrock/span_of.h"
#include "bedrock/sqlite.h"
#include "dcfs/backing.h"
#include "dcfs/backing_filesystem.h"
#include "dcfs/context.h"
#include "dcfs/file_handle.h"
#include "dcfs/metadata_cache.h"
#include "tools/parser_proof/io_ghost.h"
#include "tools/parser_proof/proof_only/probe_ghost.h"
#include "tools/parser_proof/proof_only/raw_answer.h"

namespace dcfs {

ProbeGhost g_probe;

size_t ProbeIndex(InodeId id) {
  Check(id == kProbeIds[0] || id == kProbeIds[1], "another-inode");
  return id == kProbeIds[0] ? 0 : 1;
}

bool IsMutated(Owed owed) {
  return owed == Owed::kMutated || owed == Owed::kListed;
}
bool IsProbed(const ProbeShape &shape) { return IsMutated(shape.owed); }
bool IsStale(const ProbeShape &shape) {
  return shape.reached == Reached::kNothing ||
         shape.reached == Reached::kNothingNoRow;
}

bool MayBeThere(const ProbeShape &shape) {
  return shape.reached != Reached::kGone && shape.reached != Reached::kAnother;
}

namespace {

using Statements = absl::FunctionRef<absl::Status()>;

absl::Status NoRow() { return {absl::StatusCode::kNotFound, ""}; }

void CheckMayRun() { Check(!g_probe.ended, "statement-after-the-end"); }

// A statement fails alone, or ends the transaction that it is in.
absl::Status FailedStatement() {
  if (g_probe.transactions > 0 && Either("ends-the-transaction")) {
    g_probe.ended = true;
  }
  return AnyDatabaseError();
}

uintptr_t ReadStatus(const void *absl_nonnull name) {
  CheckMayRun();
  return Inlined(Either(name) ? FailedStatement() : absl::OkStatus());
}

// The status of a read of which it is fixed whether it fails.
uintptr_t AnswerUnless(bool fails) {
  CheckMayRun();
  return Inlined(fails ? AnyDatabaseError() : absl::OkStatus());
}

ProbeRow &RowOf(InodeId id) { return g_probe.db.rows[ProbeIndex(id)]; }
const ProbeShape &ShapeOf(InodeId id) { return g_probe.shapes[ProbeIndex(id)]; }
ProbeAsked &AskedOf(InodeId id) { return g_probe.asked[ProbeIndex(id)]; }

// The source's mount fd is InitRoot's to keep: before it no handle opens.
void CheckMayAskTheBacking() {
  Check(g_probe.has_root, "asked-before-the-root");
  Check(g_probe.transactions == 0, "asked-in-a-transaction");
  g_probe.backing_asked = true;
}

// Every row of the harness is one of a run that rereads.
void CheckRereading(const Context &ctx) {
  Check(ctx.rereading, "not-said-to-be-rereading");
}

// The row goes with the cascade; its dirty row stays.
void DeleteRow(InodeId id) {
  Check(!MayBeThere(ShapeOf(id)), "row-gone-of-a-live-object");
  RowOf(id) = {.there = false};
}

}  // namespace

// NOLINTBEGIN(misc-use-internal-linkage): the linker resolves the names that
// are given by `__asm__`.

absl::Status
AnyTransaction(sqlite3::Connection &, Statements, sqlite3::Durability) __asm__(
    "_ZN7bedrock7sqlite310Connection11TransactionEN4absl12lts_2026081711"
    "FunctionRefIFNS3_6StatusEvEEENS0_10DurabilityE");
absl::Status AnyTransaction(sqlite3::Connection &, Statements body,
                            sqlite3::Durability) {
  CheckMayRun();
  if (Either("begin")) return AnyDatabaseError();
  ProbeDatabase before = g_probe.db;
  ++g_probe.transactions;
  absl::Status status = body();
  --g_probe.transactions;
  if (g_probe.ended) Check(!status.ok(), "ended-but-ok");
  if (g_probe.transactions == 0) g_probe.ended = false;
  if (!status.ok()) {
    g_probe.db = before;
    return status;
  }
  if (Either("commit")) {
    g_probe.db = before;
    return AnyDatabaseError();
  }
  return absl::OkStatus();
}

int GuardAcquire(const uint8_t *absl_nonnull guard) __asm__(
    "__cxa_guard_acquire");
int GuardAcquire(const uint8_t *absl_nonnull guard) {
  return *guard == 0 ? 1 : 0;
}
void GuardRelease(uint8_t *absl_nonnull guard) __asm__("__cxa_guard_release");
void GuardRelease(uint8_t *absl_nonnull guard) { *guard = 1; }

Raw<FileDescriptor> Duplicate(const FileDescriptor &) __asm__(
    "_ZN7bedrock8syscalls3dupERKNS_14FileDescriptorE");
Raw<FileDescriptor> Duplicate(const FileDescriptor &) {
  return {ReadStatus("dup"), FileDescriptor()};
}

}  // namespace dcfs

namespace bedrock {

// When a call of the backing filesystem was made: nothing here goes by it.
ClockReading FileClockNow() { return absl::UnixEpoch(); }

}  // namespace bedrock

namespace dcfs {

Raw<struct statvfs> SourceStatvfs(const FileDescriptor &) __asm__(
    "_ZN7bedrock15BackingFstatvfsERKNS_14FileDescriptorE");
Raw<struct statvfs> SourceStatvfs(const FileDescriptor &) {
  struct statvfs vfs = {};
  vfs.f_flag = g_probe.read_only ? ST_RDONLY : 0;
  return {ReadStatus("fstatvfs"), vfs};
}

// What the proof of StartRun shows: the rows it forgot are in its lists, each
// once and in inode order, and unknown, and so are the names.
Raw<RowsToRecover>
Started(Context &ctx, Request &, std::string_view, uint64_t, bool) __asm__(
    "_ZN4dcfs8StartRunERNS_7ContextERNS_7RequestENSt3__117basic_string_vi"
    "ewIcNS4_11char_traitsIcEEEEmb");
Raw<RowsToRecover> Started(Context &ctx, Request &, std::string_view, uint64_t,
                           bool) {
  Check(ctx.source_read_only_at_start == g_probe.read_only,
        "read-only-not-known");
  RowsToRecover rows;
  for (size_t i = 0; i < kProbeRows; ++i) {
    const ProbeShape &shape = g_probe.shapes[i];
    InodeId id = kProbeIds[i];
    if (shape.owed == Owed::kMutated) rows.mutated.push_back(id);
    if (shape.owed == Owed::kListed) {
      rows.mutated.push_back(id);
      rows.listed.push_back(id);
    }
    if (shape.owed == Owed::kAccessed) rows.accessed.push_back(id);
    if (shape.dead_held) ctx.dead_held.insert(id);
  }
  if (g_probe.db.lost_name) rows.names[kRootInode].emplace_back("n");
  rows.last_run_died = g_probe.last_run_died;
  g_probe.started = true;
  return {ReadStatus("start"), std::move(rows)};
}

absl::Status KeepRoot(Context &ctx, Request &, FileDescriptor) __asm__(
    "_ZN4dcfs8InitRootERNS_7ContextERNS_7RequestEN7bedrock14"
    "FileDescriptorE");
absl::Status KeepRoot(Context &ctx, Request &, FileDescriptor) {
  Check(g_probe.started, "root-before-the-start");
  if (Either("init-root")) return AnyErrno();
  ctx.filesystem.sync_scheme =
      g_probe.each_object ? SyncScheme::kEachObject : SyncScheme::kOneCommit;
  g_probe.has_root = true;
  return absl::OkStatus();
}

// absl::StatusOr<CachedAttr>.
// NOLINTNEXTLINE(cppcoreguidelines-pro-type-member-init): AnyAttr sets it.
struct RawAttr {
  uintptr_t status;
  CachedAttr value;
};
RawAttr AnyAttr(Context &,
                InodeId id) __asm__("_ZN4dcfs7GetAttrERNS_7ContextEl");
RawAttr AnyAttr(Context &, InodeId id) {
  RawAttr raw;
  // Any value, the padding too: a load of the time's second half takes some.
  CrucibleHavocMemory(&raw, sizeof(raw));
  if (id == kRootInode) {  // of the lost name, and always there, if unreadable
    std::construct_at(&raw.value.btime, absl::UnixEpoch());
    std::construct_at(&raw.value.times, StatxTimeSet{});
    raw.status = ReadStatus("root-getattr");
    return raw;
  }
  // What the probe reads fails as the shape says. Before it the row is read for
  // the order in which the disk is asked, by which nothing is decided.
  int reads = AskedOf(id).row_reads++;
  const ProbeShape &shape = ShapeOf(id);
  if (reads == 0) {
    Check(!g_probe.backing_asked, "ordered-too-late");
    raw.status = AnswerUnless(shape.reached == Reached::kNoRow);
  } else if (reads == 1 && IsProbed(shape)) {
    raw.status = AnswerUnless(shape.reached == Reached::kNoRow);
  } else if (reads == 2 && IsStale(shape)) {
    raw.status = AnswerUnless(shape.reached == Reached::kNothingNoRow);
  } else {
    raw.status = ReadStatus("getattr");
  }
  std::construct_at(&raw.value.btime, absl::UnixEpoch());
  std::construct_at(&raw.value.times, StatxTimeSet{});
  raw.value.valid = RowOf(id).attrs_known;
  // The later row's object is first on the disk.
  raw.value.backing_ino = kProbeRows - ProbeIndex(id);
  if (!RowOf(id).there) raw.status = Inlined(NoRow());
  return raw;
}

Raw<std::optional<uint64_t>> LinksByHandle(
    Context &ctx, Request &,
    InodeId id) __asm__("_ZN4dcfs12BackingNlinkERNS_7ContextERNS_7RequestEl");
Raw<std::optional<uint64_t>> LinksByHandle(Context &, Request &, InodeId id) {
  CheckMayAskTheBacking();
  switch (ShapeOf(id).reached) {
    case Reached::kObject:
      AskedOf(id).found = true;
      return {Inlined(0), uint64_t{1} + Any32("more-links")};
    case Reached::kGone:
      return {Inlined(0), 0};
    case Reached::kAnother:
      // VerifyBackingIdentity: the row goes, or that fails.
      if (Either("other-not-forgotten")) {
        AskedOf(id).row_stuck = true;
        return {Inlined(AnyDatabaseError()), std::nullopt};
      }
      DeleteRow(id);
      return {Inlined(0), std::nullopt};
    case Reached::kNothing:
    case Reached::kNothingNoRow:
      return {Inlined(0), std::nullopt};
    case Reached::kFailure:
    case Reached::kNoRow:
      break;
  }
  return {Inlined(AnyErrno()), std::nullopt};
}

Raw<bool> AnyChildrenComplete(Context &, InodeId dir) __asm__(
    "_ZN4dcfs16ChildrenCompleteERNS_7ContextEl");
Raw<bool> AnyChildrenComplete(Context &, InodeId dir) {
  uintptr_t status = ReadStatus("children");
  if (dir == kRootInode) {
    if (status != Inlined(0)) g_probe.db.lost_name_doubted = true;
    return {status, g_probe.db.lost_name_listed};
  }
  if (!RowOf(dir).there) status = Inlined(NoRow());
  if (status != Inlined(0)) AskedOf(dir).listing = true;
  return {status, RowOf(dir).listing_whole};
}
Raw<bool> AnyDirComplete(Context &, InodeId dir) __asm__(
    "_ZN4dcfs13IsDirCompleteERNS_7ContextEl");
Raw<bool> AnyDirComplete(Context &, InodeId dir) {
  return {ReadStatus("complete"), RowOf(dir).listing_whole};
}

Raw<std::optional<std::vector<std::string>>> AnyXattrs(
    Context &, InodeId id) __asm__("_ZN4dcfs10ListXattrsERNS_7ContextEl");
Raw<std::optional<std::vector<std::string>>> AnyXattrs(Context &, InodeId id) {
  uintptr_t status = ReadStatus("list-xattrs");
  if (!RowOf(id).there) status = Inlined(NoRow());
  std::optional<std::vector<std::string>> names;
  if (RowOf(id).xattrs_known) names.emplace();
  return {status, std::move(names)};
}

// NOLINTEND(misc-use-internal-linkage)

namespace {

// What a read of the object may record of it: its attributes are unknown while
// a program may still store to it (MayStoreUnseen).
void RecordAttrs(InodeId id) {
  RowOf(id).attrs_known = !ShapeOf(id).dead_held && !AskedOf(id).below;
}
void RecordXattrs(InodeId id) {
  RowOf(id).xattrs_known = !ShapeOf(id).dead_held && !AskedOf(id).below;
}
bool IsReached(InodeId id) {
  return RowOf(id).there && ShapeOf(id).reached == Reached::kObject;
}

// The name is known again, and may be one of an object that StartRun forgot:
// what is found of that is recorded too.
void FindTheLostName() {
  g_probe.db.lost_name = false;
  if (!Either("named") || !IsReached(kProbeIds[0])) return;
  RecordAttrs(kProbeIds[0]);
  RecordXattrs(kProbeIds[0]);
}

}  // namespace

absl::Status RefreshAttrs(Context &ctx, Request &, InodeId id,
                          struct statx *absl_nullable) {
  CheckMayAskTheBacking();
  CheckRereading(ctx);
  Check(!ShapeOf(id).dead_held, "read-again-though-held");
  AskedOf(id).attrs = true;
  if (!IsReached(id) || Either("refresh")) return AnyErrno();
  RecordAttrs(id);
  return absl::OkStatus();
}

absl::Status RefreshXattrs(Context &ctx, Request &, InodeId id) {
  CheckMayAskTheBacking();
  CheckRereading(ctx);
  Check(!ShapeOf(id).dead_held, "read-again-though-held");
  AskedOf(id).xattrs = true;
  if (!IsReached(id) || Either("refresh-xattrs")) return AnyErrno();
  RecordXattrs(id);
  return absl::OkStatus();
}

absl::Status LookAtSide(Context &ctx, Request &, InodeId id) {
  CheckMayAskTheBacking();
  CheckRereading(ctx);
  if (id == kRootInode) return absl::OkStatus();  // outside every name
  AskedOf(id).side = true;
  // One that could not be told counts as below, whatever failed.
  bool fails = Either("side");
  AskedOf(id).below = fails || ShapeOf(id).side == Side::kBelow;
  if (AskedOf(id).below) ctx.mountpoints.unsettled.insert(id);
  if (fails) return AnyErrno();
  return absl::OkStatus();
}

// NOLINTBEGIN(misc-use-internal-linkage): the linker resolves these names too.

// absl::StatusOr<Populated>, of an empty listing: nothing reads it. (Not a Raw:
// crux refuses the move of absl's hash table.)
struct RawPopulated {
  explicit RawPopulated(uintptr_t the_status) : status(the_status), value() {}
  RawPopulated(const RawPopulated &) = delete;
  RawPopulated &operator=(const RawPopulated &) = delete;
  RawPopulated(RawPopulated &&) = delete;
  RawPopulated &operator=(RawPopulated &&) = delete;
  ~RawPopulated() {}
  uintptr_t status;
  union {
    Populated value;
  };
};
RawPopulated ListedDirectory(Context &, Request &, InodeId dir) __asm__(
    "_ZN4dcfs17PopulateDirectoryERNS_7ContextERNS_7RequestEl");
RawPopulated ListedDirectory(Context &ctx, Request &, InodeId dir) {
  CheckMayAskTheBacking();
  CheckRereading(ctx);
  Check(AskedOf(dir).side, "listed-before-its-side");
  Check(!AskedOf(dir).below, "listed-though-below");
  AskedOf(dir).listing = true;
  if (IsReached(dir)) RowOf(dir).listing_whole = Either("listed");
  return RawPopulated(ReadStatus("populate"));
}

// std::sort of the rows by their place, for which libc++ forms pointers that
// crux refuses: the same order, by exchanges.
using Placed = std::pair<uint64_t, InodeId>;
void SortPlaced(Placed *absl_nonnull first, Placed *absl_nonnull last, const void *absl_nonnull less, ptrdiff_t depth, bool leftmost) __asm__(
    "_ZNSt3__111__introsortB9nqn230108INS_17_ClassicAlgPolicyERNS_6__lessIvvEE"
    "PNS_4pairImlEELb0EEEvT1_S8_T0_NS_15iterator_traitsIS8_E15difference_"
    "typeEb");
void SortPlaced(Placed *absl_nonnull first, Placed *absl_nonnull last,
                const void *absl_nonnull, ptrdiff_t, bool) {
  std::span<Placed> placed = SpanOf(first, static_cast<size_t>(last - first));
  for (size_t end = placed.size(); end > 1; --end) {
    for (size_t i = 1; i < end; ++i) {
      if (placed[i] < placed[i - 1]) std::swap(placed[i], placed[i - 1]);
    }
  }
}

// NOLINTEND(misc-use-internal-linkage)

// The directory cannot be opened, the name cannot be read, or it is recorded.
absl::StatusOr<ResolvedNames> ResolveNames(Context &ctx, Request &,
                                           InodeId parent,
                                           std::span<const std::string> names,
                                           bool) {
  CheckMayAskTheBacking();
  CheckRereading(ctx);
  Check(parent == kRootInode, "name-of-another-directory");
  Check(g_probe.db.lost_name_listed || g_probe.db.lost_name_doubted,
        "name-of-an-incomplete-listing");
  Check(names.size() == 1 && names[0] == "n", "another-name");
  ResolvedNames resolved;
  if (g_probe.name == LostName::kUnreadable) {
    g_probe.names_unread = true;
    if (Either("directory-not-opened")) return AnyErrno();
    resolved.stopped = AnyErrno();
    return resolved;
  }
  FindTheLostName();
  resolved.results.emplace_back();
  return resolved;
}

// The one name of a directory that is not listed, if the cache had one there.
absl::StatusOr<std::vector<UnknownRow>> ListUnknownRows(Context &, InodeId dir,
                                                        int64_t cursor, int64_t,
                                                        ListingOf) {
  std::vector<UnknownRow> rows;
  if (Either("unknown-rows")) {
    AskedOf(dir).name = true;
    return FailedStatement();
  }
  if (ShapeOf(dir).known_name && cursor == 0) {
    rows.push_back({.cursor = 1, .name = "k"});
  }
  return rows;
}

// NOLINTBEGIN(misc-use-internal-linkage): the linker resolves these names too.

// absl::StatusOr<LookupResult> as it lies in memory (RawAttr).
struct RawLookup {
  uintptr_t status = Inlined(0);
  LookupResult value = {};
};
RawLookup
LookedUpAlone(Context &, Request &, InodeId parent, std::string_view name) __asm__(
    "_ZN4dcfs16LookupOrPopulateERNS_7ContextERNS_7RequestElNSt3__117basic"
    "_string_viewIcNS4_11char_traitsIcEEEE");
RawLookup LookedUpAlone(Context &ctx, Request &, InodeId parent,
                        std::string_view name) {
  CheckMayAskTheBacking();
  CheckRereading(ctx);
  if (parent != kRootInode) {
    Check(name == "k", "another-name");
    Check(AskedOf(parent).side, "name-read-before-its-side");
    Check(!AskedOf(parent).below, "name-read-though-below");
    AskedOf(parent).name = true;
    return {.status = ReadStatus("lookup")};
  }
  Check(name == "n", "another-name");
  if (g_probe.name == LostName::kUnreadable) {
    g_probe.names_unread = true;
    return {.status = Inlined(AnyErrno().raw_code())};
  }
  FindTheLostName();
  return {};
}

// Of a directory where a lookup failed, to tell whether it was that.
Raw<FileDescriptor> OpenedNode(Context &, Request &, InodeId, int) __asm__(
    "_ZN4dcfs8OpenNodeERNS_7ContextERNS_7RequestEli");
Raw<FileDescriptor> OpenedNode(Context &, Request &, InodeId, int) {
  CheckMayAskTheBacking();
  return {ReadStatus("open-node"), FileDescriptor()};
}

// NOLINTEND(misc-use-internal-linkage)

// The names of dcfs.mountpoints have no part here: there are none.
namespace {
absl::Status NoNames() {
  Check(false, "name-of-no-mountpoint");
  return AnyErrno();
}
}  // namespace
absl::StatusOr<LookupResult> CachedLookup(Context &, InodeId,
                                          std::string_view) {
  return NoNames();
}
absl::Status ForgetName(Context &, InodeId, std::string_view) {
  return NoNames();
}
absl::StatusOr<UpsertResult> UpsertInode(Context &, CacheFill,
                                         const FileHandle &,
                                         const struct statx &, uint64_t,
                                         StatOnDisk, Born) {
  return NoNames();
}
absl::Status EnsureDirectory(Context &, InodeId) { return NoNames(); }
absl::StatusOr<std::optional<InodeId>> RowOfBackingObject(
    Context &, const FileHandle &, uint64_t, const struct statx &) {
  return NoNames();
}

absl::Status MarkDirectoriesFailed(Context &) {
  if (Either("mark-directories")) return AnyDatabaseError();
  g_probe.directories_marked = true;
  return absl::OkStatus();
}

absl::Status InvalidateInode(Context &, InodeId id) {
  CheckMayRun();
  if (Either("delete-row")) {
    AskedOf(id).row_stuck = true;
    return FailedStatement();
  }
  if (!RowOf(id).there) return NoRow();
  DeleteRow(id);
  return absl::OkStatus();
}

}  // namespace dcfs
