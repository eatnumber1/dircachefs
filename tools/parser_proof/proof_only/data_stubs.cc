// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
// The edge of dcfs for the proofs of the requests on an open file's data: the
// descriptors, the metadata cache, the calls on the file and the reply. Each
// stub is the contract of the function it is linked over: any answer that it
// may give, failures included, and its change of the ghost (data_ghost.h).
#include <fcntl.h>
#include <linux/stat.h>

#include <array>
#include <cerrno>
#include <cstddef>
#include <cstdint>
#include <limits>
#include <optional>
#include <span>
#include <string>
#include <string_view>
#include <utility>

#include "absl/base/no_destructor.h"
#include "absl/base/nullability.h"
#include "absl/functional/function_ref.h"
#include "absl/status/status.h"
#include "absl/status/status_macros.h"
#include "absl/status/statusor.h"
#include "absl/types/optional_ref.h"
#include "bedrock/credentials.h"
#include "bedrock/fd.h"
#include "bedrock/sqlite.h"
#include "bedrock/status.h"
#include "dcfs/backing.h"
#include "dcfs/context.h"
#include "dcfs/fuse_request.h"
#include "dcfs/interruption_point.h"
#include "dcfs/kernel_cache.h"
#include "dcfs/metadata_cache.h"
#include "fusewire/proc_dir.h"
#include "tools/parser_proof/data_ghost.h"
#include "tools/parser_proof/io_ghost.h"
#include "tools/parser_proof/proof_only/mutation_names.h"
#include "tools/parser_proof/proof_only/raw_answer.h"

