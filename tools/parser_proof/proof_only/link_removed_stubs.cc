// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
// The edge of DirCacheFS::LinkRemoved for its proof (harness_link_removed.cc):
// the record of the object, the mutations, the syscall, what is recorded of it
// and the reply. Each stub is the contract of the function it is linked over:
// it checks what it is asked for and when, and may fail.
#include <linux/stat.h>
#include <sys/stat.h>

#include <cstdint>
#include <ctime>
#include <initializer_list>
#include <optional>
#include <span>
#include <string_view>
#include <utility>

#include "absl/base/nullability.h"
#include "absl/functional/function_ref.h"
#include "absl/status/status.h"
#include "absl/status/statusor.h"
#include "absl/time/time.h"
#include "bedrock/credentials.h"
#include "bedrock/fd.h"
#include "bedrock/status.h"
#include "dcfs/backing.h"
#include "dcfs/context.h"
#include "dcfs/fuse_request.h"
#include "dcfs/metadata_cache.h"
#include "fusewire/fuse_wire.h"
#include "fusewire/proc_dir.h"
#include "tools/parser_proof/io_ghost.h"
#include "tools/parser_proof/link_removed_ghost.h"
#include "tools/parser_proof/proof_only/mutation_names.h"
#include "tools/parser_proof/proof_only/raw_answer.h"
#include "tools/parser_proof/xattr_request_ghost.h"

