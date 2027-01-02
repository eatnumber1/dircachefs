// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
// The edge of dcfs for the proof of its counts of open files
// (harness_open_file.cc): the descriptors, the registration for passthrough,
// the metadata cache and the reply. Each stub is the contract of the function
// it is linked over: any answer that it may give, failures included, and its
// change of the ghost (open_ghost.h).

#include <fcntl.h>
#include <linux/stat.h>
#include <sys/stat.h>

#include <cerrno>
#include <cstddef>
#include <cstdint>
#include <optional>
#include <span>
#include <string>
#include <string_view>
#include <utility>

#include "absl/base/nullability.h"
#include "absl/functional/function_ref.h"
#include "absl/status/status.h"
#include "absl/status/statusor.h"
#include "bedrock/fd.h"
#include "bedrock/sqlite.h"
#include "dcfs/backing.h"
#include "dcfs/context.h"
#include "dcfs/fuse_request.h"
#include "dcfs/interruption_point.h"
#include "dcfs/metadata_cache.h"
#include "dcfs/written_files.h"
#include "fusewire/fuse_wire.h"
#include "tools/parser_proof/cache_invariant.h"
#include "tools/parser_proof/io_ghost.h"
#include "tools/parser_proof/open_ghost.h"
#include "tools/parser_proof/proof_only/raw_answer.h"