namespace dcfs {

DataGhost g_data;
std::array<int, kDataFds> g_fd_flags = {};

using Statements = absl::FunctionRef<absl::Status()>;
using FdRef = absl::optional_ref<const FileDescriptor>;

namespace {

constexpr uint32_t Bit(int fd) { return uint32_t{1} << fd; }

bool Fails(const void *absl_nonnull name) {
  return !g_data.all_succeed && Either(name);
}

// A statement fails alone, or ends the transaction that it is in.
absl::Status FailedStatement() {
  if (Either("ends-the-transaction")) g_data.ended = true;
  return AnyErrno();
}

void CheckRowOf(InodeId id) {
  Check(id == kDataFile, "row-of-another");
  Check(!g_data.removed, "row-of-a-removed-file");
  Check(!g_data.ended, "statement-after-the-end");
}

}  // namespace

absl::Status Refusal() {
  absl::Status refused = AnyErrno();
  if (g_data.refused == 0) g_data.refused = CarriedErrno(refused);
  return refused;
}

bool IsOpen(int fd) { return (g_data.fds.open & Bit(fd)) != 0; }

void CheckTheRowIsTrue() {
  const DataRow &row = g_data.row;
  Check(!row.known || row.read_at == g_data.changes, "attributes-old");
  Check(row.capability != CachedCapability::kPresent || g_data.capability,
        "capability-old");
  Check(row.capability != CachedCapability::kAbsent || !g_data.capability,
        "capability-missed");
}

namespace {

class Kernel final : public KernelCache {
 public:
  absl::Status DropAttributes(uint64_t ino) override {
    Check(ino == uint64_t{kDataFile}, "dropped-another");
    Check(g_data.replies == 0, "dropped-after-the-reply");
    g_data.dropped_at = g_data.changes;
    if (Either("drop")) return AnyErrno();
    return absl::OkStatus();
  }
};

}  // namespace

KernelCache &TheKernel() {
  static absl::NoDestructor<Kernel> kernel;
  return *kernel;
}

// (A FileDescriptor is its number, which only bedrock may ask for.)
int NumberOf(const FileDescriptor &fd) {
  static_assert(sizeof(fd) == sizeof(int));
  return *reinterpret_cast<const int *>(&fd);
}

namespace {

// Before the call that a request is for, on the descriptor `fd` of the file,
// made as `caller`.
void CheckMayAsk(const Mutation &mutation, int fd, const Credentials &caller) {
  Check(IsOpen(fd), "descriptor-not-open");
  Check(caller.uid == g_data.caller, "not-as-the-caller");
  Check(!g_data.asked, "asked-twice");
  Check(g_data.transactions == 0, "asked-in-a-transaction");
  Check(g_data.removed || g_data.marked, "asked-before-phase-1");
  CheckNames(mutation, kDataFile);
  // A power cut keeps the change or not, whatever the request does next.
  Check(!g_data.row.known, "asked-with-known-attributes");
  Check(g_data.row.capability != CachedCapability::kPresent,
        "asked-with-a-known-capability");
  g_data.asked = true;
}

// The call on `fd`: an errno, or OK. It may have changed the file though it
// fails, and one on a descriptor that may not write fails and changes nothing.
// A change may take the file's capability, and gives it none.
// Pinned: SetidFactsTest.NoChangeGivesAFileACapability
absl::Status AnyChange(int fd) {
  int mode = g_fd_flags.at(static_cast<size_t>(fd)) & O_ACCMODE;
  if (mode == O_RDONLY) {
    Check(!IsOpen(kWriterFd), "not-the-descriptor-to-write");
    absl::Status failed = AnyErrno();
    g_data.error = CarriedErrno(failed);
    return failed;
  }
  bool fails = Either("change");
  if (!fails || Either("changed-though-it-failed")) {
    ++g_data.changes;
    g_data.capability = g_data.capability && Either("capability-stays");
  }
  if (!fails) return absl::OkStatus();
  absl::Status failed = AnyErrno();
  g_data.error = CarriedErrno(failed);
  return failed;
}

absl::StatusOr<size_t> AnyCount(int fd) {
  RETURN_IF_ERROR(AnyChange(fd));
  g_data.count = Any64("count");
  Assume(g_data.count <= g_data.size);
  return g_data.count;
}

}  // namespace

// NOLINTBEGIN(misc-use-internal-linkage): the linker resolves the names that
// are given by `__asm__`.

// absl::StatusOr<FileDescriptor> as it lies in memory. (The destructor has it
// returned as that is: in memory, not in registers.)
struct RawFd {
  uintptr_t status = 0;
  int fd = -1;
  RawFd() = default;
  RawFd(const RawFd &) = default;
  RawFd(RawFd &&) = default;
  RawFd &operator=(const RawFd &) = default;
  RawFd &operator=(RawFd &&) = default;
  // NOLINTNEXTLINE(modernize-use-equals-default): it must not be trivial.
  ~RawFd() {}
};
RawFd Reopen(const int &fd, int flags) __asm__(
    "_ZN4dcfs8ReopenFdERKN7bedrock14FileDescriptorEi");
RawFd Reopen(const int &fd, int flags) {
  DataFds &fds = g_data.fds;
  if (!g_data.all_succeed) {
    Check(fd == (g_data.file == nullptr ? kRemovedFd : kSharedFd),
          "reopened-another");
    ++fds.reopens;
  }
  RawFd raw;
  raw.status = Inlined(0);
  if (Fails("reopen")) {
    absl::Status refused = Refusal();
    raw.status = Inlined(refused);
    fds.refused = CarriedErrno(refused) == EPERM;
    return raw;
  }
  if (fds.refused && (flags & O_APPEND) != 0) fds.append_only = true;
  raw.fd = fds.next;
  if (fds.next == 0) raw.fd = (flags & O_APPEND) != 0 ? kAppendFd : kPlainFd;
  Check(!IsOpen(raw.fd), "reopened-twice");
  fds.open |= Bit(raw.fd);
  g_fd_flags.at(static_cast<size_t>(raw.fd)) = flags;
  return raw;
}
// An open by the file's handle, of a file that is not open. A failure may have
// found the file gone, and the row with it (ForgetIfGone).
RawFd OpenByHandle(Context &, Request &, InodeId id, int flags) __asm__(
    "_ZN4dcfs8OpenNodeERNS_7ContextERNS_7RequestEli");
RawFd OpenByHandle(Context &, Request &, InodeId id, int flags) {
  CheckRowOf(id);
  Check(g_data.file == nullptr, "opened-though-open");
  Check(g_data.transactions == 0, "opened-in-a-transaction");
  RawFd raw;
  raw.status = Inlined(0);
  if (Fails("open")) {
    raw.status = Inlined(Refusal());
    if (Either("row-gone")) g_data.row = DataRow();
    return raw;
  }
  raw.fd = kOwnFd;
  Check(!IsOpen(raw.fd), "opened-twice");
  g_data.fds.open |= Bit(raw.fd);
  g_fd_flags.at(static_cast<size_t>(raw.fd)) = flags;
  return raw;
}
// Its argument stops owning the number (bedrock/syscalls.h).
absl::Status CloseFd(int &fd) __asm__(
    "_ZN7bedrock8syscalls5closeEONS_14FileDescriptorE");
absl::Status CloseFd(int &fd) {
  Check(IsOpen(fd), "closed-not-open");
  g_data.fds.open &= ~Bit(fd);
  fd = -1;
  if (Fails("close")) return AnyErrno();
  return absl::OkStatus();
}

// The registration for passthrough, absl::StatusOr<BackingId> as it lies in
// memory: the harness makes one, and nothing here ends it.
struct RawRegistration {
  uintptr_t status = 0;
  const void *absl_nullable device = nullptr;
  int32_t value = 0;
  bool moved_from = false;
  RawRegistration() = default;
  RawRegistration(const RawRegistration &) = default;
  RawRegistration(RawRegistration &&) = default;
  RawRegistration &operator=(const RawRegistration &) = default;
  RawRegistration &operator=(RawRegistration &&) = default;
  // NOLINTNEXTLINE(modernize-use-equals-default): it must not be trivial.
  ~RawRegistration() {}
};
RawRegistration
Register(const void *absl_nonnull device, const FileDescriptor &) __asm__(
    "_ZN4dcfs9BackingId8RegisterERKN7bedrock14FileDescriptorES4_");
RawRegistration Register(const void *absl_nonnull device,
                         const FileDescriptor &) {
  Check(g_data.all_succeed, "registered-anew");
  RawRegistration raw;
  raw.status = Inlined(0);
  raw.device = device;
  return raw;
}
void Unregister(const void *absl_nonnull) __asm__("_ZN4dcfs9BackingIdD1Ev");
void Unregister(const void *absl_nonnull) {}

// dcfs's tables of the open files and of the handles: a find answers from the
// ghost, and the hash is not run. (Found is an iterator of absl's table as it
// lies in memory: the control byte, whose sign says full, and the slot.)
struct Found {
  const signed char *absl_nullable control;
  void *absl_nullable slot;
};
constexpr signed char kFull = 1;
Found FindFile(const void *absl_nonnull, const InodeId &id) __asm__(
    "_ZN4absl12lts_2026081718container_internal12raw_hash_setINS1_17"
    "FlatHashMapPolicyIlN4dcfs4HeldINS4_11BackingFileEEEEEJEE4find"
    "IlEENS9_8iteratorERKl");
Found FindFile(const void *absl_nonnull, const InodeId &id) {
  if (id == kDataFile) {
    if (g_data.file == nullptr) return {};
    return {.control = &kFull, .slot = g_data.file};
  }
  Check(id == kOtherFile && g_data.other_file != nullptr, "find-file");
  return {.control = &kFull, .slot = g_data.other_file};
}
Found FindOpen(const void *absl_nonnull, const uint64_t &handle) __asm__(
    "_ZN4absl12lts_2026081718container_internal12raw_hash_setINS1_17"
    "FlatHashMapPolicyImN4dcfs8OpenFileEEEJEE4findImEENS7_8"
    "iteratorERKm");
Found FindOpen(const void *absl_nonnull, const uint64_t &handle) {
  if (handle == kDataHandle) {
    if (g_data.closed_amid) return {};
    return {.control = &kFull, .slot = g_data.open};
  }
  Check(handle == kOtherHandle && g_data.other_open != nullptr, "find-open");
  return {.control = &kFull, .slot = g_data.other_open};
}

// BEGIN or SAVEPOINT, `body`, and COMMIT or RELEASE.
absl::Status
DataTransaction(sqlite3::Connection &, Statements, sqlite3::Durability) __asm__(
    "_ZN7bedrock7sqlite310Connection11TransactionEN4absl12lts_2026081711"
    "FunctionRefIFNS3_6StatusEvEEENS0_10DurabilityE");
absl::Status DataTransaction(sqlite3::Connection &, Statements body,
                             sqlite3::Durability) {
  Check(!g_data.ended, "statement-after-the-end");
  if (Fails("begin")) return AnyErrno();
  DataRow before = g_data.row;
  ++g_data.transactions;
  absl::Status status = body();
  --g_data.transactions;
  bool outermost = g_data.transactions == 0;
  if (g_data.ended) Check(!status.ok(), "ended-but-ok");
  if (outermost) g_data.ended = false;
  if (!status.ok()) {
    g_data.row = before;
    return status;
  }
  // Asked before it is known whether the commit succeeds: a power cut may leave
  // the database either way.
  if (outermost) CheckTheRowIsTrue();
  if (Fails("commit")) {
    g_data.row = before;
    return AnyErrno();
  }
  return absl::OkStatus();
}
bool InATransaction(const sqlite3::Connection &) __asm__(
    "_ZNK7bedrock7sqlite310Connection13InTransactionEv");
bool InATransaction(const sqlite3::Connection &) {
  return g_data.transactions > 0 && !g_data.ended;
}

// absl::StatusOr<struct statx> as it lies in memory: which file's it is, and
// after how many changes it was read.
struct RawStatx {
  uintptr_t status;
  struct statx value;
};
RawStatx Phase3Statx(Context &, Request &, InodeId id, FdRef) __asm__(
    "_ZN4dcfs15ReadPhase3AttrsERNS_7ContextERNS_7RequestElN4absl12lts_"
    "2026081712optional_refIKN7bedrock14FileDescriptorEEE");
RawStatx Phase3Statx(Context &, Request &, InodeId id, FdRef fd) {
  CheckRowOf(id);
  Check(g_data.in_flight, "statx-after-the-mutation");
  Check(g_data.transactions == 0, "statx-in-a-transaction");
  Check(fd.has_value() && IsOpen(NumberOf(*fd)), "statx-descriptor");
  RawStatx raw = {.status = Inlined(0), .value = {}};
  raw.value.stx_mask = STATX_BASIC_STATS;
  raw.value.stx_ino = static_cast<uint64_t>(id);
  raw.value.stx_ctime.tv_sec = g_data.changes;
  if (Fails("statx")) raw.status = Inlined(AnyErrno());
  return raw;
}
// NOLINTEND(misc-use-internal-linkage)

// Phase 1: all of it, or nothing. (That it is durable before it returns is for
// the proof of the sync point's side and for formal/dcfs.tla.)
absl::StatusOr<Mutation> BeginMutation(Context &ctx,
                                       std::span<const InodeId> ids,
                                       Statements body, DirtyNeeds,
                                       std::span<const InodeId>) {
  if (Fails("phase-1")) return Refusal();
  RETURN_IF_ERROR(body());
  g_data.marked = true;
  g_data.in_flight = true;
  Mutation mutation(&ctx);
  for (InodeId id : ids) mutation.ids_.emplace_back(id, 1);
  return mutation;
}

namespace {

void CheckIsTheCapability(std::string_view name) {
  Check(name.size() == kCapabilityXattr.size(), "another-xattr");
}

}  // namespace

absl::StatusOr<Mutation> BeginAttrChange(Context &ctx, InodeId id,
                                         const SideEffectXattrs &xattrs) {
  CheckRowOf(id);
  Check(g_data.transactions == 0, "phase-1-in-a-transaction");
  Check(!g_data.marked, "phase-1-twice");
  if (xattrs.forgotten != nullptr) xattrs.forgotten->clear();
  auto forget = [&](std::string_view name) {
    CheckIsTheCapability(name);
    g_data.row.capability = CachedCapability::kUnknown;
    // (Not one that a mapping may punch: MayBePunched.)
    if (xattrs.forgotten == nullptr || Either("may-be-punched")) return;
    xattrs.forgotten->push_back(name);
  };
  InodeId ids[] = {id};
  return BeginMutation(
      ctx, ids,
      [&] {
        g_data.row.known = false;
        for (std::string_view name : xattrs.changed) forget(name);
        for (std::string_view name : xattrs.removed) {
          CheckIsTheCapability(name);
          if (g_data.row.capability != CachedCapability::kAbsent) forget(name);
        }
        return absl::OkStatus();
      },
      DirtyNeeds::kChanged);
}

// NOLINTBEGIN(readability-convert-member-functions-to-static): the class is
// dcfs's own, whose members these are.
Mutation::Mutation(Mutation &&other) noexcept
    : ctx_(other.ctx_), ids_(std::move(other.ids_)) {
  other.ctx_ = nullptr;
}
Mutation::~Mutation() {
  if (ctx_ != nullptr) End();
}
void Mutation::End() {
  g_data.in_flight = false;
  ids_.clear();
}
bool Mutation::Owns(InodeId id) const {
  Check(id == kDataFile, "owns-another");
  // (Of a removed file it is one that only moves the guards.)
  return (g_data.in_flight || g_data.removed) && g_data.owns;
}
// NOLINTEND(readability-convert-member-functions-to-static)

// No such request looks for its interrupt: it is served to its end.
absl::Status CheckInterrupted(Context &, const Request &, InterruptionPoint) {
  Check(false, "looks-for-an-interrupt");
  return absl::OkStatus();
}

// As WriteAttrs has it, but that the row of an open file is said to be current
// here where that marks it unknown: so what a request records is looked at,
// though nothing is served from it while the file is open.
absl::Status RecordPhase3Attrs(Context &, const Mutation &mutation, InodeId id,
                               const struct statx &stx) {
  CheckRowOf(id);
  Check(g_data.transactions > 0, "recorded-outside");
  Check(stx.stx_ino == static_cast<uint64_t>(id), "attributes-of-another");
  if (!mutation.Owns(id)) return absl::OkStatus();
  if (Fails("update")) return FailedStatement();
  g_data.row.known = true;
  g_data.row.read_at = static_cast<int>(stx.stx_ctime.tv_sec);
  return absl::OkStatus();
}

// A read of its own, as a fill: nothing while a mutation is in flight or where
// another came between (CanFill). harness_refresh_attrs.cc proves the function.
absl::Status RefreshAttrsFromFd(Context &, Request &, InodeId id,
                                const FileDescriptor &fd,
                                struct statx *absl_nullable) {
  CheckRowOf(id);
  Check(g_data.transactions == 0, "statx-in-a-transaction");
  Check(IsOpen(NumberOf(fd)), "statx-descriptor");
  Check(!g_data.in_flight, "refresh-before-the-end");
  if (Fails("refresh")) return AnyErrno();
  if (Either("another-came-between")) return absl::OkStatus();
  g_data.row.known = true;
  g_data.row.read_at = g_data.changes;
  return absl::OkStatus();
}

absl::StatusOr<std::optional<std::string>> ReadPhase3Xattr(
    Context &, Request &, InodeId id, std::string_view name, FdRef fd) {
  CheckRowOf(id);
  CheckIsTheCapability(name);
  Check(g_data.in_flight, "xattr-after-the-mutation");
  Check(g_data.transactions == 0, "xattr-in-a-transaction");
  Check(fd.has_value() && IsOpen(NumberOf(*fd)), "xattr-descriptor");
  if (Fails("xattr")) return AnyErrno();
  if (!g_data.capability) return std::nullopt;
  return std::string("c");
}
// (`recorded` is the std::optional<std::string> that ReadPhase3Xattr gave.)
// NOLINTBEGIN(misc-use-internal-linkage): the linker resolves the name.
absl::Status
RecordXattr(Context &, const Mutation &mutation, InodeId id, std::string_view name, const void *absl_nonnull recorded) __asm__(
    "_ZN4dcfs17RecordPhase3XattrERNS_7ContextERKNS_8MutationElNSt3__"
    "117basic_string_viewIcNS5_11char_traitsIcEEEERKNS5_8optionalINS5_"
    "12basic_stringIcS8_NS5_9allocatorIcEEEEEE");
absl::Status RecordXattr(Context &, const Mutation &mutation, InodeId id,
                         std::string_view name,
                         const void *absl_nonnull recorded) {
  CheckRowOf(id);
  CheckIsTheCapability(name);
  Check(g_data.transactions > 0, "recorded-outside");
  // (Nor one that a mapping may punch, or a dead mount's writer.)
  if (!mutation.Owns(id) || Either("not-recorded")) return absl::OkStatus();
  if (Fails("record-xattr")) return FailedStatement();
  const auto &value =
      *static_cast<const std::optional<std::string> *>(recorded);
  g_data.row.capability = value.has_value() ? CachedCapability::kPresent
                                            : CachedCapability::kAbsent;
  return absl::OkStatus();
}
// NOLINTEND(misc-use-internal-linkage)

// The calls that change the file (harness_write_file.cc proves WriteFile).
absl::StatusOr<size_t> WriteFile(const Mutation &mutation,
                                 const Credentials &caller,
                                 const FileDescriptor &fd,
                                 std::span<const char> buf, off_t offset,
                                 FileIo io) {
  int number = NumberOf(fd);
  CheckMayAsk(mutation, number, caller);
  Check(buf.data() == g_data.data && buf.size() == g_data.size &&
            offset == g_data.offset,
        "another-write");
  FileIo asked =
      (g_data.flags & O_DIRECT) != 0 ? FileIo::kDirect : FileIo::kBuffered;
  if (g_data.writeback) asked = FileIo::kWriteback;
  Check(io == asked, "another-way-to-write");
  // The descriptor treats the bytes as the program's own would.
  uint32_t of_fd =
      static_cast<uint32_t>(g_fd_flags.at(static_cast<size_t>(number)));
  constexpr uint32_t kSame = O_DIRECT | O_NOATIME;
  Check((of_fd & kSame) == (g_data.flags & kSame), "another-kind-of-write");
  return AnyCount(number);
}
absl::Status FallocateFd(const Mutation &mutation, const Credentials &caller,
                         const FileDescriptor &fd, int mode, off_t offset,
                         off_t length) {
  CheckMayAsk(mutation, NumberOf(fd), caller);
  int asked = static_cast<int>(g_data.flags);
  auto asked_length = static_cast<off_t>(g_data.size);
  Check(mode == asked && offset == g_data.offset && length == asked_length,
        "another-fallocate");
  return AnyChange(NumberOf(fd));
}
absl::StatusOr<size_t> CopyFileRangeFd(
    const Mutation &mutation, const Credentials &caller,
    const FileDescriptor &fd_in, off_t off_in, const FileDescriptor &fd_out,
    off_t off_out, size_t len, unsigned int flags) {
  // Another piece of the one copy.
  if (g_data.copy_goes_on) g_data.asked = false;
  CheckMayAsk(mutation, NumberOf(fd_out), caller);
  Check(
      NumberOf(fd_in) == (g_data.other_file != nullptr ? kOtherFd : kSharedFd),
      "copy-from-another");
  auto before = static_cast<off_t>(g_data.count);
  size_t rest = g_data.size - g_data.count;
  Check(off_in == g_data.other_offset + before &&
            off_out == g_data.offset + before && flags == g_data.flags,
        "another-copy");
  Check(len == rest || (g_data.in_pieces && len != 0 && len < rest),
        "another-length");
  // With O_APPEND it is refused (fs/read_write.c:generic_copy_file_checks,
  // Linux v6.18: EBADF), though the program's own has the flag no more.
  int number = NumberOf(fd_out);
  Check((g_fd_flags.at(static_cast<size_t>(number)) & O_APPEND) == 0,
        "copy-to-an-appending-one");
  g_data.copy_goes_on = false;
  absl::Status changed = AnyChange(number);
  if (!changed.ok()) {
    // What was copied before is the answer.
    if (g_data.count != 0) g_data.error = 0;
    return changed;
  }
  size_t copied = Any64("count");
  Assume(copied <= len);
  g_data.count += copied;
  // What was copied ends where a file may end: none is longer
  // (fs/read_write.c:generic_copy_file_checks and generic_write_check_limits,
  // Linux v6.18, by s_maxbytes, which is an loff_t. Read, not pinned).
  constexpr uint64_t kMost = std::numeric_limits<off_t>::max();
  for (int64_t offset : {g_data.offset, g_data.other_offset}) {
    Assume(
        g_data.count == 0 ||
        (offset >= 0 && g_data.count <= kMost - static_cast<uint64_t>(offset)));
  }
  g_data.copy_goes_on = copied == len && g_data.count != g_data.size;
  return copied;
}

absl::Status FsyncFd(const FileDescriptor &fd, bool datasync) {
  Check(IsOpen(NumberOf(fd)) && NumberOf(fd) == kSharedFd, "fsync-descriptor");
  Check(g_data.transactions == 0, "fsync-in-a-transaction");
  Check(g_data.synced_at < 0, "fsync-twice");
  g_data.synced_at = g_data.changes;
  g_data.synced_data_alone = datasync;
  // The kernel closes none that a request names. If one is, its error is told.
  g_data.closed_amid = Either("closed-amid");
  if (!Fails("fsync")) return absl::OkStatus();
  absl::Status failed = AnyErrno();
  g_data.sync_error = CarriedErrno(failed);
  return failed;
}
absl::Status MarkSyncFailed(Context &, InodeId id, int error) {
  CheckRowOf(id);
  Check(error == g_data.sync_error, "another-failure-marked");
  // (Kept in memory first, whatever becomes of the row.)
  g_data.failure_kept = true;
  if (Fails("mark")) return AnyErrno();
  return absl::OkStatus();
}
void NoteWriteError(Context &, InodeId id, int error) {
  Check(id == kDataFile, "failure-of-another");
  Check(error == g_data.sync_error, "another-failure-marked");
  g_data.failure_kept = true;
}
// The calls that only read.
namespace {

// Before one, on `fd`.
void CheckMayRead(int fd) {
  Check(IsOpen(fd), "descriptor-not-open");
  Check(g_data.transactions == 0, "asked-in-a-transaction");
  Check(g_data.error == 0, "asked-after-a-failure");
  int mode = g_fd_flags.at(static_cast<size_t>(fd)) & O_ACCMODE;
  Check(mode != O_WRONLY, "a-descriptor-to-write");
}

absl::Status AnswerOf(const void *absl_nonnull name) {
  if (!Fails(name)) return absl::OkStatus();
  absl::Status failed = AnyErrno();
  g_data.error = CarriedErrno(failed);
  return failed;
}

}  // namespace

// (harness_calls.cc proves it, ReadAhead, CopyFileRangeFd and FallocateFd.)
absl::StatusOr<std::string> ReadFile(const FileDescriptor &fd, size_t size,
                                     off_t offset, FileIo io) {
  int number = NumberOf(fd);
  CheckMayRead(number);
  Check(!g_data.asked, "asked-twice");
  g_data.asked = true;
  Check(size == g_data.size && offset == g_data.offset, "another-read");
  bool direct = (g_data.flags & O_DIRECT) != 0;
  Check(io == (direct ? FileIo::kDirect : FileIo::kBuffered),
        "another-way-to-read");
  uint32_t of_fd =
      static_cast<uint32_t>(g_fd_flags.at(static_cast<size_t>(number)));
  constexpr uint32_t kSame = O_DIRECT | O_NOATIME;
  Check((of_fd & kSame) == (g_data.flags & kSame), "another-kind-of-read");
  RETURN_IF_ERROR(AnswerOf("read"));
  if (g_data.at_end) return std::string();
  return std::string(1, g_data.byte);
}
absl::Status ReadAhead(const FileDescriptor &fd, size_t size, off_t offset) {
  int number = NumberOf(fd);
  CheckMayRead(number);
  Check(number == kSharedFd, "hint-to-another");
  Check(!g_data.hinted, "hinted-twice");
  g_data.hinted = true;
  Check(size == g_data.size && offset == g_data.offset, "another-hint");
  return AnswerOf("read-ahead");
}
absl::StatusOr<off_t> LseekFd(const FileDescriptor &fd, off_t offset,
                              int whence) {
  CheckMayRead(NumberOf(fd));
  ++g_data.seeks;
  g_data.sought = offset;
  g_data.whence = whence;
  RETURN_IF_ERROR(AnswerOf("seek"));
  g_data.found = static_cast<int64_t>(Any64("found"));
  Assume(g_data.found >= 0);
  return g_data.found;
}
absl::StatusOr<struct statx> StatFd(Context &, Request &,
                                    const FileDescriptor &fd) {
  CheckMayRead(NumberOf(fd));
  g_data.sized = true;
  RETURN_IF_ERROR(AnswerOf("statx"));
  struct statx stx = {};
  stx.stx_size = static_cast<uint64_t>(g_data.file_size);
  return stx;
}

// The cache's file.
namespace {

absl::Status AnyCacheAnswer(const void *absl_nonnull name) {
  Check(g_data.synced_at >= 0, "cache-before-the-fsync");
  if (!Either(name)) return absl::OkStatus();
  absl::Status failed = AnyErrno();
  g_data.cache_error = CarriedErrno(failed);
  return failed;
}

}  // namespace
}  // namespace dcfs

