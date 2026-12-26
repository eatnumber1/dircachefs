// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
// The counts of a file's opens (dcfs/dir_cache_fs.cc: Open, as it is, with
// OpenInode, MakeBackingFile, ReopenToWrite, CountWriter, BeginWriting,
// GiveBackFailedOpen and ReconcileHold), for crux-llvm, over the stubs of the
// descriptors, of the registration for passthrough, of the metadata cache and
// of the reply (open_stubs.cc).
//
// Proved, whatever fails, for any flags, for the first open of a file and for
// one beside any number of others, of which any number may write:
// - a granted open is counted once, among the writers exactly if it may write;
//   it has its handle's entry, and the reply names the registration there is;
// - a failed one is counted nowhere, its handle has no entry, the registration
//   is as it was, and so is the hold's row, unless the open found the object
//   gone: then both its rows are;
// - dcfs has open the descriptor that the opens share and at most one to write
//   with, the latter only while there is a writer, and nothing else: none is
//   lost and none is closed twice;
// - the file is in Context::open_for_write exactly while an open may write, and
//   in Context::open_files while one is there;
// - a granted open of a file with a row has its hold's row, and one that may
//   write has marked the file before (BeginWrites), then dropped the kernel's
//   attributes, and has made it a written file, but for a removed object, whose
//   row, if it is back, ReinstateInode marked.
//
// An open whose reply fails stays counted: the connection is gone then, and no
// release comes for any open (EndOpensNoProgramHas ends them).
//
// Assumed, by reading dcfs: a file open for writing, or a removed object whose
// row is back, has its hold's row (BeginWrites, ReinstateInode); fewer than
// 2^30 opens.
//
// Not covered:
// - Create, Tmpfile and their undo;
// - the flags that a descriptor is opened with, and which writer's is kept
//   (O_APPEND, access mode 3);
// - what else an open remembers: before_writes, write_errors_seen, sync_flags,
//   source_read_only_at_start;
// - Context::unmarked_holds after the open;
// - another id than this one, whose hash crux would have to follow;
// - that each stub is what its function does.

#include <fcntl.h>

#include <cstdint>
#include <optional>
#include <type_traits>
#include <utility>

#include "absl/random/random.h"
#include "absl/status/status.h"
#include "absl/status/statusor.h"
#include "absl/time/time.h"
#include "bedrock/fd.h"
#include "dcfs/backing.h"
#include "dcfs/context.h"
#include "dcfs/dir_cache_fs.h"
#include "dcfs/metadata_cache.h"
#include "dcfs/protocol_events.h"
#include "dcfs/sqlite.h"
#include "fusewire/fuse_request.h"
#include "fusewire/kernel_cache.h"
#include "tools/parser_proof/io_ghost.h"
#include "tools/parser_proof/open_ghost.h"