namespace dcfs {

LinkRemovedGhost g_link_removed;

namespace {

constexpr signed char kFull = 1;

absl::Status Refusal() { return ErrnoToStatus(g_link_removed.error, ""); }

void CheckNothingIsInFlight() {
  Check(!g_link_removed.directory_held && !g_link_removed.guards_held,
        "still-in-flight");
}

}  // namespace

// NOLINTBEGIN(misc-use-internal-linkage): the linker resolves the names that
// are given by `__asm__`. (`void *`: DirCacheFS, whose members these are.)

// A find answers from the ghost: the table's hash is not run. (Found is an
// iterator of absl's table as it lies in memory: the control byte, whose sign
// says full, and the slot.)
struct Found {
  const signed char *absl_nullable control;
  void *absl_nullable slot;
};
Found FindRemoved(const void *absl_nonnull, const InodeId &id) __asm__(
    "_ZN4absl12lts_2026081718container_internal12raw_hash_setINS1_17"
    "FlatHashMapPolicyIlN4dcfs11RemovedFileEEEJEE4findIlEENS7_8"
    "iteratorERKl");
Found FindRemoved(const void *absl_nonnull, const InodeId &id) {
  Check(id == kRequestInode, "record-of-another");
  if (g_link_removed.erased) return {};
  return {.control = &kFull, .slot = &g_link_removed.record};
}

// (A NameToChange, which is private.)
struct NameToPrepare {
  InodeId directory;
  std::string_view name;
};
absl::Status
Prepare(void *absl_nonnull, Request &, std::initializer_list<NameToPrepare> names) __asm__(
    "_ZN4dcfs10DirCacheFS12PrepareNamesERNS_7RequestESt16initializer_listINS0_"
    "12NameToChangeEE");
absl::Status Prepare(void *absl_nonnull, Request &,
                     std::initializer_list<NameToPrepare> names) {
  CheckNothingIsInFlight();
  Check(names.size() == 1 && names.begin()->directory == kLinkParent &&
            names.begin()->name == kLinkName,
        "another-name-prepared");
  if (Either("prepare")) return Refusal();
  return absl::OkStatus();
}

// The link and the two reads after it, and the transaction that gives the
// object its row back: all of it, or nothing.
Raw<struct statx>
Relinked(Context &, Request &, const Mutation &mutation, const void *absl_nonnull, InodeId id, uint32_t generation, const FileDescriptor &fd, InodeId newparent, std::string_view) __asm__(
    "_ZN4dcfs14RecordRelinkedERNS_7ContextERNS_7RequestERKNS_8MutationERKNS_"
    "10AnswerMarkEljRKN7bedrock14FileDescriptorElNSt3__117basic_string_viewIcNS"
    "E_11char_traitsIcEEEE");
Raw<struct statx> Relinked(Context &, Request &, const Mutation &mutation,
                           const void *absl_nonnull, InodeId id,
                           uint32_t generation, const FileDescriptor &fd,
                           InodeId newparent, std::string_view) {
  LinkRemovedGhost &ghost = g_link_removed;
  Check(ghost.linked && !ghost.recorded, "recorded-too-early");
  Check(id == kRequestInode && newparent == kLinkParent, "recorded-another");
  Check(generation == ghost.record.row.fuse_gen, "another-generation");
  Check(NumberOf(fd) == kRequestRemovedFd, "recorded-another");
  CheckNames(mutation, kLinkParent);
  // A fill of the object that begins while its guards are held is refused.
  Check(!ghost.guards_held, "read-under-the-guards");
  struct statx stx{};
  stx.stx_mask = STATX_BASIC_STATS;
  stx.stx_mode = S_IFREG;
  stx.stx_nlink = 1;
  stx.stx_size = uint64_t{kSizeNow};
  // A time may be none.
  stx.stx_mtime.tv_nsec = Any32("nanoseconds");
  ghost.recorded = !Either("record");
  return {ghost.recorded ? Inlined(absl::StatusCode::kOk) : Inlined(Refusal()),
          stx};
}

void NoteTheRow(void *absl_nonnull, const void *absl_nonnull, Request &, InodeId id, const void *absl_nonnull) __asm__(
    "_ZN4dcfs10DirCacheFS11NoteRowBackERKNS_10AnswerMarkERNS_7RequestElRKNS_"
    "11RemovedFileE");
void NoteTheRow(void *absl_nonnull, const void *absl_nonnull, Request &,
                InodeId id, const void *absl_nonnull) {
  Check(id == kRequestInode && g_link_removed.recorded, "noted-with-no-row");
  Check(!g_link_removed.erased, "noted-with-no-record");
  g_link_removed.noted = true;
}

void EraseRecord(void *absl_nonnull, const void *absl_nonnull, InodeId id) __asm__(
    "_ZN4dcfs12RemovedFiles5EraseERKNS_10"
    "AnswerMarkEl");
void EraseRecord(void *absl_nonnull, const void *absl_nonnull, InodeId id) {
  Check(id == kRequestInode && g_link_removed.noted, "let-go-unnoted");
  g_link_removed.erased = true;
}

// From when its row is noted the object is a written file.
bool IsWritten(const void *absl_nonnull,
               InodeId id) __asm__("_ZNK4dcfs10DirCacheFS14KernelMayWriteEl");
bool IsWritten(const void *absl_nonnull, InodeId id) {
  Check(id == kRequestInode, "asked-of-another");
  return g_link_removed.noted;
}
bool OwnerMayDiffer(const void *absl_nonnull, Request &, const CachedAttr &) __asm__(
    "_ZNK4dcfs10DirCacheFS21OwnerMayShowOtherwiseERNS_7RequestERKNS_10Cached"
    "AttrE");
bool OwnerMayDiffer(const void *absl_nonnull, Request &, const CachedAttr &) {
  return Either("owner-may-differ");
}

// What it does is proved with the requests that change names (harness_link.cc).
absl::Status
AnswerFailed(void *absl_nonnull, Request &, const FuseRequest *absl_nullable, InodeId parent, std::string_view name, absl::Status failed, std::optional<InodeId> linked) __asm__(
    "_ZN4dcfs10DirCacheFS18AnswerToFailedMakeERNS_7RequestEPKNS_11FuseRequest"
    "ElNSt3__117basic_string_viewIcNS6_11char_traitsIcEEEEN4absl12lts_"
    "202608176StatusENS6_8optionalIlEE");
absl::Status AnswerFailed(void *absl_nonnull, Request &,
                          const FuseRequest *absl_nullable asked_again,
                          InodeId parent, std::string_view name,
                          absl::Status failed, std::optional<InodeId> linked) {
  CheckNothingIsInFlight();
  Check(g_link_removed.asked && !g_link_removed.linked, "failed-though-made");
  Check(asked_again != nullptr, "never-asked-again");
  Check(parent == kLinkParent && name == kLinkName, "another-name");
  // (It has no row that could be read again.)
  Check(!linked.has_value(), "row-of-a-removed-object");
  g_link_removed.answered_as_failed = true;
  return failed;
}

absl::Status
ReplyWith(void *absl_nonnull, Request &, FuseRequest &, EntryReply entry) __asm__(
    "_ZN4dcfs10DirCacheFS10ReplyEntryERNS_7RequestERNS_11FuseRequestENS_"
    "10EntryReplyE");
absl::Status ReplyWith(void *absl_nonnull, Request &, FuseRequest &,
                       EntryReply entry) {
  const LinkRemovedGhost &ghost = g_link_removed;
  CheckNothingIsInFlight();
  Check(ghost.linked && !ghost.entry_replied, "entry-of-nothing");
  Check(entry.nodeid == uint64_t{kRequestInode} &&
            entry.generation == ghost.record.row.fuse_gen,
        "entry-of-another");
  Check(entry.attr.st_size == (ghost.recorded ? kSizeNow : kRowSize),
        "another-size");
  // The kernel may write to it with no request.
  Check(entry.attr_timeout == absl::ZeroDuration(), "kept");
  g_link_removed.entry_replied = true;
  if (Either("reply")) return Refusal();
  return absl::OkStatus();
}

// A warning, on which nothing depends.
void LogNoTimes(const void *absl_nonnull, InodeId, const ReplyAttr &) __asm__(
    "_ZN4dcfs10DirCacheFS11LogBadTimesElRKNS_9ReplyAttrE");
void LogNoTimes(const void *absl_nonnull, InodeId, const ReplyAttr &) {}

// As it is (time_convert.cc), but for its error's text, whose formatting crux
// does not follow.
Raw<absl::Time> AsATime(const struct timespec &time) __asm__(
    "_ZN4dcfs12FromTimespecERK8timespec");
Raw<absl::Time> AsATime(const struct timespec &time) {
  bool is_one =
      time.tv_nsec >= 0 && absl::Nanoseconds(time.tv_nsec) < absl::Seconds(1);
  return {Inlined(is_one ? absl::StatusCode::kOk
                         : absl::StatusCode::kInvalidArgument),
          absl::FromUnixSeconds(time.tv_sec) + absl::Nanoseconds(time.tv_nsec)};
}
// NOLINTEND(misc-use-internal-linkage)

bool MayWarnUncached(Context &) { return Either("may-warn"); }

// Phase 1: all of it, or nothing. BeginCreate says what it marks, so the body
// is not run.
absl::StatusOr<Mutation> BeginMutation(Context &ctx,
                                       std::span<const InodeId> ids,
                                       absl::FunctionRef<absl::Status()>,
                                       DirtyNeeds, std::span<const InodeId>) {
  if (Either("phase-1")) return Refusal();
  Mutation mutation(&ctx);
  for (InodeId id : ids) mutation.ids_.emplace_back(id, 1);
  g_link_removed.directory_held = true;
  return mutation;
}
absl::StatusOr<Mutation> BeginCreate(Context &ctx, InodeId parent,
                                     std::string_view name) {
  CheckNothingIsInFlight();
  Check(parent == kLinkParent && name == kLinkName, "phase-1-of-another");
  return BeginMutation(ctx, std::span(&parent, 1),
                       [] { return absl::OkStatus(); }, DirtyNeeds::kChanged,
                       {});
}
Mutation BeginGuardsOnly(Context &ctx, std::span<const InodeId> ids) {
  Check(ids.size() == 1 && ids.front() == kRequestInode, "guards-of-another");
  Mutation guards(&ctx);
  guards.ids_.emplace_back(ids.front(), 1);
  g_link_removed.guards_held = true;
  return guards;
}

// NOLINTBEGIN(readability-convert-member-functions-to-static): each class is
// dcfs's own, whose member it is.
Mutation::Mutation(Mutation &&other) noexcept
    : ctx_(other.ctx_), ids_(std::move(other.ids_)) {
  other.ids_.clear();
}
Mutation::~Mutation() { End(); }
void Mutation::End() {
  if (ids_.empty()) return;
  if (ids_.front().first == kRequestInode) {
    g_link_removed.guards_held = false;
  } else {
    g_link_removed.directory_held = false;
  }
  ids_.clear();
}

absl::StatusOr<Credentials> FuseRequest::Caller(const ProcDir &) const {
  if (Either("caller")) return Refusal();
  return Credentials{.uid = 0, .gid = 0, .groups = {}, .capabilities = {}};
}

absl::Status LinkRemovedKernel::DropAttributes(uint64_t ino) {
  LinkRemovedGhost &ghost = g_link_removed;
  // Dropped before the change ends, the kernel could be given the old ones
  // again.
  Check(ghost.asked && !(ghost.linked && ghost.directory_held), "drop-early");
  if (ino == uint64_t{kRequestInode}) {
    ghost.object_dropped = true;
  } else {
    Check(ino == uint64_t{kLinkParent}, "drop-of-another");
    ghost.directory_dropped = true;
  }
  if (Either("drop")) return Refusal();
  return absl::OkStatus();
}
// NOLINTEND(readability-convert-member-functions-to-static)

// Phase 2. Both objects change, so nothing that is read of either meanwhile may
// be recorded: the change of the directory is in flight, and so are the guards
// of the object, which the function is not given.
absl::Status LinkFd(Context &, Request &, const Mutation &mutation,
                    const Credentials &, const FileDescriptor &fd,
                    InodeId newparent, std::string_view newname) {
  LinkRemovedGhost &ghost = g_link_removed;
  Check(!ghost.asked, "a-second-link");
  Check(NumberOf(fd) == kRequestRemovedFd && newparent == kLinkParent &&
            newname == kLinkName,
        "link-of-another");
  CheckNames(mutation, kLinkParent);
  Check(ghost.directory_held, "under-no-mutation");
  Check(ghost.guards_held, "under-no-guards");
  ghost.asked = true;
  ghost.linked = !Either("link");
  if (!ghost.linked) return Refusal();
  return absl::OkStatus();
}

}  // namespace dcfs
