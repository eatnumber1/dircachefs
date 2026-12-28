// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
// A DirCacheFS with one file, in any state that its counts of opens allow: what
// the proofs of an open and of a release begin with (harness_open_file.cc,
// harness_release_file.cc). Its tables are its own, reached by name.

#ifndef TOOLS_PARSER_PROOF_OPEN_FILE_STATE_H_
#define TOOLS_PARSER_PROOF_OPEN_FILE_STATE_H_

#include <fcntl.h>

#include <array>
#include <cstddef>
#include <cstdint>
#include <optional>
#include <type_traits>
#include <utility>

#include "absl/random/random.h"
#include "absl/status/status.h"
#include "absl/status/statusor.h"
#include "absl/time/time.h"
#include "bedrock/fd.h"
#include "bedrock/sqlite.h"
#include "dcfs/backing.h"
#include "dcfs/cache_mark.h"
#include "dcfs/context.h"
#include "dcfs/dir_cache_fs.h"
#include "dcfs/file_holds.h"
#include "dcfs/metadata_cache.h"
#include "dcfs/open_files.h"
#include "dcfs/pending_deletes.h"
#include "dcfs/protocol_events.h"
#include "dcfs/written_files.h"
#include "fusewire/fuse_request.h"
#include "fusewire/fuse_wire.h"
#include "fusewire/kernel_cache.h"
#include "tools/parser_proof/io_ghost.h"
#include "tools/parser_proof/open_ghost.h"