namespace bedrock::sqlite3 {

using ::dcfs::AnyCacheAnswer;
using ::dcfs::g_data;

// NOLINTBEGIN(readability-convert-member-functions-to-static): the class is
// bedrock's, whose members these are.
absl::Status Connection::StorageFailure() const {
  return AnyCacheAnswer("storage-failure");
}
absl::StatusOr<bool> Connection::CommittedSinceDurable() const {
  RETURN_IF_ERROR(AnyCacheAnswer("data-version"));
  return !g_data.cache_durable;
}
absl::Status Connection::MakeDurable() {
  RETURN_IF_ERROR(AnyCacheAnswer("make-durable"));
  g_data.cache_durable = true;
  return absl::OkStatus();
}
// NOLINTEND(readability-convert-member-functions-to-static)
}  // namespace bedrock::sqlite3

namespace dcfs {

int OwedWriteError(const Context &, InodeId id, uint64_t seen) {
  Check(id == kDataFile, "owed-of-another");
  Check(g_data.synced_at < 0, "owed-after-the-fsync");
  Check(seen == g_data.seen_before, "another-opens-owed");
  if (Either("owed")) g_data.owed = *GetErrnoFromStatus(AnyErrno());
  return g_data.owed;
}

// An errno, or 0: of this failure, if it is kept, or of an earlier one.
int TellWriteError(Context &, InodeId id, uint64_t &seen) {
  Check(id == kDataFile, "told-of-another");
  Check(g_data.synced_at >= 0, "told-before-the-fsync");
  Check((&seen == g_data.seen) == !g_data.closed_amid, "another-opens-seen");
  Check(seen == g_data.seen_before, "another-opens-seen");
  ++g_data.times_told;
  seen = Any64("seen");
  // (What an open is owed is kept until it is told, or closed: the file's last
  // close forgets it, if another open was told: EndWriteErrors.)
  if ((g_data.owed == 0 || g_data.closed_amid) && Either("nothing-to-tell")) {
    return 0;
  }
  g_data.told = *GetErrnoFromStatus(AnyErrno());
  return g_data.told;
}

void NoteIfRootIsRefused(Context &, const absl::Status &) {}

// NOLINTBEGIN(readability-convert-member-functions-to-static): members of a
// class of dcfs's own.
absl::StatusOr<Credentials> FuseRequest::Caller(const ProcDir &) const {
  if (Fails("caller")) return Refusal();
  return Credentials{
      .uid = g_data.caller, .gid = 0, .groups = {}, .capabilities = {}};
}

absl::Status CountReply(int error, uint64_t count) {
  Check(g_data.replies == 0, "a-second-reply");
  Check(g_data.transactions == 0, "reply-in-a-transaction");
  Check(!IsOpen(kPlainFd) && !IsOpen(kAppendFd),
        "reply-with-a-descriptor-to-write");
  ++g_data.replies;
  g_data.replied_in_flight = g_data.in_flight;
  g_data.reply_errno = error;
  g_data.reply_count = count;
  if (Fails("reply")) return AnyErrno();
  return absl::OkStatus();
}

absl::Status FuseRequest::ReplyErrno(int errnum) {
  return CountReply(errnum, 0);
}
absl::Status FuseRequest::ReplyWrite(size_t count) {
  return CountReply(0, count);
}
absl::Status FuseRequest::ReplyLseek(off_t offset) {
  return CountReply(0, static_cast<uint64_t>(offset));
}
absl::Status FuseRequest::ReplyBuf(std::string_view buf) {
  if (g_data.at_end) {
    Check(buf.empty(), "other-bytes");
  } else {
    Check(buf.size() == 1 && buf.front() == g_data.byte, "other-bytes");
  }
  return CountReply(0, buf.size());
}
// NOLINTEND(readability-convert-member-functions-to-static)

}  // namespace dcfs
