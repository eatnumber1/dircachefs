// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
// What the stubs of the calls that make a change durable (durable_stubs.cc)
// keep for the harnesses of the functions that make them: the backing
// filesystem, whether what the dirty rows stand for is on its disk, and what
// the database was told.
#ifndef TOOLS_PARSER_PROOF_DURABLE_GHOST_H_
#define TOOLS_PARSER_PROOF_DURABLE_GHOST_H_

#include <array>
#include <cstdint>

#include "absl/base/nullability.h"
#include "absl/status/status.h"
#include "bedrock/fd.h"
#include "dcfs/backing_filesystem.h"
#include "dcfs/metadata_cache.h"

namespace dcfs {

// What the next call does, where a harness says so (`told`,
// harness_sync_steps.cc). Else the stubs do any of it.
struct SyncChoice {
  bool told = false;
  // Whether a write of a file's data fails before the call looks, which is then
  // all that happens to the filesystem; and whether the call fails of itself.
  bool write_fails = false;
  bool fails = false;
};

struct DurableGhost {
  SyncChoice choice;

  // The backing filesystem: its choices, and its root's descriptor.
  SyncScheme scheme = SyncScheme::kEachObject;
  bool syncfs_says_stopped = false;
  bool syncfs_leaves_commits = false;
  const FileDescriptor *absl_nullable root = nullptr;

  // Its state, which may change before any call (World). `lost`: an error has
  // stopped it for good, and what is not on the disk never will be. It then
  // says so to the calls that `stopped` fails, or is read-only, or tells
  // nobody (`silent`). `read_only` alone: somebody remounted it.
  bool lost = false;
  bool stopped = false;
  bool silent = false;
  bool read_only = false;
  // Whether a block of metadata could not be written and an earlier sync was
  // told, which nothing tells again (formal/known_bugs/
  // writeback_syncfs_clears_dirs); and whether a file's data could not, which
  // dcfs's descriptor of the root has not been told.
  bool told_before = false;
  bool data_error = false;

  // Whether all that the rows stand for, but for files' data, is on the disk,
  // and whether a syncfs has left it on its way there (an NFS client's COMMIT).
  bool durable = false;
  bool on_its_way = false;
  // The transaction that the last START_SYNC answered with, if any did.
  uint64_t transaction = 0;
  bool has_transaction = false;

  // Whether a call that dcfs made has failed, and the first one's code; and
  // whether a syncfs has.
  bool refused = false;
  int refusal = 0;
  bool syncfs_failed = false;
  bool syncfs_asked = false;
  // Whether fstatvfs has shown the filesystem read-only.
  bool found_read_only = false;
  // Whether the descriptor has an error of a file's data to hear of.
  bool unheard = false;

  // The database: the snapshot of the rows, whether they went, and whether
  // the written files were marked failed.
  uint64_t snapshot = 0;
  bool has_snapshot = false;
  bool cleared = false;
  bool marked = false;
  // The inodes whose rows have to stay: open for writing, held with no row, and
  // held by a dead mount.
  static constexpr int kKept = 3;
  std::array<InodeId, kKept> kept = {};

  // A start (first_start_stubs.cc), whose descriptor of the root is its own at
  // first: whether the database owes a sync, whether all was on the disk as
  // that was cleared, and whether anything was recorded of the source.
  bool starting = false;
  bool owed = false;
  bool debt_cleared_as_durable = false;
  // Whether the filesystem can be asked of a write that failed before; whether,
  // asked, it gave an answer, and said that one may have; and whether the
  // database has the cache read again after the next boot
  // (cache_state.made_on_boot), which StartRun says of each new one.
  bool tells_of_failed_writes = false;
  bool answered = false;
  bool failed_before = false;
  bool doubted = false;
  bool recorded = false;
  // The source directory as WhyNamesCannotBeKept asks after it: what its statx
  // says beside its type, its flags, and whether the filesystem may have
  // case-insensitive directories; and whether dcfs was told that it cannot keep
  // the names in it.
  uint64_t attributes = 0;
  int flags = 0;
  bool has_casefold_directories = false;
  bool told_of_unkept_names = false;

  // Whether the source may fail with no call saying so: an ext4 whose journal
  // aborted while idle (Ext4AbortFactsTest), or a filesystem dcfs knows
  // nothing of.
  bool MayBeSilent() const {
    return scheme == SyncScheme::kEachObject ||
           scheme == SyncScheme::kOneCommitProvedLater;
  }
};
// The stubs' own state is named proof_, which the module keeps (crux.bzl).
extern DurableGhost g_durable __asm__("proof_durable_ghost");

// Any filesystem that dcfs serves (BackingFilesystemFor), in any state, its
// root open as `root`, which has to outlive the run.
void AnySource(const FileDescriptor &root);
// What may happen to it between two calls.
void World();
// An fsync of an object that a row stands for, as a sync point makes one.
absl::Status FsyncOfAnObject();

}  // namespace dcfs

#endif  // TOOLS_PARSER_PROOF_DURABLE_GHOST_H_