namespace dcfs {

// DirCacheFS's private members: an explicit instantiation may name them
// ([temp.spec.general]).
template <typename Tag, auto kMember>
struct Expose {
  friend constexpr auto MemberOf(Tag) { return kMember; }
};

struct OpenFilesTag {};
constexpr auto MemberOf(OpenFilesTag);
template struct Expose<OpenFilesTag, &DirCacheFS::open_files_>;

struct BackingFilesTag {};
constexpr auto MemberOf(BackingFilesTag);
template struct Expose<BackingFilesTag, &OpenFiles::files_>;
inline auto &BackingFiles(DirCacheFS &fs) {
  return (fs.*MemberOf(OpenFilesTag())).*MemberOf(BackingFilesTag());
}

// The open files, by handle.
struct OpensTag {};
constexpr auto MemberOf(OpensTag);
template struct Expose<OpensTag, &OpenFiles::opens_>;
inline auto &Opens(DirCacheFS &fs) {
  return (fs.*MemberOf(OpenFilesTag())).*MemberOf(OpensTag());
}

struct HoldsTag {};
constexpr auto MemberOf(HoldsTag);
template struct Expose<HoldsTag, &DirCacheFS::holds_>;

struct OpenFilesHeldTag {};
constexpr auto MemberOf(OpenFilesHeldTag);
template struct Expose<OpenFilesHeldTag, &FileHolds::held_>;
inline auto &OpenFilesHeld(DirCacheFS &fs) {
  return (fs.*MemberOf(HoldsTag())).*MemberOf(OpenFilesHeldTag());
}

struct OpenForWriteTag {};
constexpr auto MemberOf(OpenForWriteTag);
template struct Expose<OpenForWriteTag, &FileHolds::writing_>;
inline auto &OpenForWrite(DirCacheFS &fs) {
  return (fs.*MemberOf(HoldsTag())).*MemberOf(OpenForWriteTag());
}

struct WrittenTag {};
constexpr auto MemberOf(WrittenTag);
template struct Expose<WrittenTag, &DirCacheFS::written_>;
inline auto &Written(DirCacheFS &fs) { return fs.*MemberOf(WrittenTag()); }

// How many written files hold a descriptor.
struct HeldCountTag {};
constexpr auto MemberOf(HeldCountTag);
template struct Expose<HeldCountTag, &WrittenFiles::held_>;
inline size_t &HeldCount(DirCacheFS &fs) {
  return Written(fs).*MemberOf(HeldCountTag());
}

struct RemovedObjectsTag {};
constexpr auto MemberOf(RemovedObjectsTag);
template struct Expose<RemovedObjectsTag, &DirCacheFS::removed_>;
inline auto &RemovedObjects(DirCacheFS &fs) {
  return fs.*MemberOf(RemovedObjectsTag());
}

struct UnmarkedHoldsTag {};
constexpr auto MemberOf(UnmarkedHoldsTag);
template struct Expose<UnmarkedHoldsTag, &FileHolds::unmarked_>;
inline auto &UnmarkedHolds(DirCacheFS &fs) {
  return (fs.*MemberOf(HoldsTag())).*MemberOf(UnmarkedHoldsTag());
}

struct DeletesTag {};
constexpr auto MemberOf(DeletesTag);
template struct Expose<DeletesTag, &DirCacheFS::deletes_>;

struct RefusedDeletesTag {};
constexpr auto MemberOf(RefusedDeletesTag);
template struct Expose<RefusedDeletesTag, &PendingDeletes::refused_>;
inline auto &RefusedDeletes(DirCacheFS &fs) {
  return (fs.*MemberOf(DeletesTag())).*MemberOf(RefusedDeletesTag());
}

struct UnreadRemovalsTag {};
constexpr auto MemberOf(UnreadRemovalsTag);
template struct Expose<UnreadRemovalsTag, &PendingDeletes::unread_>;
inline auto &UnreadRemovals(DirCacheFS &fs) {
  return (fs.*MemberOf(DeletesTag())).*MemberOf(UnreadRemovalsTag());
}

// The kernel's lookups of each inode.
struct LifetimesTag {};
constexpr auto MemberOf(LifetimesTag);
template struct Expose<LifetimesTag, &DirCacheFS::lookups_>;
struct LookupCountsTag {};
constexpr auto MemberOf(LookupCountsTag);
template struct Expose<LookupCountsTag, &DaemonLifetimes::lookups_>;
inline auto &LookupCounts(DirCacheFS &fs) {
  return (fs.*MemberOf(LifetimesTag())).*MemberOf(LookupCountsTag());
}

// The inodes of which a time that is no time was told.
struct WarnedTag {};
constexpr auto MemberOf(WarnedTag);
template struct Expose<WarnedTag, &DirCacheFS::bad_time_warned_>;
inline auto &BadTimeWarned(DirCacheFS &fs) { return fs.*MemberOf(WarnedTag()); }

struct OptionsTag {};
constexpr auto MemberOf(OptionsTag);
template struct Expose<OptionsTag, &DirCacheFS::opts_>;
inline auto &OptionsOf(DirCacheFS &fs) { return fs.*MemberOf(OptionsTag()); }

struct SharedFdOfTag {};
constexpr auto MemberOf(SharedFdOfTag);
template struct Expose<SharedFdOfTag, &DirCacheFS::SharedFdOf>;
inline SharedFd SharedFdOf(DirCacheFS &fs, InodeId id) {
  return (fs.*MemberOf(SharedFdOfTag()))(id);
}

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
inline constexpr InodeId kId = 7;
// The directory of a new file.
inline constexpr InodeId kParent = 1;

// A request that names something in kParent, with nothing else of it set.
struct RequestHeaderTag {};
constexpr auto MemberOf(RequestHeaderTag);
template struct Expose<RequestHeaderTag, &FuseRequest::header_>;
class NamedRequest {
 public:
  NamedRequest() {
    new (&(value().*MemberOf(RequestHeaderTag())))
        RequestHeader{.nodeid = kParent};
  }
  FuseRequest &value() { return request_.value; }

