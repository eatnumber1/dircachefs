// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
// The edge of dcfs for the proofs of its steps with hidden names
// (harness_hidden_step.cc): an NFS server with three names, what dcfs keeps of
// a hidden one (HiddenFiles), OpenNode, the switch to the caller, the close of
// a descriptor, the begin and end of a Mutation, and bedrock's wrappers of the
// syscalls.
//
// The server may do a call and the client be told that it failed: a reply was
// lost, and the client sent the call again. Until the client has asked for the
// directory's attributes, it may answer with what the names held before.
#include <asm-generic/errno.h>
#include <fcntl.h>
#include <linux/stat.h>
#include <sys/types.h>

#include <cerrno>
#include <cstddef>
#include <cstdint>
#include <ctime>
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
#include "bedrock/backing_syscalls.h"
#include "bedrock/capability_set.h"
#include "bedrock/credentials.h"
#include "bedrock/fd.h"
#include "bedrock/span_of.h"
#include "bedrock/sqlite.h"
#include "bedrock/status.h"
#include "dcfs/as_caller.h"
#include "dcfs/backing.h"
#include "dcfs/context.h"
#include "dcfs/disk_wait.h"
#include "dcfs/file_handle.h"
#include "dcfs/hidden_files.h"
#include "dcfs/hidden_names.h"
#include "dcfs/metadata_cache.h"
#include "dcfs/mount_fds.h"
#include "tools/parser_proof/hidden_step_ghost.h"
#include "tools/parser_proof/io_ghost.h"