namespace dcfs {
namespace {

// DirCacheFS's private members: an explicit instantiation may name them
// ([temp.spec.general]).
template <typename Tag, auto kMember>
struct Expose {
  friend constexpr auto MemberOf(Tag) { return kMember; }
};

struct BackingFilesTag {};
constexpr auto MemberOf(BackingFilesTag);
template struct Expose<BackingFilesTag, &DirCacheFS::backing_files_>;
auto &BackingFiles(DirCacheFS &fs) { return fs.*MemberOf(BackingFilesTag()); }

struct OpenFilesTag {};
constexpr auto MemberOf(OpenFilesTag);
template struct Expose<OpenFilesTag, &DirCacheFS::open_files_>;
auto &OpenFiles(DirCacheFS &fs) { return fs.*MemberOf(OpenFilesTag()); }

struct OpenFilesHeldTag {};
constexpr auto MemberOf(OpenFilesHeldTag);
template struct Expose<OpenFilesHeldTag, &DirCacheFS::open_files_held_>;
auto &OpenFilesHeld(DirCacheFS &fs) { return fs.*MemberOf(OpenFilesHeldTag()); }

struct OpenForWriteTag {};
constexpr auto MemberOf(OpenForWriteTag);
template struct Expose<OpenForWriteTag, &DirCacheFS::open_for_write_>;
auto &OpenForWrite(DirCacheFS &fs) { return fs.*MemberOf(OpenForWriteTag()); }

struct WrittenTag {};
constexpr auto MemberOf(WrittenTag);
template struct Expose<WrittenTag, &DirCacheFS::written_>;
auto &Written(DirCacheFS &fs) { return fs.*MemberOf(WrittenTag()); }

struct RemovedObjectsTag {};
constexpr auto MemberOf(RemovedObjectsTag);
template struct Expose<RemovedObjectsTag, &DirCacheFS::removed_>;
auto &RemovedObjects(DirCacheFS &fs) {
  return fs.*MemberOf(RemovedObjectsTag());
}

struct UnmarkedHoldsTag {};
constexpr auto MemberOf(UnmarkedHoldsTag);
template struct Expose<UnmarkedHoldsTag, &DirCacheFS::unmarked_holds_>;
auto &UnmarkedHolds(DirCacheFS &fs) { return fs.*MemberOf(UnmarkedHoldsTag()); }

struct SharedFdOfTag {};
constexpr auto MemberOf(SharedFdOfTag);
template struct Expose<SharedFdOfTag, &DirCacheFS::SharedFdOf>;

// A T that is never constructed, for a reference that nothing looks behind, or
// never destroyed, for one whose destructor is no part of the proof.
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

// Concrete: crux cannot follow a table's hash of any id.
constexpr InodeId kId = 7;

class Kernel final : public KernelCache {
 public:
  absl::Status DropAttributes(uint64_t) override {
    g_open.dropped = true;
    g_open.marked_when_dropped = g_open.marked;
    if (Either("drop")) return AnyErrno();
    return absl::OkStatus();
  }
};

// One that is open, from the stub that opens the file.
FileDescriptor NewDescriptor(Context &ctx) {
  g_open.all_succeed = true;
  absl::StatusOr<FileDescriptor> made = OpenNodeToServe(ctx, kId, O_RDONLY);
  g_open.all_succeed = false;
  return *std::move(made);
}

// The file as it is before the open.
struct Before {
  int refs = 0;
  int writable_refs = 0;
  bool removed = false;
  bool written = false;
  bool held_on = false;
  // Its hold has a row.
  bool held = false;
  KernelHeld kernel;
};

// Any number of opens, and what dcfs has for them.
void OpenAlready(Context &ctx, DirCacheFS &fs, const FileDescriptor &device,
                 Before &before) {
  constexpr int kMost = 1 << 30;
  before.refs = static_cast<int>(Any32("refs"));
  before.writable_refs = static_cast<int>(Any32("writable-refs"));
  Assume(before.refs > 0 && before.refs < kMost);
  Assume(before.writable_refs >= 0 && before.writable_refs <= before.refs);
  FileDescriptor object = NewDescriptor(ctx);
  std::optional<BackingId> registration;
  absl::StatusOr<BackingId> registered = BackingId::Register(device, object);
  if (registered.ok()) registration.emplace(*std::move(registered));
  using File = std::remove_reference_t<decltype(BackingFiles(fs))>::mapped_type;
  File file{.fd = std::move(object),
            .backing_id = std::move(registration),
            .writable_refs = before.writable_refs,
            .refs = before.refs};
  bool writes = before.writable_refs > 0;
  if (writes && Either("has-write-fd")) {
    file.write_fd = NewDescriptor(ctx);
    file.write_fd_appends = Either("appends");
  }
  BackingFiles(fs).emplace(kId, std::move(file));
  if (writes) OpenForWrite(fs).insert(kId);
}

// Any state (with OTHERS, of a file that is open) of the file's rows and of
// dcfs's tables.
Before AnyFile(Context &ctx, DirCacheFS &fs, const FileDescriptor &device) {
  Before before;
  if (OTHERS) OpenAlready(ctx, fs, device, before);
  bool writes = before.writable_refs > 0;
  before.removed = Either("removed");
  if (before.removed) {
    RemovedObjects(fs).Keep(kId, {.row = {}, .fd = NewDescriptor(ctx)});
  }
  before.written = !before.removed && (writes || Either("written"));
  if (before.written) Written(fs).Add(kId);
  // A last release that failed leaves the file held.
  before.held_on = before.refs > 0 || Either("held-on");
  if (before.held_on) OpenFilesHeld(fs).insert(kId);
  if (before.held_on && Either("unmarked")) UnmarkedHolds(fs).insert(kId);
  g_open.exists = Either("exists");
  g_open.held = g_open.exists && Either("held");
  if (g_open.exists && (writes || before.removed)) Assume(g_open.held);
  before.held = g_open.held;
  before.kernel = g_open.kernel;
  return before;
}

void CheckGranted(DirCacheFS &fs, const Before &before, const SharedFd &now,
                  bool writes) {
  Check(now.refs == before.refs + 1, "refs");
  Check(now.writable_refs == before.writable_refs + (writes ? 1 : 0),
        "writable-refs");
  auto entry = OpenFiles(fs).find(g_open.handle);
  Check(entry != OpenFiles(fs).end(), "no-handle");
  if (entry != OpenFiles(fs).end()) {
    Check(entry->second.ino == kId && entry->second.writable == writes,
          "the-handles-file");
  }
  Check(g_open.with_backing_id == g_open.kernel.registered,
        "reply-registration");
  Check(g_open.held == g_open.exists, "granted-without-a-hold");
  if (!writes) return;
  Check(before.removed || g_open.marked, "not-marked");
  Check(before.removed || Written(fs).Contains(kId), "not-a-written-file");
  Check(g_open.dropped && g_open.marked_when_dropped == g_open.marked,
        "dropped-before-the-mark");
}

void CheckFailed(DirCacheFS &fs, const Before &before, const SharedFd &now) {
  Check(now.refs == before.refs && now.writable_refs == before.writable_refs,
        "failed-open-counted");
  Check(OpenFiles(fs).empty(), "failed-opens-handle");
  Check(g_open.kernel.registered == before.kernel.registered,
        "failed-registration");
  Check(Written(fs).Contains(kId) == before.written, "failed-written-file");
  // (One that joins others may write a row that was missing.)
  bool forgotten = !g_open.exists && !g_open.held;
  Check(g_open.held == before.held || forgotten ||
            (before.refs > 0 && g_open.held),
        "failed-opens-hold");
}

void Prove() {
  g_open.id = kId;
  Storage<sqlite3::Connection> db;
  Storage<std::remove_reference_t<decltype(Context::mounts)>> mounts;
  Storage<absl::BitGen> numbers;
  Storage<Context> ctx;
  Kernel kernel;
  ProtocolEvents events;
  new (&ctx.value)
      Context{.db = db.value, .mounts = mounts.value, .rng = numbers.value};
  ctx.value.kernel_cache = &kernel;
  ctx.value.events = &events;
  ctx.value.now = [] { return absl::UnixEpoch(); };
  ctx.value.filesystem.flushes_at_close = Either("flushes");
  ctx.value.filesystem.has_inode_flags = Either("flags");
  Storage<DirCacheFS::Options> options;
  new (&options.value) DirCacheFS::Options();
  options.value.max_held_fds = 1;
  Storage<DirCacheFS> storage;
  DirCacheFS &fs = *new (&storage.value)
                       DirCacheFS(ctx.value, options.value, absl::UnixEpoch());
  FileDescriptor device;
  fs.set_device(device);
  Before before = AnyFile(ctx.value, fs, device);

  Storage<FuseRequest> request;
  uint32_t flags = Any32("open-flags");
  bool writes = (flags & O_ACCMODE) != O_RDONLY;
  absl::Status answer = fs.Open(request.value, kId, {.flags = flags});

  SharedFd now = (fs.*MemberOf(SharedFdOfTag()))(kId);
  bool granted = g_open.replies > 0;
  Check(g_open.replies == 1 || !answer.ok(), "no-reply");
  if (granted) {
    CheckGranted(fs, before, now, writes);
  } else {
    CheckFailed(fs, before, now);
  }
  Check(now.held == (now.refs > 0), "entry");
  bool has_write_fd = now.write_fd != SharedFd::WriteFd::kNone;
  Check(!has_write_fd || now.writable_refs > 0, "write-descriptor");
  Check(g_open.kernel.open == (now.held ? 1 : 0) + (has_write_fd ? 1 : 0) +
                                  (before.removed ? 1 : 0),
        "descriptors");
  Check(OpenForWrite(fs).contains(kId) == (now.writable_refs > 0),
        "open-for-write");
  Check(OpenFilesHeld(fs).contains(kId) == (granted || before.held_on),
        "open-files");
#ifdef VACUITY_ACCEPT
  if (answer.ok() && writes) Check(false, "vacuity-accept");
#endif
#ifdef VACUITY_REFUSE
  if (!granted && writes && g_open.phase_1_failed) {
    Check(false, "vacuity-refuse");
  }
#endif
}

}  // namespace
}  // namespace dcfs

int main() {
  dcfs::Prove();
  return 0;
}