 private:
  Storage<FuseRequest> request_;
};

// The cache's mark, of which only Remove, a stub (open_stubs.cc), and IsGone
// are called: that reads a zero, false, and decides only what is logged.
union Mark {
  Mark() : zeros() {}
  Mark(const Mark &) = delete;
  Mark &operator=(const Mark &) = delete;
  Mark(Mark &&) = delete;
  Mark &operator=(Mark &&) = delete;
  ~Mark() {}
  std::array<std::byte, sizeof(CacheMark)> zeros;
  CacheMark value;
};

class Kernel final : public KernelCache {
 public:
  absl::Status DropAttributes(uint64_t inode) override;
};

// One that is open, from the stub that opens the file.
inline FileDescriptor NewDescriptor(Context &ctx, int flags = O_RDONLY) {
  g_open.all_succeed = true;
  absl::StatusOr<FileDescriptor> made = OpenNodeToServe(ctx, kId, flags);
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
  bool exists = false;
  // Its hold has a row.
  bool held = false;
  // No read moves an access time: noatime, where the mount decides.
  bool reads_move_nothing = false;
  KernelHeld kernel;
};

// Any number of opens, and what dcfs has for them.
inline void OpenAlready(Context &ctx, DirCacheFS &fs,
                        const FileDescriptor &device, Before &before) {
  constexpr int kMost = 1 << 30;
  before.refs = static_cast<int>(Any32("refs"));
  before.writable_refs = static_cast<int>(Any32("writable-refs"));
  Assume(before.refs > 0 && before.refs < kMost);
  Assume(before.writable_refs >= 0 && before.writable_refs <= before.refs);
  FileDescriptor object = NewDescriptor(ctx);
  std::optional<BackingId> registration;
  absl::StatusOr<BackingId> registered = BackingId::Register(device, object);
  if (registered.ok()) registration.emplace(*std::move(registered));
  BackingFile file{.fd = std::move(object),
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

// Any state (with `others`, of a file that is open) of the file's rows and of
// dcfs's tables.
inline Before AnyFile(Context &ctx, DirCacheFS &fs,
                      const FileDescriptor &device, bool others) {
  Before before;
  if (others) OpenAlready(ctx, fs, device, before);
  bool writes = before.writable_refs > 0;
  before.removed = Either("removed");
  if (before.removed) {
    RemovedObjects(fs).Keep(kId, {.row = {}, .fd = NewDescriptor(ctx, O_PATH)});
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
  g_open.mutation_row = g_open.exists && Either("mutation-row");
  g_open.mark_gone = Either("mark-gone");
  before.reads_move_nothing =
      ctx.atime == AtimePolicy::kNever && ctx.filesystem.mount_flags_rule_atime;
  before.exists = g_open.exists;
  before.held = g_open.held;
  before.kernel = g_open.kernel;
  return before;
}

// The DirCacheFS, whose end is no part of a proof. At most `max_held` written
// files may hold a descriptor.
class World {
 public:
  explicit World(size_t max_held = 1) {
    g_open.id = kId;
    new (&ctx_.value) Context{
        .db = db_.value, .mounts = mounts_.value, .rng = numbers_.value};
    ctx().kernel_cache = &kernel_;
    ctx().events = &events_;
    ctx().mark = &mark_.value;
    ctx().now = [] { return absl::UnixEpoch(); };
    if (Either("noatime")) ctx().atime = AtimePolicy::kNever;
    ctx().filesystem.mount_flags_rule_atime = Either("mount-flags-rule");
    ctx().filesystem.flushes_at_close = Either("flushes");
    ctx().filesystem.has_inode_flags = Either("flags");
    new (&options_.value) DirCacheFS::Options();
    options_.value.max_held_fds = max_held;
    new (&fs_.value) DirCacheFS(ctx(), options_.value, absl::UnixEpoch());
    fs().set_device(device_);
  }
  World(const World &) = delete;
  World &operator=(const World &) = delete;
  World(World &&) = delete;
  World &operator=(World &&) = delete;
  ~World() = default;

  Context &ctx() { return ctx_.value; }
  DirCacheFS &fs() { return fs_.value; }
  const FileDescriptor &device() const { return device_; }

 private:
  Storage<sqlite3::Connection> db_;
  Storage<std::remove_reference_t<decltype(Context::mounts)>> mounts_;
  Storage<absl::BitGen> numbers_;
  Storage<Context> ctx_;
  Mark mark_;
  Kernel kernel_;
  ProtocolEvents events_;
  Storage<DirCacheFS::Options> options_;
  Storage<DirCacheFS> fs_;
  FileDescriptor device_;
};

}  // namespace dcfs

#endif  // TOOLS_PARSER_PROOF_OPEN_FILE_STATE_H_