namespace dcfs {

HiddenSteps g_hidden;

namespace {

// A descriptor's number says what it is of: a directory's nodeid, or for what a
// name holds, this and Holds. Chosen: more than any nodeid of the proofs.
constexpr int kObject = 8;

int NumberOf(const FileDescriptor &fd) {
  static_assert(sizeof(fd) == sizeof(int));
  return *reinterpret_cast<const int *>(&fd);
}
FileDescriptor Numbered(int number) {
  ++g_hidden.open;
  FileDescriptor fd;
  *reinterpret_cast<int *>(&fd) = number;
  return fd;
}

// A handle's type says what it is of, as a descriptor's number does.
FileHandle HandleOf(int number) { return {.handle_type = number, .bytes = {}}; }
constexpr int kFilesNumber = kObject + static_cast<int>(Holds::kTheFile);

bool IsOn(DirFd dir, InodeId id) {
  return dir.descriptor() != nullptr && NumberOf(*dir.descriptor()) == id;
}

// Whether a step that changes nothing fails, and with what.
absl::Status MayFail(const void *absl_nonnull step) {
  g_hidden.asked = true;
  if (!Either(step)) return absl::OkStatus();
  if (g_hidden.calls > 0) g_hidden.could_not_ask = true;
  g_hidden.asking_failed = true;
  // ESTALE too: a server says so of a directory that is there, before it has
  // loaded the export.
  return AnyErrno();
}

// Whether the server has the directory `id` no more.
bool IsGone(InodeId id) { return id == kDirectory && g_hidden.directory_gone; }

// What `name` in the directory `dir` holds on the server.
Holds *absl_nullable At(DirFd dir, std::string_view name) {
  if (IsOn(dir, kDirectory) && name == kName) return &g_hidden.at_name;
  if (IsOn(dir, kDirectory) && name == kHiddenName) return &g_hidden.at_hidden;
  if (IsOn(dir, g_hidden.source_directory) && name == kSourceName) {
    return &g_hidden.at_source;
  }
  return nullptr;
}

// Before the file gets its hidden name.
void CheckMayHide() {
  Check(g_hidden.known, "hidden-though-unknown");
  Check(g_hidden.noted || (g_hidden.note_failed && g_hidden.links <= 1),
        "hidden-though-not-noted");
  Check(g_hidden.links <= 1 || g_hidden.noted_durably, "noted-too-weakly");
  Check(g_hidden.time_kept || g_hidden.times_are_none, "time-not-kept");
}

// Before the name that dcfs took from the file is the file's again.
void CheckMayGiveBack() {
  Check(g_hidden.time_kept || g_hidden.times_are_none, "time-not-kept");
  // Nobody else's file goes.
  Check(g_hidden.at_name == Holds::kNothing, "another-file-replaced");
}

void NoteHiding(bool done) {
  g_hidden.hiding_refused = !done;
  if (done) g_hidden.was_hidden = true;
  if (g_hidden.taken) Assume(done == (g_hidden.taking == Taking::kDone));
}

// Whether the server does a call, and what the client is told of it.
bool IsDone() {
  ++g_hidden.calls;
  if (g_hidden.as_caller) g_hidden.told = 0;
  return Either("done");
}
absl::Status Told(bool done) {
  if (done && !Either("reply-lost")) return absl::OkStatus();
  g_hidden.may_be_old = true;
  g_hidden.source_may_be_old = true;
  absl::Status failed = AnyErrno();
  if (g_hidden.as_caller) g_hidden.told = CarriedErrno(failed);
  return failed;
}

// The rename of a hidden name to the other one.
absl::Status MoveHidden(const Holds *absl_nullable from,
                        const Holds *absl_nullable to, unsigned int flags) {
  Check(from == &g_hidden.at_hidden && to == &g_hidden.at_source,
        "rename-of-another");
  Check(flags == 0, "flags");
  Check(!g_hidden.as_caller, "as-whom");
  Check(g_hidden.moved_known, "hidden-though-unknown");
  Check(g_hidden.noted || (g_hidden.note_failed && g_hidden.links <= 1),
        "hidden-though-not-noted");
  Check(g_hidden.links <= 1 || g_hidden.noted_durably, "noted-too-weakly");
  bool done = IsDone() && g_hidden.at_hidden != Holds::kNothing;
  if (done) {
    g_hidden.at_source = g_hidden.at_hidden;
    g_hidden.at_hidden = Holds::kNothing;
  }
  return Told(done);
}

bool IsTheHiddenName(uint64_t ino, const NameInDirectory &name) {
  return ino == kFileIno && name.directory == kDirectory &&
         name.name == kHiddenName;
}
bool IsMovedName(uint64_t ino, const NameInDirectory &name) {
  return g_hidden.moves && ino == kFileIno &&
         name.directory == g_hidden.source_directory &&
         name.name == kSourceName;
}
// Whether `name` is the one that a move gives; else it is the hidden name.
bool IsMovedNotHidden(uint64_t ino, const NameInDirectory &name) {
  bool moved = IsMovedName(ino, name);
  Check(moved || IsTheHiddenName(ino, name), "another-hidden-name");
  return moved;
}

}  // namespace

absl::StatusOr<FileDescriptor> OpenNode(Context &, Request &, InodeId id,
                                        int flags) {
  Check(!g_hidden.as_caller, "opened-as-the-caller");
  Check(flags == (O_RDONLY | O_DIRECTORY), "directory-flags");
  Check(id == kDirectory || id == g_hidden.source_directory, "directory");
  // (backing.h: a bare ESTALE of it is of an object that is gone.)
  g_hidden.may_be_gone = false;
  absl::Status may = MayFail("open");
  if (!may.ok()) {
    g_hidden.may_be_gone = CarriedErrno(may) == ESTALE;
    return may;
  }
  if (IsGone(id) && Either("open-asks")) {
    g_hidden.told_gone = true;
    return ErrnoToStatus(ESTALE, "");
  }
  // The client has it in memory yet.
  if (IsGone(id)) g_hidden.asking_failed = true;
  return Numbered(static_cast<int>(id));
}

bool MayBeGone(const absl::Status &) { return g_hidden.may_be_gone; }

// (is_gone_on_server_* prove that it says so of none that is there.)
bool IsGoneOnServer(Context &, Request &, InodeId dir) {
  Check(dir == kDirectory, "directory");
  if (IsGone(dir) && Either("gone-is-told")) {
    g_hidden.told_gone = true;
    return true;
  }
  g_hidden.asking_failed = true;
  return false;
}

absl::StatusOr<FileDescriptor> FileHandle::OpenQuietly(const MountFds &,
                                                       int flags) const {
  Check(*this == HandleOf(kDirectory), "directory");
  Check(flags == (O_RDONLY | O_DIRECTORY), "directory-flags");
  absl::Status may = MayFail("open-quietly");
  if (!may.ok()) return may;
  if (IsGone(kDirectory) && Either("open-asks")) {
    return ErrnoToStatus(ESTALE, "");
  }
  return Numbered(static_cast<int>(kDirectory));
}

absl::Status RunAsCaller(const Credentials &caller, CapabilitySet required,
                         RootCapabilities, DiskRef<void()> body) {
  Check(&caller == g_hidden.caller, "as-another");
  Check(required.ToKernel() == 0, "capabilities");
  if (Either("switch")) {
    ++g_hidden.calls;
    // The first call of the caller's is the one that hides the file.
    if (g_hidden.at_hidden == Holds::kNothing) {
      g_hidden.hiding_refused = true;
      if (g_hidden.taken) Assume(g_hidden.taking != Taking::kDone);
    }
    absl::Status failed = AnyErrno();
    g_hidden.told = CarriedErrno(failed);
    return failed;
  }
  g_hidden.as_caller = true;
  body();
  g_hidden.as_caller = false;
  return absl::OkStatus();
}

absl::StatusOr<AttrAndHandle> GetAttrAndHandle(Context &, InodeId id) {
  Check(id == kFile || id == kDirectory, "row-of-another");
  g_hidden.asked = true;
  // A row goes once dcfs hears that its object is gone. The answer is the same
  // for the row of one that is there, if it has no handle.
  if (id == kDirectory && Either("no-row-or-handle")) {
    return NotFoundErrorBuilder();
  }
  if (Either("row")) {
    if (g_hidden.calls > 0) g_hidden.could_not_ask = true;
    g_hidden.asking_failed = true;
    return AnyDatabaseError();
  }
  if (id == kDirectory) {
    return AttrAndHandle{.attr = {}, .handle = HandleOf(kDirectory)};
  }
  AttrAndHandle row = {.attr = {}, .handle = HandleOf(kFilesNumber)};
  row.attr.backing_ino = kFileIno;
  row.attr.st.st_nlink = g_hidden.links;
  return row;
}

absl::StatusOr<CachedAttr> GetAttr(Context &, InodeId id) {
  Check(id == kDirectory, "row-of-another");
  if (Either("directory-row")) return AnyDatabaseError();
  // (Its time is asked for: the row says nothing after what took the name.)
  CachedAttr row;
  row.backing_ino = kDirectoryIno;
  return row;
}

void NoteMutationRow(Context &) { g_hidden.change_noted = true; }

absl::Status MarkDirty(Context &, std::span<const InodeId> ids,
                       DirtyNeeds needs) {
  Check(ids.size() == 1 && ids.front() == kDirectory, "mark-of-another");
  Check(needs == DirtyNeeds::kChanged, "mark-of-another-kind");
  if (Either("mark")) {
    g_hidden.asking_failed = true;
    return AnyDatabaseError();
  }
  g_hidden.directory_marked = true;
  return absl::OkStatus();
}

// Phase 1: all of it, or nothing. Each Begin below says what it marks, so the
// body is not run. (That the marks are durable before it returns is for the
// proofs of the sync point.)
absl::StatusOr<Mutation> BeginMutation(Context &ctx, std::span<const InodeId>,
                                       absl::FunctionRef<absl::Status()>,
                                       DirtyNeeds, std::span<const InodeId>) {
  Check(!g_hidden.mutation_held, "two-changes-at-once");
  if (Either("phase-1")) {
    g_hidden.asking_failed = true;
    g_hidden.begin_failed = true;
    return AnyDatabaseError();
  }
  g_hidden.mutation_held = true;
  g_hidden.directory_marked = true;
  g_hidden.directory_unknown = true;
  return Mutation(&ctx);
}

// Nothing that is served could tell of the directory at the start.
Mutation BeginGuardsOnly(Context &ctx, std::span<const InodeId> ids) {
  Check(!g_hidden.gives_back_in_a_request, "guards-alone-in-a-request");
  Check(ids.size() == 1 && ids.front() == kDirectory, "mutation-of-another");
  Check(!g_hidden.mutation_held, "two-changes-at-once");
  g_hidden.mutation_held = true;
  return Mutation(&ctx);
}

absl::StatusOr<Mutation> BeginAttrChange(Context &ctx, InodeId id,
                                         const SideEffectXattrs &) {
  Check(id == kDirectory, "mutation-of-another");
  return BeginMutation(ctx, {}, [] { return absl::OkStatus(); },
                       DirtyNeeds::kChanged, {});
}

absl::StatusOr<Mutation> BeginHiddenNameChange(
    Context &ctx, std::span<const InodeId> directories, uint64_t ino) {
  Check(directories.size() == 1 && directories.front() == kDirectory &&
            ino == kFileIno,
        "mutation-of-another");
  return BeginMutation(ctx, {}, [] { return absl::OkStatus(); },
                       DirtyNeeds::kChanged, {});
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
void Mutation::End() { g_hidden.mutation_held = false; }
// NOLINTEND(readability-convert-member-functions-to-static)

absl::StatusOr<FileHandle> FileHandle::FromFd(const FileDescriptor &fd) {
  absl::Status may = MayFail("handle");
  if (!may.ok()) return may;
  return HandleOf(NumberOf(fd));
}

// What HiddenFiles does with the one hidden name there is.
// NOLINTBEGIN(readability-convert-member-functions-to-static): the class is
// dcfs's own, which has them as members.
std::string HiddenFiles::Make(const HiddenNameFile &file, int64_t id,
                              int64_t directory, uint64_t) {
  Check(file.ino == kFileIno && file.handle == HandleOf(kFilesNumber) &&
            file.directory == HandleOf(kDirectory),
        "name-of-another");
  Check(id == kFile && directory == kDirectory, "name-of-another");
  Check(!g_hidden.known, "a-second-hidden-name");
  g_hidden.known = true;
  return std::string(kHiddenName);
}
std::string MakeHiddenName(const HiddenNameKey &, const HiddenNameFile &file,
                           uint64_t) {
  Check(g_hidden.moves && file.ino == kFileIno &&
            file.handle == HandleOf(kFilesNumber) &&
            file.directory ==
                HandleOf(static_cast<int>(g_hidden.source_directory)),
        "name-of-another");
  return std::string(kSourceName);
}
// NOLINTNEXTLINE(performance-unnecessary-value-param): dcfs's own keeps it.
void HiddenFiles::Add(uint64_t ino, NameInDirectory name) {
  Check(IsMovedName(ino, name), "another-hidden-name");
  g_hidden.moved_known = true;
}
void HiddenFiles::Move(uint64_t ino, const NameInDirectory &from,
                       const NameInDirectory &to) {
  Check(IsTheHiddenName(ino, from) && IsMovedName(ino, to) &&
            g_hidden.moved_known,
        "another-hidden-name");
  g_hidden.known = false;
  g_hidden.doubted = false;
}
void HiddenFiles::Remove(uint64_t ino, const NameInDirectory &name) {
  if (IsMovedNotHidden(ino, name)) {
    g_hidden.moved_known = false;
    g_hidden.moved_doubted = false;
    return;
  }
  g_hidden.known = false;
  g_hidden.doubted = false;
  g_hidden.waits = false;
}
// NOLINTNEXTLINE(performance-unnecessary-value-param): dcfs's own keeps it.
void HiddenFiles::Doubt(uint64_t ino, NameInDirectory name) {
  bool moved = IsMovedNotHidden(ino, name);
  (moved ? g_hidden.moved_doubted : g_hidden.doubted) = true;
}
void HiddenFiles::EndDoubt(uint64_t ino, const NameInDirectory &name) {
  bool moved = IsMovedNotHidden(ino, name);
  (moved ? g_hidden.moved_doubted : g_hidden.doubted) = false;
}
void HiddenFiles::Wait(uint64_t ino, const NameInDirectory &name) {
  Check(IsTheHiddenName(ino, name), "another-hidden-name");
  g_hidden.waits = true;
}
bool HiddenFiles::MayBeOpenBy(int64_t id, const NameInDirectory &name) const {
  Check(id == kFile && name.directory == kDirectory && name.name == kName,
        "opened-by-another-name");
  return g_hidden.opened_by_name;
}
absl::Status HiddenFiles::Note(const FileHandle &directory,
                               sqlite3::Durability durability) {
  InodeId noted = g_hidden.moves ? g_hidden.source_directory : kDirectory;
  Check(directory == HandleOf(static_cast<int>(noted)), "note-of-another");
  g_hidden.note_failed = Either("note");
  if (g_hidden.note_failed) return AnyDatabaseError();
  g_hidden.noted = true;
  g_hidden.noted_durably = durability == sqlite3::Durability::kSync;
  return absl::OkStatus();
}
absl::Status HiddenFiles::Take(Unreturned taken, const FileHandle &directory) {
  Check(directory == HandleOf(kDirectory) &&
            taken.name.directory == kDirectory && taken.name.name == kName &&
            taken.hidden_name == kHiddenName && taken.ino == kFileIno,
        "note-of-another");
  Check(!unreturned_.has_value(), "a-second-taken-name");
  g_hidden.taking_failed = g_hidden.taking == Taking::kNotNoted;
  if (g_hidden.taking_failed) return AnyDatabaseError();
  g_hidden.taken = true;
  unreturned_ = std::move(taken);
  return absl::OkStatus();
}
absl::Status HiddenFiles::GiveBack() {
  Check(g_hidden.at_name != Holds::kNothing, "note-ended-too-soon");
  if (Either("give-back")) return AnyDatabaseError();
  g_hidden.taken = false;
  unreturned_.reset();
  return absl::OkStatus();
}
std::vector<NameInDirectory> HiddenFiles::DoubtedOf(uint64_t ino) const {
  std::vector<NameInDirectory> names;
  if (ino == kFileIno && g_hidden.doubted) {
    names.push_back(
        {.directory = kDirectory, .name = std::string(kHiddenName)});
  }
  return names;
}
uint64_t HiddenFiles::LinksOf(uint64_t ino) const {
  return ino == kFileIno && g_hidden.known ? 1 : 0;
}
std::optional<absl::Time> HiddenFiles::KeptTime(uint64_t ino) const {
  if (ino == kFileIno) return std::nullopt;
  Check(ino == kDirectoryIno, "time-of-another");
  if (g_hidden.time_is_given_back) g_hidden.time_kept = !times_.empty();
  if (!g_hidden.time_kept) return std::nullopt;
  return absl::FromUnixSeconds(kTimeOfPrograms);
}
void HiddenFiles::KeepTime(uint64_t ino, int64_t directory,
                           absl::Time modified) {
  Check(ino == kDirectoryIno && directory == kDirectory, "time-of-another");
  Check(modified == absl::FromUnixSeconds(kTimeOfPrograms), "another-time");
  g_hidden.time_kept = true;
  if (g_hidden.time_is_given_back) {
    times_[ino] = {.directory = directory, .modified = modified};
  }
}
void HiddenFiles::DropTime(int64_t directory) {
  Check(directory == kDirectory, "time-of-another");
  g_hidden.time_kept = false;
}
// NOLINTEND(readability-convert-member-functions-to-static)

// NOLINTBEGIN(misc-use-internal-linkage): the linker resolves the name that is
// given by `__asm__`.
using Byte = unsigned char;
// 0 if the bytes are the same, else not.
int SameBytes(const Byte *absl_nonnull one, const Byte *absl_nonnull other,
              size_t n) __asm__("bcmp");
int SameBytes(const Byte *absl_nonnull one, const Byte *absl_nonnull other,
              size_t n) {
  std::span<const Byte> left = SpanOf(one, n);
  std::span<const Byte> right = SpanOf(other, n);
  Byte differ = 0;
#pragma clang loop vectorize(disable) interleave(disable) unroll(disable)
  for (size_t i = 0; i < n; ++i) differ |= left[i] ^ right[i];
  return differ;
}

// (The real one takes a FileDescriptor, which would close itself.)
absl::Status CloseNumbered(int *absl_nonnull fd) __asm__(
    "_ZN7bedrock8syscalls5closeEONS_14FileDescriptorE");
absl::Status CloseNumbered(int *absl_nonnull fd) {
  --g_hidden.open;
  *fd = -1;
  return absl::OkStatus();
}
// NOLINTEND(misc-use-internal-linkage)

}  // namespace dcfs

namespace bedrock {

using dcfs::Check;
using dcfs::g_hidden;
using dcfs::Holds;

absl::Status BackingRenameat2(DirFd olddirfd, std::string_view oldpath,
                              DirFd newdirfd, std::string_view newpath,
                              unsigned int flags) {
  Holds *from = dcfs::At(olddirfd, oldpath);
  Holds *to = dcfs::At(newdirfd, newpath);
  if (g_hidden.moves) return dcfs::MoveHidden(from, to, flags);
  Check(from != nullptr && to != nullptr && from != to, "rename-of-another");
  dcfs::Assume(from != nullptr && to != nullptr && from != to);
  Check(flags == 0, "flags");
  bool hides = to == &g_hidden.at_hidden;
  bool gives_back = from == &g_hidden.at_hidden;
  Check(g_hidden.as_caller != gives_back, "as-whom");
  if (hides) {
    Check(from == &g_hidden.at_name, "rename-of-another");
    dcfs::CheckMayHide();
    Check(!g_hidden.is_replaced || g_hidden.taken, "taken-unnoted");
    // (A run that found one looks no further.)
    dcfs::Assume(!g_hidden.is_replaced || g_hidden.taken);
  } else {
    Check(to == &g_hidden.at_name, "rename-of-another");
    if (gives_back) dcfs::CheckMayGiveBack();
    Check(!gives_back || !g_hidden.settles || g_hidden.mutation_held,
          "renamed-without-a-mutation");
  }
  bool done = dcfs::IsDone() && *from != Holds::kNothing;
  if (hides) dcfs::NoteHiding(done);
  if (done) {
    *to = *from;
    *from = Holds::kNothing;
  }
  return dcfs::Told(done);
}

absl::Status BackingLinkat(DirFd olddirfd, std::string_view oldpath,
                           DirFd newdirfd, std::string_view newpath,
                           int flags) {
  Check(dcfs::At(olddirfd, oldpath) == &g_hidden.at_name &&
            dcfs::At(newdirfd, newpath) == &g_hidden.at_hidden,
        "link-of-another");
  Check(flags == 0, "flags");
  Check(!g_hidden.as_caller, "as-whom");
  dcfs::CheckMayHide();
  bool done = dcfs::IsDone();
  g_hidden.hiding_refused = g_hidden.link_refused = !done;
  if (done) {
    g_hidden.at_hidden = g_hidden.at_name;
    g_hidden.was_hidden = true;
  }
  return dcfs::Told(done);
}

absl::Status BackingUnlinkat(DirFd dirfd, std::string_view path, int flags) {
  Check(dcfs::At(dirfd, path) == &g_hidden.at_hidden, "unlink-of-another");
  Check(flags == 0, "flags");
  Check(!g_hidden.as_caller, "as-whom");
  bool there = g_hidden.at_hidden != Holds::kNothing;
  bool done = dcfs::IsDone() && there;
  if (done) g_hidden.at_hidden = Holds::kNothing;
  absl::Status told = dcfs::Told(done);
  if (g_hidden.directory_gone && dcfs::Either("unlink-asks")) {
    told = ErrnoToStatus(ESTALE, "");
  }
  // The server says so only of a name that is not there.
  g_hidden.said_gone = !told.ok() && dcfs::CarriedErrno(told) == ENOENT;
  dcfs::Assume(!g_hidden.said_gone || g_hidden.at_hidden == Holds::kNothing);
  return told;
}

absl::StatusOr<FileDescriptor> BackingOpenat(DirFd dirfd,
                                             std::string_view pathname,
                                             int flags, mode_t) {
  Holds *held = dcfs::At(dirfd, pathname);
  Check(held != nullptr, "look-at-another");
  dcfs::Assume(held != nullptr);
  Check(flags == (O_PATH | O_NOFOLLOW), "openat-flags");
  Check(held == &g_hidden.at_source ? !g_hidden.source_may_be_old
                                    : !g_hidden.may_be_old,
        "believed-the-client");
  if (dcfs::Either("openat")) {
    absl::Status failed = dcfs::AnyErrno();
    dcfs::Assume(dcfs::CarriedErrno(failed) != ENOENT);
    g_hidden.asking_failed = true;
    if (g_hidden.calls > 0) g_hidden.could_not_ask = true;
    return failed;
  }
  if (*held == Holds::kNothing) return ErrnoToStatus(ENOENT, "openat");
  return dcfs::Numbered(dcfs::kObject + static_cast<int>(*held));
}

absl::StatusOr<struct statx> BackingStatx(DirFd dirfd, std::string_view path,
                                          int flags, unsigned int) {
  Check(path.empty() && (flags & AT_EMPTY_PATH) != 0, "statx-of-a-path");
  Check(dcfs::IsOn(dirfd, dcfs::kDirectory) ||
            dcfs::IsOn(dirfd, g_hidden.source_directory) ||
            (g_hidden.moves && dcfs::IsOn(dirfd, dcfs::kFilesNumber)),
        "statx-of-another");
  absl::Status may = dcfs::MayFail("statx");
  if (!may.ok()) return may;
  if ((flags & AT_STATX_FORCE_SYNC) != 0) {
    if (dcfs::IsOn(dirfd, dcfs::kDirectory) && dcfs::IsGone(dcfs::kDirectory)) {
      return ErrnoToStatus(ESTALE, "");
    }
    if (dcfs::IsOn(dirfd, dcfs::kDirectory)) g_hidden.may_be_old = false;
    if (dcfs::IsOn(dirfd, g_hidden.source_directory)) {
      g_hidden.source_may_be_old = false;
    }
  }
  struct statx stx = {};
  stx.stx_ino = dcfs::kDirectoryIno;
  stx.stx_mtime.tv_sec = g_hidden.directory_time;
  stx.stx_nlink = g_hidden.links;
  return stx;
}

absl::Status BackingUtimensat(DirFd fd, std::string_view path,
                              const struct timespec times[2], int flags) {
  Check(path.empty() && flags == AT_EMPTY_PATH, "times-of-a-path");
  Check(dcfs::IsOn(fd, dcfs::kDirectory), "times-of-another");
  Check(!g_hidden.as_caller, "as-whom");
  std::span<const struct timespec> given = SpanOf(times, 2);
  Check(given[0].tv_nsec == UTIME_OMIT, "access-time-changed");
  Check(given[1].tv_sec == dcfs::kTimeOfPrograms && given[1].tv_nsec == 0,
        "another-time");
  Check(g_hidden.directory_marked, "changed-though-unmarked");
  Check(g_hidden.directory_unknown, "changed-though-known");
  Check(g_hidden.mutation_held, "changed-after-the-mutation");
  if (dcfs::Either("put-time-back")) return dcfs::AnyErrno();
  g_hidden.directory_time = dcfs::kTimeOfPrograms;
  g_hidden.time_was_put = true;
  return absl::OkStatus();
}

}  // namespace bedrock
