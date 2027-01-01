// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
// The edge of dcfs for the proof of a whole LOOKUP (harness_lookup.cc): the
// metadata cache, what resolves a name, the server's decision, the entry of the
// object and the reply. Each stub is the contract of the function that it is
// linked over: it checks what it is asked for, fails if the ghost
// (lookup_ghost.h) says so, and else answers of the ghost's objects. That
// EntryFor keeps its contract is proved beside (harness_getattr.cc).
#include <sys/stat.h>
#include <sys/types.h>
#include <unistd.h>

#include <cstdint>
#include <ctime>
#include <optional>
#include <string_view>

#include "absl/base/nullability.h"
#include "absl/status/status.h"
#include "absl/time/time.h"
#include "bedrock/status.h"
#include "dcfs/backing.h"
#include "dcfs/context.h"
#include "dcfs/fuse_request.h"
#include "dcfs/interruption_point.h"
#include "dcfs/metadata_cache.h"
#include "fusewire/fuse_wire.h"
#include "fusewire/proc_dir.h"
#include "tools/parser_proof/cleared.h"
#include "tools/parser_proof/io_ghost.h"
#include "tools/parser_proof/lookup_ghost.h"
#include "tools/parser_proof/proof_only/raw_answer.h"
#include "tools/parser_proof/xattr_context.h"
#include "tools/parser_proof/xattr_request_ghost.h"