namespace dcfs {

OpenGhost g_open;

bool OpenFails(const void *absl_nonnull name) {
  if (g_open.all_succeed || !Either(name)) return false;
  g_open.failed = true;
  return true;
}

void CheckIsOpen(int fd) {
  Check(fd >= 0 && fd < g_open.kernel.next_fd &&
            ((g_open.kernel.fds >> static_cast<unsigned>(fd)) & 1) != 0,
        "descriptor-not-open");
}

ObjectState StateOf(const FileRows &rows) {
  return {.on_nfs = g_open.on_nfs,
          .links = g_open.links_there,
          .change_unsynced = g_open.change_unsynced,
          .store_unsynced = g_open.store_unsynced,
          .row = rows.exists,
          .known = All(rows.exists, rows.known),
          .current = rows.current,
          .row_links = rows.links,
          .dirty = rows.mutation_row,
          .store_row = rows.store_row,
          .held = All(rows.exists, rows.held),
          .held_written = All(rows.exists, rows.held_written)};
}

void Committed(bool durable) {
  if (durable || Either("reaches-the-disk")) {
    g_open.on_disk = static_cast<const FileRows &>(g_open);
  }
  // (Of the clauses for a kill, the one that needs nothing of dcfs's memory.)
  Check(Any(!g_open.exists, !g_open.store_unsynced, g_open.links_there == 0,
            g_open.mutation_row, g_open.store_row,
            All(g_open.held, g_open.held_written)),
        "store-not-owed-at-a-commit");
  EachClauseOnDisk(StateOf(g_open), [](bool holds, std::string_view name) {
    Check(holds, name.data());
  });
}

void EndTheHold() {
  g_open.held = false;
  g_open.held_written = false;
}
void DropRows() {
  g_open.exists = false;
  g_open.known = false;
  EndTheHold();
}

void MayRecordAttrs() {
  if (!g_open.exists || !Either("recorded")) return;
  bool unseen = MayStoreUnseen(*g_open.ctx, g_open.id, S_IFREG);
  g_open.known = All(!unseen, g_open.links_there != 0);
  g_open.current = true;
  g_open.links = g_open.links_there;
}

struct statx AnyStatx() {
  struct statx stx{};
  stx.stx_mask = STATX_BASIC_STATS;
  stx.stx_mode = static_cast<uint16_t>(Any32("mode"));
  stx.stx_nlink = Any32("nlink");
  stx.stx_size = Any64("size");
  stx.stx_blocks = Any64("blocks");
  for (struct statx_timestamp *absl_nonnull time :
       {&stx.stx_atime, &stx.stx_mtime, &stx.stx_ctime}) {
    time->tv_sec = static_cast<int64_t>(Any64("seconds"));
    time->tv_nsec = Any32("nanoseconds");
  }
  return stx;
}

void RowComesBack(bool held) {
  g_open.exists = true;
  g_open.known = false;
  g_open.links = g_open.links_there;
  g_open.mutation_row = true;
  g_open.held = held;
  g_open.held_written = held;
  Committed(false);
}

struct statx ReadTheFile() {
  struct statx stx = AnyStatx();
  if (g_open.on_nfs) {
    Assume(Any(stx.stx_nlink == g_open.links_there,
               All(g_open.suspect, stx.stx_nlink > g_open.links_there)));
  } else {
    Assume(stx.stx_nlink <= g_open.links_there);
    Assume(!g_open.exists || !g_open.known ||
           stx.stx_nlink == g_open.links_there);
    g_open.links_there = stx.stx_nlink;
  }
  if (g_open.released.has_value() &&
      *g_open.released == WrittenFiles::StoreFields::Of(stx)) {
    g_open.store_unsynced =
        All(g_open.store_unsynced, g_open.unsynced_at_release);
  }
  return stx;
}

RawFd NewFd(const void *absl_nonnull name) {
  RawFd raw;
  raw.status = Inlined(0);
  if (OpenFails(name)) {
    raw.status = Inlined(AnyErrno());
    return raw;
  }
  raw.fd = g_open.kernel.next_fd++;
  ++g_open.kernel.open;
  g_open.kernel.fds |= uint32_t{1} << static_cast<unsigned>(raw.fd);
  return raw;
}

namespace {

// What `first_reopen_fails` says is not only assumed: where the first succeeds,
// crux then goes on with one descriptor, and not with one of two.
RawFd ReopenedFd() {
  if (g_open.reopens != 1 || !g_open.first_reopen_fails.has_value()) {
    return NewFd("reopen");
  }
  bool fails = *g_open.first_reopen_fails;
  bool all_succeed = std::exchange(g_open.all_succeed, !fails);
  RawFd raw = NewFd("first-reopen");
  g_open.all_succeed = all_succeed;
  Assume((raw.fd < 0) == fails);
  return raw;
}

// A handle that answers ESTALE may show that the object is gone: its row goes
// (ForgetIfGone, ForgetStale), and its hold's row with it.
void MayForget() {
  if (!Either("forgotten")) return;
  DropRows();
  Committed(Either("forgotten-durably"));
}

// `flags` are what `raw` was opened with.
RawFd OpenedWith(const RawFd &raw, int flags) {
  if (raw.fd >= 0 && (flags & O_PATH) != 0) {
    g_open.kernel.path_only |= uint32_t{1} << static_cast<unsigned>(raw.fd);
  }
  return raw;
}

// `failed`, as it lies in memory, which ends an OPEN.
uintptr_t Refused(uintptr_t failed) {
  g_open.refused = failed;
  return failed;
}

// `failed`, of a step of the hold's row.
absl::Status Unheld(absl::Status failed) {
  if (g_open.unheld == 0) g_open.unheld = Inlined(failed);
  return failed;
}

}  // namespace

// NOLINTBEGIN(misc-use-internal-linkage): the linker resolves the names that
// are given by `__asm__`.

RawFd OpenByHandle(Context &, Request &, InodeId id, int) __asm__(
    "_ZN4dcfs15OpenNodeToServeERNS_7ContextERNS_7RequestEli");
RawFd OpenByHandle(Context &, Request &, InodeId id, int flags) {
  Check(id == g_open.id, "open-inode");
  g_open.read_flags = flags;
  RawFd raw = NewFd("open-by-handle");
  if (raw.fd < 0) {
    Refused(raw.status);
    MayForget();
  } else if (!g_open.all_succeed) {
    // Its look at the identity records what changed behind dcfs.
    MayRecordAttrs();
    Committed(false);
  }
  return OpenedWith(raw, flags);
}
RawFd Reopen(const int &fd,
             int) __asm__("_ZN4dcfs8ReopenFdERKN7bedrock14FileDescriptorEi");
RawFd Reopen(const int &fd, int flags) {
  CheckIsOpen(fd);
  ++g_open.reopens;
  if ((flags & O_ACCMODE) != O_RDONLY) {
    g_open.write_flags = flags;
  } else {
    g_open.read_flags = flags;
  }
  RawFd raw = ReopenedFd();
  if (raw.fd < 0) {
    g_open.reopen_failed = true;
    g_open.no_reopen = Refused(raw.status);
    // (`fd`'s, not the new one's.)
    bool path =
        ((g_open.kernel.path_only >> static_cast<unsigned>(fd)) & 1) != 0;
    if (!path) g_open.not_reopened = raw.status;
    if ((flags & O_ACCMODE) != O_RDONLY) g_open.write_refused = raw.status;
  }
  return OpenedWith(raw, flags);
}
// Another number for the same open file.
RawFd DupFd(const int &fd) __asm__(
    "_ZN7bedrock8syscalls3dupERKNS_14FileDescriptorE");
RawFd DupFd(const int &fd) {
  CheckIsOpen(fd);
  return NewFd("dup");
}
// Its argument stops owning the number (bedrock/syscalls.h).
absl::Status CloseFd(int &fd) __asm__(
    "_ZN7bedrock8syscalls5closeEONS_14FileDescriptorE");
absl::Status CloseFd(int &fd) {
  CheckIsOpen(fd);
  --g_open.kernel.open;
  g_open.kernel.fds &= ~(uint32_t{1} << static_cast<unsigned>(fd));
  g_open.kernel.path_only &= g_open.kernel.fds;
  fd = -1;
  if (OpenFails("close")) {
    ++g_open.failed_closes;
    return AnyErrno();
  }
  return absl::OkStatus();
}

// absl::StatusOr<BackingId> as it lies in memory.
struct RawId {
  const void *absl_nullable device = nullptr;
  int32_t value = 0;
  bool moved_from = false;
};
struct RawRegistration {
  uintptr_t status = 0;
  RawId id;
  RawRegistration() = default;
  RawRegistration(const RawRegistration &) = default;
  RawRegistration(RawRegistration &&) = default;
  RawRegistration &operator=(const RawRegistration &) = default;
  RawRegistration &operator=(RawRegistration &&) = default;
  // NOLINTNEXTLINE(modernize-use-equals-default): it must not be trivial.
  ~RawRegistration() {}
};
constexpr int32_t kBackingId = 5;
RawRegistration
Register(const void *absl_nonnull device, const int &fd) __asm__(
    "_ZN4dcfs9BackingId8RegisterERKN7bedrock14FileDescriptorES4_");
RawRegistration Register(const void *absl_nonnull device, const int &fd) {
  CheckIsOpen(fd);
  ++g_open.registrations;
  // The kernel has one for an inode while that is open.
  // Pinned: FusePassthroughFactsTest.AnInodeHasOneRegistrationWhileItIsOpen
  Check(!g_open.kernel.registered, "a-second-registration");
  RawRegistration raw;
  raw.status = Inlined(0);
  raw.id = {.device = device, .value = kBackingId};
  if (Either("register")) {
    raw.status = Inlined(AnyErrno());
    g_open.not_registered = raw.status;
  } else {
    g_open.kernel.registered = true;
  }
  return raw;
}
void Unregister(const RawId &id) __asm__("_ZN4dcfs9BackingIdD1Ev");
void Unregister(const RawId &id) {
  if (id.moved_from) return;
  Check(g_open.kernel.registered, "a-second-end-of-the-registration");
  g_open.kernel.registered = false;
}

// BEGIN or SAVEPOINT, `body`, and COMMIT or RELEASE.
absl::Status
OpenTransaction(sqlite3::Connection &, absl::FunctionRef<absl::Status()> body, sqlite3::Durability) __asm__(
    "_ZN7bedrock7sqlite310Connection11TransactionEN4absl12lts_2026081711"
    "FunctionRefIFNS3_6StatusEvEEENS0_10DurabilityE");
absl::Status OpenTransaction(sqlite3::Connection &,
                             absl::FunctionRef<absl::Status()> body,
                             sqlite3::Durability durability) {
  ++g_open.begins;
  auto undone = [](const absl::Status &status) {
    g_open.reconcile_failed = true;
    g_open.undone = Inlined(status);
    return Unheld(status);
  };
  if (OpenFails("begin")) return undone(AnyErrno());
  FileRows rows = static_cast<const FileRows &>(g_open);
  OpenGhost::Recorded recorded = g_open.recorded;
  ++g_open.transactions;
  absl::Status status = body();
  --g_open.transactions;
  if (status.ok() && !OpenFails("commit")) {
    if (g_open.transactions == 0) {
      Committed(durability == sqlite3::Durability::kSync);
    }
    return status;
  }
  static_cast<FileRows &>(g_open) = rows;
  g_open.recorded = recorded;
  return undone(status.ok() ? AnyErrno() : status);
}

// What the server says of the caller's rights (DirCacheFS::AskAsCaller).
absl::Status
AskServer(void *absl_nonnull, Request &, FuseRequest &, InodeId, int) __asm__(
    "_ZN4dcfs10DirCacheFS11AskAsCallerERNS_7RequestERNS_11FuseRequestEli");
absl::Status AskServer(void *absl_nonnull, Request &, FuseRequest &, InodeId,
                       int rights) {
  g_open.asked_rights = rights;
  if (!OpenFails("ask")) return absl::OkStatus();
  MayForget();
  absl::Status failed = AnyErrno();
  Refused(Inlined(failed));
  return failed;
}

// A boundary stub's answer: no file's. (What it does is proved with the
// requests that change names: harness_make.cc.)
absl::Status
Refuse(void *absl_nonnull, FuseRequest &, InodeId id, std::string_view, int errnum) __asm__(
    "_ZN4dcfs10DirCacheFS10RefuseStubERNS_11FuseRequestElNSt3__117basic_"
    "string_viewIcNS3_11char_traitsIcEEEEi");
absl::Status Refuse(void *absl_nonnull, FuseRequest &, InodeId id,
                    std::string_view, int errnum) {
  Check(id < 0, "refused-as-a-stub");
  g_open.refused_as_a_stub = errnum;
  return absl::OkStatus();
}

// The file's attributes: any mode, so that a directory's is among them.
struct RawAttr {
  uintptr_t status;
  ReplyAttr value;
};
namespace {
RawAttr AnyAttr(const void *absl_nonnull name) {
  RawAttr raw = {.status = Inlined(0), .value = {}};
  g_open.is_a_directory = Either("is-a-directory");
  raw.value.attr.st.st_mode = g_open.is_a_directory ? S_IFDIR : S_IFREG;
  if (OpenFails(name)) raw.status = Refused(Inlined(AnyErrno()));
  return raw;
}
}  // namespace
// (`void *`: DirCacheFS, whose members these are.)
RawAttr RowOf(void *absl_nonnull, Request &, InodeId) __asm__(
    "_ZN4dcfs10DirCacheFS20RequireAttrOrRemovedER"
    "NS_7RequestEl");
RawAttr RowOf(void *absl_nonnull, Request &, InodeId) {
  return AnyAttr("no-row");
}
RawAttr
FreshOf(void *absl_nonnull, Request &, InodeId, const ReplyAttr &, std::optional<InterruptionPoint>) __asm__(
    "_ZN4dcfs10DirCacheFS9FreshAttrERNS_7RequestElNS_9ReplyAttrENSt3__18opti"
    "onalINS_17InterruptionPointEEE");
RawAttr FreshOf(void *absl_nonnull, Request &, InodeId, const ReplyAttr &,
                std::optional<InterruptionPoint> point) {
  Check(!point.has_value(), "refresh-looks-for-an-interrupt");
  RawAttr raw = AnyAttr("not-read");
  if (raw.status != Inlined(0)) {
    MayForget();
  } else {
    MayRecordAttrs();
    Committed(false);
  }
  return raw;
}

struct RawStatx {
  uintptr_t status;
  struct statx value;
};
RawStatx OpenStatx(Context &ctx, Request &, const int &fd) __asm__(
    "_ZN4dcfs6StatFdERNS_7ContextERNS_7RequestERKN7bedrock14FileDescripto"
    "rE");
RawStatx OpenStatx(Context &, Request &, const int &fd) {
  CheckIsOpen(fd);
  ++g_open.statxes;
  g_open.stx = ReadTheFile();
  RawStatx raw = {.status = Inlined(0), .value = g_open.stx};
  if (Either("statx")) {
    raw.status = Inlined(AnyErrno());
    g_open.unread = raw.status;
  }
  return raw;
}
// NOLINTEND(misc-use-internal-linkage)

// No such request looks for its interrupt: it is served to its end.
absl::Status CheckInterrupted(Context &, const Request &, InterruptionPoint) {
  Check(false, "looks-for-an-interrupt");
  return absl::OkStatus();
}

namespace {

// A hold's row, and no error, but nothing for an inode with no row. `written`:
// whether it is a written file's. Alone, it is a commit.
absl::Status WriteHold(InodeId id, bool written, bool forgets_attrs) {
  Check(id == g_open.id, "hold-inode");
  if (OpenFails("hold")) {
    g_open.hold_failed = true;
    return Unheld(AnyErrno());
  }
  g_open.held = g_open.exists;
  g_open.held_written = g_open.exists && written;
  if (forgets_attrs) g_open.known = false;
  if (g_open.transactions == 0) Committed(false);
  return absl::OkStatus();
}

}  // namespace

// It keeps the kind of a row that is there.
absl::Status HoldInode(Context &, InodeId id) {
  return WriteHold(id, g_open.held_written, /*forgets_attrs=*/true);
}
absl::StatusOr<bool> IsHeld(Context &, InodeId) {
  if (OpenFails("is-held")) {
    g_open.reconcile_failed = true;
    return Unheld(AnyErrno());
  }
  return g_open.held;
}
absl::Status MarkHeld(Context &, InodeId id, sqlite3::Durability) {
  absl::Status held = WriteHold(id, /*written=*/false, /*forgets_attrs=*/false);
  g_open.held_as_open = held.ok() && g_open.exists;
  return held;
}
// NOLINTBEGIN(misc-use-internal-linkage): the linker resolves the name.
Raw<bool> MutationMarkOf(Context &, InodeId id) __asm__(
    "_ZN4dcfs15HasMutationMarkERNS_7ContextEl");
Raw<bool> MutationMarkOf(Context &, InodeId id) {
  Check(id == g_open.id, "mutation-mark-inode");
  bool fails = OpenFails("has-mutation-mark");
  return {Inlined(fails ? AnyDatabaseError() : absl::OkStatus()),
          g_open.mutation_row};
}
// NOLINTEND(misc-use-internal-linkage)
absl::Status MarkWrittenHeld(Context &, InodeId id) {
  return WriteHold(id, /*written=*/true, /*forgets_attrs=*/false);
}
absl::Status EndHold(Context &, InodeId) {
  if (OpenFails("end-hold")) return AnyErrno();
  EndTheHold();
  if (g_open.transactions == 0) Committed(false);
  return absl::OkStatus();
}

// NOLINTNEXTLINE(misc-use-internal-linkage): the linker resolves the name.
absl::Status RemoveMark(void *absl_nonnull) __asm__(
    "_ZN4dcfs9CacheMark6RemoveEv");
absl::Status RemoveMark(void *absl_nonnull) {
  if (OpenFails("remove-mark")) {
    absl::Status failed = AnyErrno();
    g_open.mark_left = Inlined(failed);
    return failed;
  }
  ++g_open.marks_removed;
  g_open.mark_gone = true;
  return absl::OkStatus();
}

// A writable open's phase 1: all of it, or nothing.
absl::StatusOr<Mutation> BeginWrites(Context &ctx, InodeId id,
                                     const SideEffectXattrs &) {
  Check(id == g_open.id, "writes-inode");
  ++g_open.phase_1s;
  if (OpenFails("phase-1")) {
    g_open.phase_1_failed = true;
    absl::Status failed = AnyDatabaseError();
    Refused(Inlined(failed));
    return failed;
  }
  if (!g_open.exists) {
    absl::Status gone(absl::StatusCode::kNotFound, "");
    Refused(Inlined(gone));
    return gone;
  }
  g_open.marked = true;
  // Durable, but for a mark that is known to be on the disk, or that was born
  // with the row, in a commit that may not be there (RecordChild).
  bool synced = g_open.on_disk.exists && !g_open.on_disk.mutation_row;
  g_open.mutation_row = true;
  g_open.held = true;
  g_open.held_written = true;
  g_open.known = false;
  Committed(synced);
  return BeginMutation(
      ctx, {}, [] { return absl::OkStatus(); }, DirtyNeeds::kWritten);
}
absl::StatusOr<Mutation> BeginMutation(Context &ctx, std::span<const InodeId>,
                                       absl::FunctionRef<absl::Status()>,
                                       DirtyNeeds, std::span<const InodeId>) {
  return Mutation(&ctx);
}
// NOLINTBEGIN(readability-convert-member-functions-to-static): the class is
// dcfs's own, whose members these are.
Mutation::Mutation(Mutation &&other) noexcept : ctx_(other.ctx_) {}
Mutation::~Mutation() = default;
void Mutation::End() {}

absl::Status FuseRequest::ReplyOpen(const OpenReply &open) {
  ++g_open.replies;
  g_open.handle = open.fh;
  g_open.with_backing_id = open.backing_id.has_value();
  g_open.no_flush = open.no_flush;
  if (open.backing_id.has_value()) {
    Check(*open.backing_id == kBackingId, "reply-backing-id");
  }
  if (OpenFails("reply")) return AnyErrno();
  return absl::OkStatus();
}
absl::Status FuseRequest::ReplyErrno(int errnum) {
  Check(errnum == 0, "reply-of-an-error");
  ++g_open.replies;
  if (OpenFails("reply")) return AnyErrno();
  return absl::OkStatus();
}
// NOLINTEND(readability-convert-member-functions-to-static)

uint64_t SampleWriteError(const Context &, InodeId id) {
  Check(id == g_open.id, "another-files-failures");
  return g_open.told_so_far;
}
absl::Status MarkSyncFailed(Context &, InodeId, int) {
  ++g_open.failed_writes_marked;
  if (OpenFails("mark-sync-failed")) return AnyErrno();
  return absl::OkStatus();
}
// The flags of the file, for the message of a refusal.
absl::StatusOr<std::string> IoctlFd(const FileDescriptor &, unsigned int,
                                    std::string_view, size_t) {
  ++g_open.flag_reads;
  if (OpenFails("ioctl")) return AnyErrno();
  using std::string_literals::operator""s;
  return Either("immutable") ? "\x10\0\0\0"s : "\0\0\0\0"s;
}
void EndWrites(Context &, InodeId id) {
  Check(id == g_open.id, "end-writes-inode");
  ++g_open.writes_ended;
}

// NOLINTBEGIN(misc-use-internal-linkage): the linker resolves the name.
// The rest of a line (log_stubs.cc).
void *absl_nonnull
LogChars(void *absl_nonnull message, const char *absl_nonnull const &) __asm__(
    "_ZN4absl12lts_2026081712log_internal10LogMessagelsIPKcEERS2_RKT_");
void *absl_nonnull LogChars(void *absl_nonnull message,
                            const char *absl_nonnull const &) {
  return message;
}

// Whether a line that comes every so many seconds comes now: it reads a clock.
bool LogNow(void *absl_nonnull state, double seconds) __asm__(
    "_ZN4absl12lts_2026081712log_internal17LogEveryNSecState9ShouldLogEd");
bool LogNow(void *absl_nonnull, double seconds) {
  g_open.log_every = static_cast<int>(seconds);
  g_open.logs_now = Either("log-now");
  return g_open.logs_now;
}

// A static of a function, made once: there is one thread.
int GuardAcquireOnce(const uint8_t *absl_nonnull guard) __asm__(
    "__cxa_guard_acquire");
int GuardAcquireOnce(const uint8_t *absl_nonnull guard) {
  return *guard == 0 ? 1 : 0;
}
void GuardReleaseOnce(uint8_t *absl_nonnull guard) __asm__(
    "__cxa_guard_release");
void GuardReleaseOnce(uint8_t *absl_nonnull guard) { *guard = 1; }
// NOLINTEND(misc-use-internal-linkage)

}  // namespace dcfs
