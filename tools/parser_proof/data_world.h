// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
// A DirCacheFS with a file open, in any state a request on its data may find,
// for the harnesses over data_stubs.cc.
#ifndef TOOLS_PARSER_PROOF_DATA_WORLD_H_
#define TOOLS_PARSER_PROOF_DATA_WORLD_H_

#include <fcntl.h>

#include <optional>
#include <string_view>
#include <type_traits>
#include <utility>

#include "absl/base/nullability.h"
#include "absl/random/random.h"
#include "absl/time/time.h"
#include "bedrock/fd.h"
#include "bedrock/sqlite.h"
#include "dcfs/backing.h"
#include "dcfs/change_clock.h"
#include "dcfs/context.h"
#include "dcfs/dir_cache_fs.h"
#include "dcfs/file_holds.h"
#include "dcfs/held.h"
#include "dcfs/metadata_cache.h"
#include "dcfs/open_files.h"
#include "dcfs/protocol_events.h"
#include "dcfs/testonly/assert_may_wait_for_disk.h"
#include "tools/parser_proof/data_ghost.h"
#include "tools/parser_proof/io_ghost.h"

namespace dcfs {

// DirCacheFS's private members: an explicit instantiation may name them
// ([temp.spec.general]).
template <typename Tag, auto kMember>
struct Expose {
  friend constexpr auto MemberOf(Tag) { return kMember; }
};

// The slots of the tables of OpenFiles.
struct BackingFilesTag {};
constexpr auto MemberOf(BackingFilesTag);
template struct Expose<BackingFilesTag, &OpenFiles::files_>;
using FileSlot =
    std::remove_reference_t<decltype(std::declval<OpenFiles &>().*
                                     MemberOf(BackingFilesTag()))>::value_type;

struct OpensTag {};
constexpr auto MemberOf(OpensTag);
template struct Expose<OpensTag, &OpenFiles::opens_>;
using OpenSlot =
    std::remove_reference_t<decltype(std::declval<OpenFiles &>().*
                                     MemberOf(OpensTag()))>::value_type;

struct HoldsTag {};
constexpr auto MemberOf(HoldsTag);
template struct Expose<HoldsTag, &DirCacheFS::holds_>;
struct OpenForWriteTag {};
constexpr auto MemberOf(OpenForWriteTag);
template struct Expose<OpenForWriteTag, &FileHolds::writing_>;

struct RemovedObjectsTag {};
constexpr auto MemberOf(RemovedObjectsTag);
template struct Expose<RemovedObjectsTag, &DirCacheFS::removed_>;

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

class World {
 public:
  // The file is open, once or more, and the other too if `two`.
  DirCacheFS &Start(bool two) {
    g_data.all_succeed = true;
    new (&ctx_.value) Context{
        .db = db_.value, .mounts = mounts_.value, .rng = numbers_.value};
    ctx_.value.events = &events_;
    ctx_.value.kernel_cache = &TheKernel();
    ctx_.value.filesystem.flushes_at_close = Either("flushes");
    static constexpr std::string_view kXattrs[] = {kCapabilityXattr};
    g_data.in_pieces = may_copy_in_pieces_ && Either("in-pieces");
    ctx_.value.filesystem.copy_ends_at_a_signal = g_data.in_pieces;
    if (flags_change_the_xattr_) {
      ctx_.value.filesystem.xattrs_of_flags = kXattrs;
    }
    new (&options_.value) DirCacheFS::Options();
    options_.value.max_held_fds = 1;
    DirCacheFS &fs = *new (&fs_.value) DirCacheFS(ctx_.value, options_.value,
                                                  absl::UnixEpoch());
    if (!may_be_closed_ || Either("open")) MakeFile(fs);
    if (two) MakeOther();
    MakeRow(fs);
    g_data.all_succeed = false;
    // The one that IoFd makes; what is opened to write goes by its flags.
    g_data.fds.next = reads_or_writes_ || may_be_closed_ ? kOwnFd : 0;
    return fs;
  }
  // For a READ or a WRITE.
  World &ReadsOrWrites() {
    reads_or_writes_ = true;
    return *this;
  }

  // For a request that names the file and not an open of it.
  World &MayBeClosed() {
    may_be_closed_ = true;
    return *this;
  }

  // The filesystem may change the xattr that the ghost keeps when it sets a
  // file's flags.
  World &FlagsChangeTheXattr() {
    flags_change_the_xattr_ = true;
    return *this;
  }

  // The filesystem may be one that ends a copy at a signal.
  World &MayCopyInPieces() {
    may_copy_in_pieces_ = true;
    return *this;
  }

  Context &context() { return ctx_.value; }
  bool closes_tell() const { return ctx_.value.filesystem.flushes_at_close; }
  // O_SYNC, O_DSYNC or 0 of each open, together.
  int sync_flags() const { return sync_flags_; }
  // Whether a program may store to the file with the backing told later: it is
  // open for writing, and not passed through.
  bool written_past_the_backing() const { return past_the_backing_; }
  // Whether the kernel makes the programs' reads and writes itself.
  bool passed_through() const { return passed_through_; }

