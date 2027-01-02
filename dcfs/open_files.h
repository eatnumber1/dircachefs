// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
#ifndef DCFS_OPEN_FILES_H_
#define DCFS_OPEN_FILES_H_

#include <linux/stat.h>

#include <cstddef>
#include <cstdint>
#include <optional>
#include <utility>
#include <vector>

#include "absl/base/attributes.h"
#include "absl/base/nullability.h"
#include "absl/container/btree_map.h"
#include "absl/container/flat_hash_map.h"
#include "absl/functional/function_ref.h"
#include "absl/status/status.h"
#include "absl/status/statusor.h"
#include "absl/types/optional_ref.h"
#include "bedrock/fd.h"
#include "dcfs/backing.h"
#include "dcfs/held.h"
#include "dcfs/metadata_cache.h"

namespace dcfs {

// A descriptor that requests use, or none: open until each that has one has let
// go of it, whatever the table does where it was found.
class HeldFd {
 public:
  HeldFd() = default;
  explicit HeldFd(std::optional<FileDescriptor> fd) {
    if (fd.has_value()) fd_ = Held<const FileDescriptor>(*std::move(fd));
  }

  const FileDescriptor &operator*() const ABSL_ATTRIBUTE_LIFETIME_BOUND {
    return *fd_;
  }
  // For a call that only borrows it.
  // NOLINTNEXTLINE(google-explicit-constructor): as a T to a const T &.
  operator const FileDescriptor &() const ABSL_ATTRIBUTE_LIFETIME_BOUND {
    return *fd_;
  }
  // NOLINTNEXTLINE(google-explicit-constructor): as a T & to one.
  operator absl::optional_ref<const FileDescriptor>() const
      ABSL_ATTRIBUTE_LIFETIME_BOUND {
    if (fd_ == nullptr) return std::nullopt;
    return *fd_;
  }
  bool operator==(std::nullptr_t) const { return fd_ == nullptr; }

 private:
  Held<const FileDescriptor> fd_;
};

// The one backing descriptor and passthrough registration of an inode that is
// open through dcfs, shared by every OpenFile of it, whatever its access mode.
// The kernel refuses an open whose backing_id is not the one the inode has
// already (fs/fuse/iomode.c fuse_inode_uncached_io_start: EBUSY), and
// fuse_passthrough_open() makes a new backing_id each time, even for the same
// fd (fs/fuse/backing.c fuse_backing_open): so it is called once per inode.
// Pinned: FusePassthroughFactsTest.AnInodeHasOneRegistrationWhileItIsOpen
struct BackingFile {
  // O_RDONLY, whatever the opens ask: an open file that may write keeps a
  // program from starting from the backing's own path (ETXTBSY:
  // include/linux/fs.h:get_write_access, Linux v7.3-rc7), as natively only a
  // program that has the file open for writing does.
  // Pinned: WritableOpenFactsTest.NoProgramStartsFromAFileOpenForWriting
  HeldFd fd;
  // The registration made when this BackingFile was, whose id every open of
  // the inode is answered with; none if the kernel did not grant
  // FUSE_PASSTHROUGH or refused the file -- every open of this inode is
  // then declined, and Read()/Write() serve the data themselves, through
  // `fd` (`write_fd` for a write) or the open's own descriptor (IoFd).
  std::optional<BackingId> backing_id;
  // Whether EndPassthrough has ended the registration: the kernel opened
  // the backing file itself for each open of this one.
  bool passthrough_ended = false;
  // Number of writable OpenFile handles currently referencing this
  // BackingFile (a subset of `refs`). While it is nonzero the inode is in
  // DirCacheFS's holds_ and its cached attributes stay unknown (see
  // BeginWriting); the Release() that takes it to 0 records them, still
  // unknown until the last FORGET (MayStoreUnseen, ReconcileWritten).
  int writable_refs = 0;
  // Number of OpenFile handles currently referencing this inode's shared
  // fd. Reaches 0 exactly when the Release() of the last of them runs,
  // which is when this BackingFile itself is torn down.
  int refs = 0;
  // How often an open of it began or was closed. Who ends the last one waits
  // for the disk, and looks here whether another came meanwhile, and perhaps
  // went.
  int changes = 0;
  // Whether an open of it was closed: the kernel may have read or written
  // through it.
  bool was_closed = false;
  // Whether its inode was held before its first open: the last record of its
  // attributes failed.
  bool held_before = false;
  // While there is a writable open and KeepsWriteFd: the descriptor of such
  // an open, for what dcfs writes itself (review L1). The first one's,
  // unless it was opened O_APPEND and a later one was not (review L-a);
  // dropped when writable_refs reaches 0.
  std::optional<FileDescriptor> write_fd = std::nullopt;
  bool write_fd_appends = false;
  // Whether the last REMOVEXATTR of this inode while writable_refs > 0
  // was of security.capability and did not fail, and no SETATTR came since
  // (Removexattr sets it, Setattr consumes it): the kernel's sign that the
  // next SETATTR may be the write removal of a writer holding CAP_FSETID.
  // docs/design.md, "Caller credentials", gives the kernel's order and what
  // else sets it.
  bool capability_removed = false;
  // The file as the first of the writable opens there are now found it, for
  // whether they have stored anything (Release).
  std::optional<struct statx> before_writes = std::nullopt;
  // The descriptor for what dcfs writes for an open that may write, where
  // KeepsWriteFd: a reference into this entry, valid until its map next
  // changes. (`fd`, which a write answers EBADF, for any other: the kernel
  // sends no write of one.)
  const FileDescriptor &WriteFd() const {
    return write_fd.has_value() ? *write_fd : *fd;
  }
  // writable_refs reached 0: what only writers use goes.
  void DropWriterState() {
    write_fd.reset();
    write_fd_appends = false;
    capability_removed = false;
  }
};

// One fi.fh handle: which inode's BackingFile it uses, and whether this
// particular open asked for write access (Open() computes it from the
// kernel's requested flags; Create() likewise). Flush/Fsync consult this
// because they act at a specific open's close/sync time, and Close uses it to
// maintain BackingFile::writable_refs.
struct OpenFile {
  InodeId ino = 0;
  bool writable = false;
  // The open's own backing descriptor, made by IoFd for a declined READ
  // or WRITE whose flags carry one of kOwnFdFlags, and the request flags
  // it was opened with.
  std::optional<FileDescriptor> own_fd = std::nullopt;
  int own_fd_flags = 0;
  // O_SYNC or O_DSYNC if the program asked for it: no F_SETFL changes that
  // (fs/fcntl.c:setfl).
  // Pinned: FuseSyncOpenFactsTest.FSetflChangesNeitherSyncFlag
  int sync_flags = 0;
  // How far this open has been told of writes that failed (WriteError).
  uint64_t write_errors_seen = 0;
};

// An open of a directory: how far it has been told of writes that failed
// (WriteError), and how it is listed.
struct OpenDirectory {
  InodeId ino = 0;
  uint64_t write_errors_seen = 0;
  // A read that its listing needed failed. No inode is read for it any more:
  // a disk that fails may take seconds each time, and the backing's
  // getdents64 reads none. Its listings are of `reading` from then on.
  bool read_failed = false;
  // The read that its access time needed failed: that alone is asked no more.
  // (Its names may all be known, and are listed from the cache as before.)
  bool stamp_failed = false;
  // Read again by each listing from the start (rewinddir(3)).
  std::optional<DirectoryReading> reading = std::nullopt;
};

// What the kernel has open through dcfs: the files, each with the backing
// descriptor that its opens share, and the opens of them and of directories, by
// handle. A reference to an open holds until the next change of the table of
// the opens, and a file as long as somebody has it: a request that names the
// inode may use it while the kernel ends the last open of it (Held). Not
// thread-safe.
class OpenFiles {
 public:
  // An open, and the file it is of.
  struct Found {
    OpenFile &open;
    Held<BackingFile> file;
  };

