// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
#ifndef DCFS_REMOVED_FILES_H_
#define DCFS_REMOVED_FILES_H_

#include <cstddef>
#include <vector>

#include "absl/container/flat_hash_map.h"
#include "dcfs/change_clock.h"
#include "dcfs/context.h"
#include "dcfs/metadata_cache.h"
#include "dcfs/open_files.h"

namespace dcfs {

// An object removed from the backing filesystem (no link left, no dcfs open)
// whose nodeid the kernel still holds: a process's removed working directory,
// an O_PATH descriptor on an unlinked file. Its row is deleted, so an NFS
// handle of it fails ESTALE; but until the kernel's last FORGET, the requests
// for it, reads and changes, are served through `fd`
// (docs/rules/design/write-through-phases.md, "Row lifetime").
struct RemovedFile {
  // The deleted row, for its nodeid generation and identity, and the access
  // time dcfs keeps of a directory or symlink (DirCacheFS::WithStatx; until one
  // is set: SetattrRemoved), and nothing else: every other attribute is read
  // from `fd`, so a change through that leaves nothing stale (23.2).
  CachedAttr row;
  // Keeps the backing object alive, as the kernel's reference would natively.
  // The one that its opens shared, if the last of them has made the record: a
  // request may be reading through that one.
  HeldFd fd;
  // A LINK gave the object a name again but could not record it
  // (DirCacheFS::LinkRemoved; row F1632). It then has a name and no row: a
  // resolve of the name gives the nodeid its row back (UpsertInode, through
  // Context::removed), and so does the record's last FORGET if none has
  // (RecordNamedRemoved).
  bool named = false;
};

// The removed objects, by nodeid, and their identities (RemovedIdentities,
// which Context::removed points to for as long as this lives), changed only
// together, here: each record's object is a holder of the identities, each
// holder a record's. What changes a file's takes a mark of it (AnswerMark).
// Not thread-safe.
class RemovedFiles {
 public:
  using Table = absl::flat_hash_map<InodeId, RemovedFile>;

  // `ctx` must outlive it.
  explicit RemovedFiles(Context &ctx);
  ~RemovedFiles();
  // Neither copied nor moved: `ctx` points into it.
  RemovedFiles(RemovedFiles &&) = delete;
  RemovedFiles &operator=(RemovedFiles &&) = delete;
  RemovedFiles(const RemovedFiles &) = delete;
  RemovedFiles &operator=(const RemovedFiles &) = delete;

  // A change of the record found may be any but one of its object, which
  // `identities_` follows (Keep).
  Table::iterator Find(InodeId id) { return table_.find(id); }
  Table::const_iterator Find(InodeId id) const { return table_.find(id); }
  // The end() that Find() answers are compared with. There is no begin():
  // a walk of the records takes Ids().
  Table::const_iterator end() const { return table_.end(); }
  // The ids of the records, in ascending order: the table's own order
  // follows a hash seeded by an address, and what a caller does for each
  // record may be I/O (a close, a request to the backing filesystem).
  std::vector<InodeId> Ids() const;
  bool Contains(InodeId id) const { return table_.contains(id); }
  size_t size() const { return table_.size(); }
  // Keeps `removed` as id's record, in place of any it had.
  void Keep(const AnswerMark &mark, InodeId id, RemovedFile removed);
  // Lets id's record go, if it has one: closes its descriptor.
  void Erase(const AnswerMark &mark, InodeId id);
  // Lets every record go, closing their descriptors in nodeid order (a close
  // may evict an unlinked file, which is I/O). For a destructor: no mark.
  void EraseInOrder();
  RemovedIdentities &identities() { return identities_; }
  const RemovedIdentities &identities() const { return identities_; }

 private:
  // Erase's work.
  void Drop(InodeId id);

  Context &ctx_;
  Table table_;
  RemovedIdentities identities_;
};

}  // namespace dcfs

#endif  // DCFS_REMOVED_FILES_H_