namespace dcfs {

LookupGhost g_lookup;

namespace {

bool Fails(LookupStep step) { return g_lookup.failing == step; }

absl::Status Refusal() { return ErrnoToStatus(g_lookup.error, ""); }
absl::Status AnswerOf(LookupStep step) {
  return Fails(step) ? Refusal() : absl::OkStatus();
}
uintptr_t StatusOf(LookupStep step) {
  return Fails(step) ? Inlined(Refusal()) : Inlined(absl::StatusCode::kOk);
}

void AsksForTheName(InodeId directory, std::string_view name) {
  Check(directory == g_lookup.directory && name.data() == g_lookup.name.data(),
        "another-name");
}
void Replies() {
  Check(g_lookup.replies == 0, "a-second-reply");
  ++g_lookup.replies;
}

// The status of a read of a row, of which `failing` says how it fails.
uintptr_t RowStatus(LookupStep failing) {
  if (failing == LookupStep::kNoRow) {
    return Inlined(absl::StatusCode::kNotFound);
  }
  if (failing == LookupStep::kRow) return Inlined(kCannot);
  return Inlined(absl::StatusCode::kOk);
}

absl::Time TimeOf(const struct timespec &time) {
  return absl::FromUnixSeconds(time.tv_sec) + absl::Nanoseconds(time.tv_nsec);
}

// (Cleared first: dcfs copies the padding too, which crux refuses to load as
// long as nothing was stored there.)
CachedAttr TheRow() {
  Storage<CachedAttr> row;
  CachedAttr &attr = *new (Cleared(row.value)) CachedAttr;
  attr.fuse_gen = g_lookup.generation;
  attr.st.st_ino = g_lookup.number;
  attr.st.st_mode = g_lookup.row.st_mode;
  attr.st.st_nlink = g_lookup.row.st_nlink;
  attr.st.st_uid = g_lookup.row.st_uid;
  attr.st.st_gid = g_lookup.row.st_gid;
  attr.st.st_size = g_lookup.row.st_size;
  attr.st.st_blocks = g_lookup.row.st_blocks;
  attr.st.st_blksize = g_lookup.row.st_blksize;
  if (g_lookup.row_times) {
    attr.times = StatxTimeSet{.atime = TimeOf(g_lookup.row.st_atim),
                              .mtime = TimeOf(g_lookup.row.st_mtim),
                              .ctime = TimeOf(g_lookup.row.st_ctim)};
  }
  return attr;
}

EntryReply TheEntry(InodeId id) {
  EntryReply entry{};
  entry.nodeid = static_cast<uint64_t>(id);
  entry.generation = g_lookup.generation;
  entry.attr.st_ino = g_lookup.number;
  entry.attr.st_mode = static_cast<mode_t>(g_lookup.mode);
  entry.entry_timeout = absl::InfiniteDuration();
  entry.attr_timeout = absl::InfiniteDuration();
  return entry;
}

}  // namespace

// NOLINTBEGIN(misc-use-internal-linkage): the linker resolves the names that
// are given by `__asm__`.

using RawAttr = Raw<CachedAttr>;
RawAttr RowOf(Context &, InodeId id) __asm__("_ZN4dcfs7GetAttrERNS_7ContextEl");
RawAttr RowOf(Context &, InodeId id) {
  if (id == g_lookup.directory) {
    LookupStep failing = g_lookup.failing;
    if (g_lookup.absent_row) failing = LookupStep::kNoRow;
    return {RowStatus(failing), CachedAttr{}};
  }
  Check(id == kLookupChild && Fails(LookupStep::kEntry), "row-of-another");
  return {RowStatus(g_lookup.row_failing), TheRow()};
}

using RawSubvolume = Raw<SubvolumeRow>;
RawSubvolume RowOfStub(Context &, InodeId id) __asm__(
    "_ZN4dcfs12GetSubvolumeERNS_7ContextEl");
RawSubvolume RowOfStub(Context &, InodeId id) {
  bool child = id == kLookupChildStub;
  Check(child || id == g_lookup.directory, "row-of-another");
  LookupStep failing = child ? g_lookup.row_failing : g_lookup.failing;
  if (!child && g_lookup.absent_row) failing = LookupStep::kNoRow;
  return {RowStatus(failing),
          SubvolumeRow{.id = id,
                       .parent = child ? g_lookup.directory : kLookupUp,
                       .name = {},
                       .attr = TheRow()}};
}

using RawId = Raw<InodeId>;
RawId UpFromSubvolume(Context &, Request &, InodeId id) __asm__(
    "_ZN4dcfs15SubvolumeParentERNS_7ContextERNS_7RequestEl");
RawId UpFromSubvolume(Context &, Request &, InodeId id) {
  Check(id == g_lookup.directory, "parent-of-another");
  return {StatusOf(LookupStep::kSubvolumeParent), kLookupUp};
}
RawId Up(Context &, Request &, InodeId id, std::optional<InterruptionPoint>) __asm__(
    "_ZN4dcfs8ParentOfERNS_7ContextERNS_7RequestElNSt3__18optional"
    "INS_17InterruptionPointEEE");
RawId Up(Context &, Request &, InodeId id, std::optional<InterruptionPoint>) {
  Check(id == g_lookup.directory, "parent-of-another");
  return {StatusOf(LookupStep::kParent), kLookupUp};
}

using RawResult = Raw<LookupResult>;
RawResult
Resolve(Context &, Request &, InodeId directory, std::string_view name) __asm__(
    "_ZN4dcfs16LookupOrPopulateERNS_7ContextERNS_7RequestElNSt3__117basic"
    "_string_viewIcNS4_11char_traitsIcEEEE");
RawResult Resolve(Context &, Request &, InodeId directory,
                  std::string_view name) {
  AsksForTheName(directory, name);
  bool fails = Fails(LookupStep::kResolve) || g_lookup.unresolved;
  return {fails ? Inlined(Refusal()) : Inlined(absl::StatusCode::kOk),
          g_lookup.found};
}

bool Searches(void *absl_nonnull, Request &, InodeId directory) __asm__(
    "_ZN4dcfs10DirCacheFS21KernelSearchesRightlyERNS_7RequestEl");
bool Searches(void *absl_nonnull, Request &, InodeId directory) {
  Check(directory == g_lookup.directory, "searches-another");
  return g_lookup.searches;
}
absl::Status
AskServer(void *absl_nonnull, Request &, FuseRequest &, InodeId directory, int mode) __asm__(
    "_ZN4dcfs10DirCacheFS11AskAsCallerERNS_7RequestERNS_11"
    "FuseRequestEli");
absl::Status AskServer(void *absl_nonnull, Request &, FuseRequest &,
                       InodeId directory, int mode) {
  Check(directory == g_lookup.directory && mode == X_OK, "asks-another");
  ++g_lookup.asked;
  return AnswerOf(LookupStep::kAsk);
}

using RawEntry = Raw<EntryReply>;
RawEntry
EntryOf(void *absl_nonnull, Request &, InodeId id, std::optional<InterruptionPoint>) __asm__(
    "_ZN4dcfs10DirCacheFS8EntryForERNS_7RequestElNSt3__18optionalINS_17Inter"
    "ruptionPointEEE");
RawEntry EntryOf(void *absl_nonnull, Request &, InodeId id,
                 std::optional<InterruptionPoint>) {
  Check(g_lookup.replies == 0 && g_lookup.entry_of == 0, "a-second-entry");
  g_lookup.entry_of = id;
  return {StatusOf(LookupStep::kEntry), TheEntry(id)};
}
RawEntry EntryOfSubvolume(void *absl_nonnull, Request &, InodeId id) __asm__(
    "_ZN4dcfs10DirCacheFS14SubvolumeEntryERNS_7RequestEl");
RawEntry EntryOfSubvolume(void *absl_nonnull, Request &, InodeId id) {
  g_lookup.entry_of = id;
  g_lookup.by_subvolume = true;
  return {StatusOf(LookupStep::kSubvolume), TheEntry(id)};
}

// How often the kernel looked an object up that it still holds.
constexpr uint64_t kSomeLookups = 3;
std::optional<uint64_t> Lookups(const void *absl_nonnull, int64_t id) __asm__(
    "_ZNK4dcfs13LifetimeTableIN7bedrock14FileDescriptorENS_10CachedAttrEE"
    "7CountedEl");
std::optional<uint64_t> Lookups(const void *absl_nonnull, int64_t) {
  if (!g_lookup.held) return std::nullopt;
  return kSomeLookups;
}
void Count(void *absl_nonnull,
           InodeId id) __asm__("_ZN4dcfs10DirCacheFS11CountLookupEl");
void Count(void *absl_nonnull, InodeId id) {
  Check(g_lookup.replies == 1 && id == g_lookup.told,
        "counts-what-was-not-told");
  ++g_lookup.counted;
}

// What dcfs notes of the objects that it told of, beside their count.
bool Settle(void *absl_nonnull, Request &) __asm__(
    "_ZN4dcfs10DirCacheFS16SettleReinstatedERNS_7RequestE");
bool Settle(void *absl_nonnull, Request &) { return true; }
void Settle(void *absl_nonnull,
            InodeId) __asm__("_ZN4dcfs10DirCacheFS17SettlePlaceholderEl");
void Settle(void *absl_nonnull, InodeId) {}
void Note(void *absl_nonnull, InodeId, uint32_t, uint64_t) __asm__(
    "_ZN4dcfs10DirCacheFS12NoteLifetimeElNS_12LifetimeStepEm");
void Note(void *absl_nonnull, InodeId, uint32_t, uint64_t) {}

// A stub is refused by its own function, with a reply.
constexpr std::string_view kThisRequest = "lookup";
absl::Status
Refuse(void *absl_nonnull, FuseRequest &, InodeId id, std::string_view op, int) __asm__(
    "_ZN4dcfs10DirCacheFS10RefuseStubERNS_11FuseRequestElNSt3__117basic_"
    "string_viewIcNS3_11char_traitsIcEEEEi");
absl::Status Refuse(void *absl_nonnull, FuseRequest &, InodeId id,
                    std::string_view op, int) {
  Check(id == g_lookup.directory && op.size() == kThisRequest.size(),
        "refuses-another");
  Replies();
  g_lookup.refused = true;
  return AnswerOf(LookupStep::kReply);
}
// NOLINTEND(misc-use-internal-linkage)

absl::Status RecordByNumber(Context &, Request &, const ProcDir &, InodeId id) {
  Check(id == g_lookup.directory && g_lookup.absent_row, "records-another");
  if (Fails(LookupStep::kRecordObject)) return Refusal();
  g_lookup.absent_row = false;
  return absl::OkStatus();
}

absl::Status NoteInRoot(Context &, std::string_view name, InodeId id) {
  AsksForTheName(kRootInode, name);
  Check(id == g_lookup.found.id && g_lookup.entry_of == 0, "notes-another");
  g_lookup.noted = true;
  return AnswerOf(LookupStep::kNote);
}

bool MayHaveNameOfClient(const Context &, std::string_view name) {
  AsksForTheName(g_lookup.directory, name);
  return g_lookup.of_client;
}
bool IsNeverRecorded(const Context &, InodeId id) {
  Check(id == g_lookup.directory, "asked-of-another");
  return g_lookup.never_recorded;
}
bool MayBeGone(const absl::Status &) { return g_lookup.may_be_gone; }

// What is logged is no part of the proof.
bool MayWarnUnread(Context &) { return Either("may-warn"); }

// NOLINTBEGIN(readability-convert-member-functions-to-static): each class is
// dcfs's own, whose member it is.
absl::Status FuseRequest::ReplyEntry(const EntryReply &entry) {
  Replies();
  g_lookup.told = static_cast<InodeId>(entry.nodeid);
  g_lookup.told_generation = entry.generation;
  g_lookup.told_attr = entry.attr;
  g_lookup.name_for_no_time = entry.entry_timeout == absl::ZeroDuration();
  g_lookup.name_for_ever = entry.entry_timeout == absl::InfiniteDuration();
  g_lookup.attr_for_no_time = entry.attr_timeout == absl::ZeroDuration();
  g_lookup.attr_for_ever = entry.attr_timeout == absl::InfiniteDuration();
  return AnswerOf(LookupStep::kReply);
}
absl::Status FuseRequest::ReplyNegativeEntry(absl::Duration entry_timeout) {
  Replies();
  g_lookup.negative = true;
  g_lookup.name_for_no_time = entry_timeout == absl::ZeroDuration();
  g_lookup.name_for_ever = entry_timeout == absl::InfiniteDuration();
  return AnswerOf(LookupStep::kReply);
}
absl::Status FuseRequest::ReplyErrno(int errnum) {
  Replies();
  g_lookup.errnum = errnum;
  return AnswerOf(LookupStep::kReply);
}
// NOLINTEND(readability-convert-member-functions-to-static)

}  // namespace dcfs