  OpenFiles() = default;
  ~OpenFiles() = default;
  // Neither copied nor moved: a mount has one.
  OpenFiles(OpenFiles &&) = delete;
  OpenFiles &operator=(OpenFiles &&) = delete;
  OpenFiles(const OpenFiles &) = delete;
  OpenFiles &operator=(const OpenFiles &) = delete;

  // `id`'s file; nothing if no open of it is outstanding.
  Held<BackingFile> FileOf(InodeId id);
  Held<const BackingFile> FileOf(InodeId id) const;
  // The descriptor that its opens share; none likewise.
  HeldFd FdOf(InodeId id) const;
  // `file` is `id`'s, which has none. Its opens are the caller's to count
  // (BackingFile::refs, writable_refs), before it gives each its handle (Open)
  // or lets the file go again (Erase).
  Held<BackingFile> Add(InodeId id, BackingFile file);
  // Lets go of `id`'s file: its registration ends, and its descriptors close,
  // once no request holds it.
  void Erase(InodeId id);
  // The inodes that have a file, in ascending order.
  std::vector<InodeId> Ids() const;

  // A handle that no open has had: never a raw pointer (fi.fh crosses the
  // kernel boundary and outlives nothing we control), just the next number.
  uint64_t NewHandle() { return next_handle_++; }
  // The handle of `open`, which its file counts already.
  uint64_t Open(OpenFile open);
  // The open with `handle`. A failed RET_CHECK if there is none, or if its
  // file is gone.
  absl::StatusOr<Found> Find(uint64_t handle);
  // Ends the open with `handle` and counts it off its file, which stays, for
  // the caller to let go of after the last one (Erase). What only writers use
  // goes with the last of those. A failed RET_CHECK as Find, or if the file
  // does not count the open.
  absl::Status Close(uint64_t handle);
  void ForEachOpen(absl::FunctionRef<void(const OpenFile &)> each) const;

  // The handle of `open`.
  uint64_t Open(OpenDirectory open);
  // The open of a directory with `handle`, if there is one.
  OpenDirectory *absl_nullable DirectoryOf(uint64_t handle);
  // Ends it, if there is one.
  void CloseDirectory(uint64_t handle);
  // Whether directory `id` is open.
  bool IsDirectoryOpen(InodeId id) const;

  // Ends the passthrough registration of each file, which stays open.
  void EndPassthrough();
  // Ends each open whose file is gone, with no count of it.
  void DropOpensOfNoFile();
  // Closes every open of a file, then every file, each in ascending order: the
  // last close of an unlinked file is I/O of the backing filesystem's
  // (EraseInOrder).
  void Clear();

 private:
  uint64_t next_handle_ = 1;
  absl::flat_hash_map<uint64_t, OpenFile> opens_;
  // By inode, not by handle: see BackingFile's comment.
  absl::flat_hash_map<InodeId, Held<BackingFile>> files_;
  // In order, for a walk.
  absl::btree_map<uint64_t, OpenDirectory> directories_;
};

}  // namespace dcfs

#endif  // DCFS_OPEN_FILES_H_