 private:
  static FileDescriptor NewDescriptor(int number, int flags) {
    AssertMayWaitForDisk();
    g_data.fds.next = number;
    FileDescriptor none;
    return *ReopenFd(none, flags);
  }

  int AnySyncFlags(const void *absl_nonnull name) {
    int flags = static_cast<int>(Any32(name)) & O_SYNC;
    // The kernel sets both bits for O_SYNC (include/uapi/asm-generic/fcntl.h).
    Assume(flags == 0 || flags == O_DSYNC || flags == O_SYNC);
    sync_flags_ |= flags;
    return flags;
  }

  void MakeFile(DirCacheFS &fs) {
    bool writes = Either("writes");
    BackingFile file{.fd = HeldFd(NewDescriptor(kSharedFd, O_RDONLY)),
                     .backing_id = std::nullopt,
                     .writable_refs = writes ? 1 : 0,
                     .refs = 1};
    if (Either("passed-through")) {
      file.backing_id.emplace(*BackingId::Register(device_, file.fd));
    }
    passed_through_ = file.backing_id.has_value();
    past_the_backing_ = writes && !file.backing_id.has_value();
    bool keeps_one =
        !file.backing_id.has_value() || ctx_.value.filesystem.flushes_at_close;
    if (writes && keeps_one) {
      file.write_fd = HeldFd(NewDescriptor(kWriterFd, O_WRONLY));
      file.write_fd_appends = Either("appends");
      if (file.write_fd_appends) g_fd_flags[kWriterFd] |= O_APPEND;
    }
    new (&file_.value) FileSlot(kDataFile, Held<BackingFile>(std::move(file)));
    g_data.file = &file_.value;
    if (writes) {
      ((fs.*MemberOf(HoldsTag())).*MemberOf(OpenForWriteTag()))
          .insert(kDataFile);
    }

    OpenFile open{.ino = kDataFile,
                  .writable = writes,
                  .sync_flags = AnySyncFlags("sync-flags")};
    if (reads_or_writes_ && Either("has-its-own")) {
      open.own_fd_flags = static_cast<int>(Any32("own-flags")) &
                          (O_ACCMODE | O_APPEND | O_DIRECT | O_NOATIME);
      open.own_fd = HeldFd(NewDescriptor(kOldOwnFd, open.own_fd_flags));
    }
    new (&open_.value) OpenSlot(kDataHandle, std::move(open));
    g_data.open = &open_.value;
    g_data.seen = &open_.value.second.write_errors_seen;
    *g_data.seen = g_data.seen_before = Any64("seen-before");
  }

  void MakeOther() {
    BackingFile file{.fd = HeldFd(NewDescriptor(kOtherFd, O_RDONLY)),
                     .backing_id = std::nullopt,
                     .refs = 1};
    new (&other_file_.value)
        FileSlot(kOtherFile, Held<BackingFile>(std::move(file)));
    g_data.other_file = &other_file_.value;
    OpenFile open{.ino = kOtherFile,
                  .sync_flags = AnySyncFlags("other-sync-flags")};
    new (&other_open_.value) OpenSlot(kOtherHandle, std::move(open));
    g_data.other_open = &other_open_.value;
  }

  static void MakeRow(DirCacheFS &fs) {
    g_data.caller = Any32("uid");
    g_data.capability = Either("capability");
    g_data.owns = Either("owns");
    g_data.removed = Either("removed");
    if (g_data.removed) {
      ChangeClock answers;
      (fs.*MemberOf(RemovedObjectsTag()))
          .Keep(AnswerMark(answers, kDataFile), kDataFile,
                {.row = {}, .fd = HeldFd(NewDescriptor(kRemovedFd, O_RDONLY))});
      return;
    }
    g_data.row.known = Either("known");
    if (Either("capability-cached")) {
      g_data.row.capability = g_data.capability ? CachedCapability::kPresent
                                                : CachedCapability::kAbsent;
    }
  }

  Storage<sqlite3::Connection> db_;
  Storage<std::remove_reference_t<decltype(Context::mounts)>> mounts_;
  Storage<absl::BitGen> numbers_;
  ProtocolEvents events_;
  FileDescriptor device_;
  Storage<Context> ctx_;
  Storage<DirCacheFS::Options> options_;
  Storage<DirCacheFS> fs_;
  Storage<FileSlot> file_;
  Storage<FileSlot> other_file_;
  Storage<OpenSlot> open_;
  Storage<OpenSlot> other_open_;
  bool reads_or_writes_ = false;
  bool may_be_closed_ = false;
  bool flags_change_the_xattr_ = false;
  bool may_copy_in_pieces_ = false;
  int sync_flags_ = 0;
  bool past_the_backing_ = false;
  bool passed_through_ = false;
};

}  // namespace dcfs

#endif  // TOOLS_PARSER_PROOF_DATA_WORLD_H_
