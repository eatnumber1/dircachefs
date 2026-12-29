Written by: Opus 5.6 (2026-12-26), a cloud thread

# Proofs of dcfs over the real SQLite: how, on what trust, how far

Asked by russ, 2026-12-26: "Since SQLite is just C code, could we extend the
proof into it too? We would need to then only have fakes for the syscalls it
performs". Marks: (measured) a run in a cloud container of 4 CPUs and 15 GB;
(read) SQLite 3.53.4's source; (inferred).

## Answer

Yes, for one operation of the cache at a time, on a small database, with the
bytes of a name, a nodeid or the failing system call unknown. crux-llvm runs
dcfs's C++, SQLite's C (dcfs's own copy, unchanged) and nothing else but
stand-ins for Linux and libc. `tools/sqlite_proof` proves (measured):

| Proof | For every | Says | Time, memory |
|---|---|---|---|
| `lookup` | nodeid of a parent (64 bits), name of 2 bytes | `CachedLookup` answers what the rows say: a name present, absent, or of no row | 34 s, 3.9 GB |
| `set_negative` | name of 2 bytes that the cache lacks | `SetNegative` succeeds, the name is then absent, and the names `ab` and `zz` of the same directory are as they were | 86 s, 7.6 GB |
| `set_negative_cached` | each of those two names | the same, of the other one | 34 s, 3.9 GB |
| `set_negative_fails` | one system call that fails with EIO, or none | all or nothing: OK and absent, or an error and as it was; the other name is as it was | 46 s, 7.4 GB |
| `power_loss_at_*`, `power_loss_after` | the power goes at any sync of two commits (`SetNegative`, not synced, then `BeginRemove`, synced), or after them. Any of the writes since the sync before is the first that the disk lacks, a run for each: it has all of those before it, of that one the first half or nothing, and any bytes where the later ones were, so any combination of them and of their sectors | another connection then recovers all of a commit or nothing of it, never the second without the first, and both once `BeginRemove` has said OK | 22 runs, 35 to 95 s, 7.2 GB each |
| `power_loss_checkpoint_at_*`, `power_loss_checkpoint_after` | the same with a checkpoint between the two, after which the log begins again; where the writes to the database file were, the disk has any bytes | the same; the second commit is not there if the power went before it began; and the first one is from the moment that the checkpoint's first sync has succeeded | 24 runs of the same size |
| `power_loss_failed_sync` | the sync of `BeginRemove` says EIO, then the power goes | it says no OK; the disk is what it is in `power_loss_at_1_*`, so its commit may be there, but only whole | one run of the same size |
| `get_attr`, `get_attr_and_handle`, `present_name` | nodeid; one system call that fails with EIO, or none | a row that is there is answered as it is; NotFound (or no name) only where there is none; any other error only if a call failed | 16 s, 2.3 GB; the last 11 s |
| `mark_attrs_unknown` | nodeid | `MarkAttrsUnknown` says OK only of a row that is there, and NotFound only where there is none; that row's attributes are then not current; else `GetAttr` says of every row what it did | 36 s, 7.4 GB |
| `mark_attrs_unknown_fails` | one system call that fails with EIO, or none, for one file | the same, but `GetAttr` is asked of that file and its directory alone; any other error only if a call failed | 28 s, 7.6 GB |
| `transaction` | choice of a body that fails | `Connection::Transaction` with another one in it: OK is of all that the bodies did, but nothing of an inner one that failed; an error is of a body or of a failed call, and leaves the two rows as they were | 23 s, 3.8 GB |
| `transaction_fails`, `transaction_ends` | one system call that fails with EIO, or with ENOMEM, or none | the same; and after a statement that failed so, no later one changes anything and the whole is an error | 37 s, 7.5 GB each |
| `read_transaction_fails`, `read_transaction_fails_eio` | one system call that fails with EAGAIN, for which SQLite ends the transaction, or with EIO, for which it does not, or none; choice of a body that passes over the failure | `Connection::ReadTransaction` of a body that leaves a statement in the middle of its rows: OK is of a transaction that lasted to the end of the body; an error only if a call failed; no transaction and no statement is left open, each read that succeeded was right; and the body, passing over nothing, can be run again and is OK, unless the failed call left a mark of SQLite's locked | 38 s, 7.4 GB; 41 s, 7.4 GB |
| `read_transaction_writes` | choice of a body that changes a row | the same: a change is an error, and undone | 26 s, 3.9 GB |
| `invalidate_inode` | nodeid | `InvalidateInode` says OK only of a row that is there and not the root's, and NotFound only where there is none; that row is then gone, and the name that led to it and those in it are unknown; every other row and name is as it was | 72 s, 14.9 GB |
| `invalidate_inode_fails` | one system call that fails with EIO, or none, for one file | the same, of that file and its name alone; any other error only if a call failed | 76 s, 14.7 GB |
| `begin_mutation`, `begin_mutation_early_calls` | one system call that fails with EIO, or none, for a file and its directory | `BeginRemove`, and so `BeginMutation`, says OK only once all of it is in the files, and synced: the name unknown, the attributes of both not current, both dirty, the mutation in flight on both, and a sync point asked for; an error only if a call failed, and then no connection reads anything of it, and nothing of it is remembered | 65 s, 13.9 GB; 73 s, 14.0 GB |
| `begin_mutation_again`, `begin_mutation_again_early_calls` | the same, for two inodes that an earlier mutation made dirty | the same, but that nothing need be synced | 62 s, 13.8 GB; 67 s, 14.0 GB |
| `hold_inode`, `mark_held`, `mark_written_held`, `end_hold` | nodeid | `HoldInode`, `MarkHeld`, `MarkWrittenHeld` and `EndHold` say OK, and an inode with a row is then held, of the right kind, or no longer; `HoldInode` makes its attributes not current, and keeps a copy of those that were; nothing is held of an inode without a row; every other hold, copy and row is as it was | 60 to 124 s, 14.4 GB |
| the same with `_fails` | one system call that fails with EIO, or none, for one inode | the same, of that inode alone; an error only if a call failed, and then it is as it was | 26 to 37 s, 7.3 GB |
| the same with `_copied` | the same | the same, of an inode that is held already, with a copy: `MarkHeld` keeps the copy, `MarkWrittenHeld` drops it, and so does `HoldInode`, whose attributes are then not current | 36 to 67 s, 7.2 GB; `hold_inode` 13.8 GB |
| `mark_sync_failed`, `mark_sync_failed_dirty` | one system call that fails with EIO, or none, for one inode without a dirty row, and one with | `MarkSyncFailed` says OK only once the inode has a dirty row that no sync clears, with the errno that no program was told; an error only if a call failed, and then its row is as it was, and it is remembered that the failure has to be marked; the opens are told either way | 20 s, 3.5 GB; 18 s, 3.5 GB |
| `clear_synced`, `clear_synced_failed` | the same, for a dirty row of a change, and of a failure | `ClearSynced` says OK only once the first is gone, and never takes the second; an error only if a call failed, and then the row is as it was | 28 s, 3.7 GB; 24 s, 3.5 GB |
| `clear_synced_changed` | (one case) | of an inode that was changed since the fsync began, `ClearSynced` says that it cleared nothing, and its dirty row stays | 9 s, 2.2 GB |
| `begin_writes`, `begin_writes_early_calls` | one system call that fails with EIO, or none, for one file | `BeginWrites` says OK only once all of it is in the files, and synced: the attributes and `security.capability` are not known, the file is held for writing, with no copy, its dirty row says that it is written, it is in flight, and a sync point is asked for; an error only if a call failed, and then all is as it was | 63 s, 7.2 GB; 68 s, 14.1 GB |
| `begin_writes_copied`, `begin_writes_copied_early_calls`, `begin_writes_again` | the same, for a file that is held already with a copy, and for an inode that is dirty from a change and held for writing | the same, but that nothing need be synced of the latter; the copy is dropped | 78 s, 7.1 GB; 81 s, 13.7 GB; 58 s, 14.2 GB |
| `begin_writes_no_row` | the same, for an inode without a row | NotFound, or an error if a call failed; nothing is written or remembered | 24 s, 2.3 GB |
| `delete_inode`, `delete_inode_early_calls` | one system call that fails with EIO, or none, for one held inode | `DeleteInode` says what `InvalidateInode` does; the hold goes with the row; who asked is told once, after the end of the transaction, and only if the row is gone | 65 s, 13.8 GB; 134 s, 14.2 GB |
| `last_start`, `last_start_never` | getter of `cache_state` (`dcfs/migrate.h`); one system call that fails with EIO, or none; a row that a start has written, and one with no boot, mount or mapping of ids | each of the eight gives what the row says; an error only if a call failed | 24 s, 2.3 GB; 44 s, 6.5 GB |
| `set_clean_shutdown`, `set_boot_id`, `set_mount_id`, `set_sync_owed`, `set_source_id_map`, `forget_source_id_map`, `set_closed_mountpoints` | one system call that fails with EIO, or none, for one other value | in a transaction, the setter says OK only once its getter gives the new value; an error only if a call failed, and then all is as it was; the other getters give what they did | 32 to 59 s, 7.5 GB |
| `start_again`, `start_again_early_calls` | one system call that fails with EIO, or none; a cache of an NFS export, at a new mount | `Migrate` reads the schema's version as it is, and of the root's row its number, handle and time of birth, and asks SOURCE about the two rows whose times are known, as they are and in order; an error only if a call failed, or SOURCE's own | 71 s, 13.7 GB; 77 s, 13.5 GB |
| `start_again_dirty`, `start_again_all_dirty`, and each with `_early_calls` | the same, where one of the two rows is dirty, and where both are | the same, but of no dirty row; with none left, and a dirty root, it wants a cold cache | 68 to 111 s, 13.0 GB |
| `update_attr`, `update_attr_of_a_directory`, `update_attr_with_no_time` | nodeid; the statx of a file, of a directory with no time of birth, or with a time that is no time | `UpdateAttr` says OK only of a row that is there, which then has what the statx says and is known, but for the later access time of a directory and a known time of birth, which stay; with a time that is no time the row is as it was, and not known; NotFound only where there is none; every other row is as it was | 44 s, 7.6 GB; 41 s, 7.6 GB; 38 s, 7.5 GB |
| `update_attr_fails` | one system call that fails with EIO, or none, for one file | the same, of that file alone; without OK it is as it was; any other error only if a call failed | 21 s, 3.9 GB |
| `clear_dirty` | a file that a sync covers, or one that is open, was open when the sync began, has changed since, is changing, or whose fsync has failed; or what has changed is no longer known | `ClearDirty` clears the dirty row of the root, and that of the file only in the first case; it says how many went, and whether another sync is due; in the last case both stay | 47 s, 6.5 GB |
| `clear_dirty_fails` | one system call that fails with EIO, or none, for an open file | the same; without OK the rows, their next number and what is remembered are as they were; an error only if a call failed | 50 s, 6.5 GB |
| `mark_written_failed` | one system call that fails with EIO, or none; two files held for writing, one of them dirty | `MarkWrittenFailed` makes both dirty for a failure, and the root's row stays; or no row changes, and it is remembered that they have to be marked; an error only if a call failed | 80 s, 13.3 GB |
| `get_xattr` | nodeid; one system call that fails with EIO, or none | `GetXattr` of a file's capability gives the value, or that it is not known; NotFound only where it is known that there is none, or no such row; any other error only if a call failed | 15 s, 2.4 GB |
| `end_written_hold_fails` | one system call that fails with EIO, or none, for a file that an open of the last run holds | after `EndWrittenHold` it is held still, but not for writing; without OK all is as it was | 27 s, 7.8 GB |
| `mark_unseen_store`, `mark_unseen_store_dirty`, `mark_unseen_store_failed` | one system call that fails with EIO, or none, for a file that is not dirty, is, or is for a failure | after `MarkUnseenStore` the file waits for its fsync, but one of a failure is as it was; a mutation's row stays one, and no other is made; without OK all is as it was | 18 to 19 s, 4.0 GB |
| `count_link_off`, `count_link_off_none_left` | nodeid; a file that has no link left | `CountLinkOff` takes one link off the row, if it has one and its links are known; without a row it says OK; all else that `GetAttr` says of each row is as it was | 36 s, 7.7 GB; 30 s, 4.0 GB |
| `count_link_off_fails` | one system call that fails with EIO, or none, for one file | the same, of that file and its directory alone; an error only if a call failed, and then the row is as it was | 29 s, 7.8 GB |
| `fill_xattrs`, `fill_xattrs_with_none`, `fill_xattrs_withheld` | one system call that fails with EIO, or none, for one file; two xattrs, none, or a capability that is not to be kept | `FillXattrs` says that it filled only once the file's set is recorded whole: what was given has its value, any other is known not to be there, and the capability in the last case is not known; an error only if a call failed, and then all is as it was | 89 s, 14.5 GB; 155 s, 14.0 GB; 105 s, 14.5 GB |
| `fill_xattrs_refused` | the same, for a file that has changed since the set was read, or that a dead mount may write | it says that it did not fill, and all is as it was | 88 s, 14.2 GB |
| `mark_atime_dirty`, `mark_atime_dirty_again`, `mark_atime_dirty_after_a_store` | one system call that fails with EIO, or none, for a file that is not dirty, for an inode that is, and for a file that waits for its fsync | after `MarkAtimeDirty` the first has a dirty row that is no mutation's, and those of the others are as they were; what was read of it before can no longer be recorded, and no sync point is asked for but one for access times; without OK all is as it was | 19 s, 3.8 GB; 28 s, 3.8 GB; 22 s, 3.7 GB |
| `xattrs_recorded_whole`, `get_subvolume` | nodeid; one system call that fails with EIO, or none | `XattrsRecordedWhole` says of which file the set is known whole; `GetSubvolume` answers the row of another subvolume's root as it is, and NotFound only where there is none; any other error only if a call failed | 10 s, 2.3 GB; 27 s, 3.7 GB |
| `cached_parent_of` | nodeid; one system call that fails with EIO, or none | `CachedParentOf` says the directory that the one name of an inode is in, the root for the root, or that none is known; NotFound only where there is no such row; any other error only if a call failed | 12 s, 2.3 GB |
| `holders_of`, `dirty_since`, and each with `_failed` | the same; and once the root's fsync has failed | `HoldersOf` says whether a name of the inode is known, and the number of the dirty row of the directory that it is in, 0 if there is none; `DirtySince` says that of the inode's own; that of a failure stands before any other | 13 s, 3.9 GB; 11 s, 2.3 GB; 17 s, 3.7 GB; 11 s, 2.2 GB |
| `ensure_directory` | nodeid | `EnsureDirectory` says OK only of a row that is there, which is a directory's from then on; the listing of one that was stays whole; NotFound only where there is none; the other rows are as they were | 18 s, 3.9 GB |
| `ensure_directory_fails` | one system call that fails with EIO, or none, for one file | the same; any other error only if a call failed, and then all is as it was | 27 s, 3.9 GB |
| `mark_dirty`, `mark_dirty_new`, `mark_dirty_new_for_writing`, `mark_dirty_after_a_store` | one system call that fails with EIO, or none, for a file that is not dirty, marked for a change, as a new object, or as one open for writing, and for a file that waits for its fsync | after `MarkDirty` the file has a mutation's row, which needs what was asked, or what it did if that is more, and a sync point is asked for; without OK all is as it was | 21 to 28 s, 3.8 GB; 28 s, 7.3 GB |
| `upsert_root`, `upsert_root_with_no_time` | one system call that fails with EIO, or none, for a root of another number; the statx of a directory, or one with a time that is no time | after `UpsertRoot` the root's row has the number, the generation and the handle that were given, and is what the statx says, or not known in the second case; every other is as it was; an error only if a call failed, and then all is | 46 s, 14.4 GB; 43 s, 7.6 GB |
| `upsert_root_reused`, `upsert_root_reused_early_calls` | the same, for a root that has the number of another row | the same, but that the other's row is gone and its name is unknown | 93 s, 14.5 GB; 80 s, 14.9 GB |
| `upsert_inode`, `upsert_inode_made` | one system call that fails with EIO, or none; an object that is the file of a row, and one that has no row | `UpsertInode` names the row of the object, which has the number, the generation and the handle that were given, and is what the statx says; that is the file's own, with its nodeid and its generation for FUSE, or a new one, and it says which; the rows of inode 2 and of the file, and the file's name, are else as they were; an error only if a call failed, and then they are too, and there is no new row | 38 s, 7.6 GB; 60 s, 14.7 GB |
| `upsert_inode_made_on_ext4` | the same as `upsert_inode_made`, for an object with a handle of ext4's, whose generation is another than the one `UpsertInode` is given | the same, but that the new row's nodeid is 2^62 and the object's number, and its generation for FUSE the handle's | 70 s, 14.4 GB |
| `upsert_inode_reused`, `upsert_inode_reused_early_calls` | the same, for an object that has the number of a row, but another generation | the row is a new one, the other is gone and its name is unknown | 84 s, 14.4 GB; 78 s, 14.9 GB |
| `is_held` | nodeid; one system call that fails with EIO, or none | `IsHeld` says what is held; an error only if a call failed | 9 s, 2.2 GB |

The last ninety-eight are what the stand-ins of `tools/parser_proof` say of
these functions. The connection that the reads and the transactions ask has read
nothing since the last change, so its reads come from the files. `present_name`
leaves out inode 2, whose name of two bytes crux cannot see moved
(`cache_world.h`).

A statement of a transaction fails in one of two ways (measured). A row that is
there already, or a read that says EIO, fails it alone. A read that says ENOMEM
ends the transaction, and dcfs then refuses every later statement of it. After
the EIO the transaction is still open, but SQLite takes the file for corrupt and
refuses each later change and the COMMIT (`SQLITE_CorruptRdOnly`). So the
stand-ins, which let such a transaction go on and commit, allow more than can
happen, which is sound.

Each answer after a write is asked of the connection that wrote and of a second
one, whose own page cache is not told: it has what it says from the write-ahead
log. No fault was found, in dcfs or in SQLite.

Breaks planted in dcfs and in a copy of SQLite are found, one at least for each
check. In dcfs: a nodeid cut to a byte, a failed step taken for done, a name
written as another, another name forgotten, an error where no call failed, a
failed call said to be no row, two columns read for others, a mark that counts a
link too or is of another row or of none, an inner transaction kept though it
failed, a refused one committed, another error than the body's, a failed commit
or read taken for done, a statement after the end of its transaction, a read
transaction whose end is not seen, one left open or with a statement in the
middle, one that writes and is OK or kept, one that only reads refused, one
that no other can follow, a deleted
row kept, another one deleted, a name called absent that is not known, an absent
one forgotten, a mutation that is not synced, leaves out its body, a mark, a
dirty row or one of its inodes, is remembered before its commit, or asks for no
sync point, a hold of the other kind, one of another inode ended, one with no
copy, with one of what is not to be kept, or with its attributes still current,
one made in no transaction, a copy dropped or left, a failed sync not
remembered, not told, without its errno or with another, or of another inode, a
dirty row left after its sync, or a failed one or one changed since cleared, a
file written with its attributes, its capability or its copy kept, held for
reading, dirty as changed alone, or without a row, a delete not told, or told
before its end, a value of the last start read or written as another, or missed,
one that was not written taken for written, or one written though an error is
said, a version, a root or a row to ask about read as another, or one left out,
a link not counted off, or off another row, or below none, a set of xattrs not
recorded as whole, with one left out, with an old one, with a value of another,
or of a file that changed since, an access time marked as a store or a mutation,
with a sync point asked for, or with what was read before still recorded, a
stub's parent read as another, the holders, the parent or the dirty row of
another inode, a failure taken for no dirty row, a listing forgotten, or one
said to be whole that is not, a change marked as a store, for another need or a
lower one, or with no sync point asked for, a root recorded in two transactions,
a root with another generation or kind of handle, or known though it is not, a
row left that has its number, an object taken for another, or for a file whose
number it has, with its old attributes, another generation, or the file's row
left, a new row left behind by an error, and a row without its handle answered.
SQLite says of a read that fails with EIO that the database is corrupt
(`SQLITE_CORRUPT`), so the failed call said to be no row is broken in dcfs's
code for that. A failed step taken for done is not found in the reads, and does
no harm there: `ReadRow` asks `sqlite3_reset` too, which says it again. In
SQLite: a commit that is not synced, a checkpoint that does not sync the log, or
the database, a recovery that looks at no checksum, or takes half a transaction,
a comparison of keys that reads one byte of two, a row in conflict left
as it was, a failed commit reported as done, and, for one nodeid of the 2^64, a
read and a write one byte past a block of the heap.

## How

1. SQLite is compiled as it is written (`-O1 -Xclang -disable-llvm-passes`).
   Optimized, it works out addresses outside of an object ahead of the check
   that they are inside, and joins fields into wider loads; crux refuses both.
   It is no slower so. dcfs is compiled by `-O2`, but for one flag: else clang
   reads the value of a `StatusOr` ahead of the check that it has one, which
   crux refuses too.
2. The text of the module is rewritten where crux-llvm 0.12 lacks something:
   variable arguments, `SQLITE_TRANSIENT`, the order of an address and null,
   prefetches, poison, an `exact` shift of a byte, a copy of no bytes from null
   (`module_text.h`). What the program does is the same.
3. The setup runs natively. To open a database, make dcfs's schema and prepare
   its statements is 4 million instructions, for which crux ran out of 12 GB
   after 151 s. So the module is compiled for the machine too, runs the setup
   three times, and the memory it leaves (globals and heap, each address by
   name) is what the proof's module starts with (`snapshot_text.h`).
4. crux keeps paths apart (`split-dfs`): what is unknown decides sizes of
   records, and joined paths then have pointers of unknown offset, which
   end in no memory.
5. crux's HTML report is off (`crux.conf`): it alone took 12 GB. Its checks of
   memory are on, but for two: an order and an equality of addresses of
   different objects, which SQLite asks for, may be asked.
   `lax-loads-and-stores` is not on, so a read of what was never written is an
   error.

## What is trusted

- `proof_only/os_stubs.cc`: files in memory, one process, one thread, a clock
  that stands still. A write lands whole or not at all. The opens, stats,
  mmaps and closes do not fail.
- `proof_only/status_stubs.cc`: an error's `absl::Status` is its code alone, for
  crux cannot read the bits absl puts in an address. So no message, payload or
  errno is proved, and `IsStorageFailure` may answer either.
- The rewriting of the module, and Clang's compilation of it at these flags,
  not at the shipped ones.
- That the setup's memory is what crux would have had. A byte in which its three
  runs differ was never written, or is of an address that the proof cannot have
  (of something gone, of the stack, of the C library's own). It is undefined in
  the proof, and a use of it is red. An address one past the end of a global is
  written as the start of the next, where they touch: the same but for a
  comparison of the two. A use after free of a block of the setup is not found,
  a second free of one is.
- Where memory lies: crux orders objects by their allocation, so a result that
  hangs on their order is proved for one layout.

## How far it goes

- The rows are a present name and an absent one, in a directory whose listing is
  not complete. The states `refused` and `unknown`, and "no row, and the listing
  is complete, so absent", are in no proof here.
- `malloc` never fails.
- The calls that `set_negative_fails` can fail are ten (measured): two locks
  taken, six writes to the log, two locks given back. No read is among them, for
  the setup left the pages in memory, no truncation or sync, for a commit at
  synchronous=NORMAL makes none, and no checkpoint is due.
- The calls that `mark_attrs_unknown_fails` can fail are six (measured): two
  locks taken, two writes to the log, two locks given back. No read, truncation
  or sync is among them, for the same reasons.
- Of a transaction nothing is said of one within a `Durability::kSync` one, but
  by `begin_mutation`, of more than one in another, or of a failed call where a
  body fails too.
- The calls that `invalidate_inode_fails` can fail are sixteen (measured): two
  locks taken, twelve writes to the log, two locks given back.
- Of `InvalidateInode` nothing is said of what else is kept of an inode, such as
  its xattrs and its link target, but of its hold by `delete_inode`, or of a
  call in an open transaction.
- A sync is only noted: `begin_mutation` says that each file was synced after
  the last write to it, not what a crash leaves of it. After a sync that failed
  that may be all of the phase 1, though it said an error (read: the log has its
  frames, and only the index lacks them): that marks as unknown what is known,
  which is safe. That `begin_mutation_again` needs no sync rests on that of the
  earlier mutation.
- The calls that `begin_mutation` can fail are seventeen (measured): two locks
  taken, twelve writes to the log, its sync, two locks given back. Of
  `begin_mutation_again` they are sixteen: four of locks, ten writes, two locks
  given back.
- `begin_mutation_again_early_calls`, `begin_writes_copied_early_calls`,
  `clear_synced_failed`, `ensure_directory_fails`,
  `mark_atime_dirty_after_a_store` and the runs of the holds with `_copied`
  leave out one failing call: the one that gives back the lock on a read mark of
  the log's index, which a connection takes to move the mark. SQLite ignores its
  failure and counts the lock as held, so that no connection of the process
  reads any more (measured; read: `walUnlockExclusive` and `unixShmLock`). Every
  read then says an error, none a wrong answer, until dcfs starts again. Linux
  says no EIO for an unlock, but ENOLCK if it has no memory for one small
  object, or what a security module says (read: `fcntl_setlk` in fs/locks.c,
  v6.12), and SQLite takes each for the same.
- Of `BeginMutation` nothing is said of what else a dirty row holds (its reason,
  its number, what it needs), of two inodes of which one is dirty already, of
  one while another is in flight, or of `crossing`. The setup gives the tables
  of what is in flight their room: one that grows takes its seed from an
  address, which crux has no number for.
- `mark_sync_failed` and `clear_synced` do not look at the reason or the number
  of a dirty row, or at whether it is carried. `ClearSynced` is proved of a row
  that needs `kChanged` and of one that needs `kFailed`, not of one that needs
  less, or `kWritten`. A second failure of one file is in no proof here. Three
  of the five are of dcfs's code without its asserts, for those of absl's B-tree
  mask addresses, which crux cannot do.
- Of `BeginWrites` nothing is said of the other inodes, of the xattrs that a
  change can only remove, of the names it gives back, of an inode whose dirty
  row says that it is written or that a write failed, or of a dirty row's reason
  and number.
- Of `cache_state` nothing is said of a missing row, of values that dcfs never
  writes, of texts of other lengths, such as the empty `closed_mountpoints` of
  every new cache, or of a setter in no transaction, as dcfs calls none, or in
  one of `Durability::kSync`, as a start calls some. That every id of a mount
  comes back as it was written was tried, and had no end after 7 minutes
  (measured), so it is proved of two.
- Of `Migrate` nothing is said of what it does once it knows whose the cache is,
  of a schema of another version, of a root whose times are not known, that is
  not dirty, or whose change time is SOURCE's, of what is read as the root's
  generation, or as its change time but that it is not SOURCE's, or of the mount
  of the last start. No call that fails makes `RowsToTry` fail here: SQLite has
  read all its pages by then, and a break planted there was not found. The local
  variables of dcfs are written with a pattern at their start there
  (`fill_locals`): libc++ moves all the bytes of a string of one byte, which
  crux takes for a mistake. So a read of a local variable that was never written
  is no error in these six.
- Of `UpdateAttr` nothing is said of a statx of other numbers than the three, of
  a symlink's access time, of a directory's that is later than the row's, or of
  the rules for mountpoint names (`RecordAttrs`), which these runs have none of.
  A run of all three statx at once took 29 GB.
- Of `ClearDirty` nothing is said of a row of an access time, of a written file,
  newer than the sync, or of a file kept for a hold (`unmarked_holds`,
  `dead_held`), or of the number that a row takes that stays. Its `btree_set`
  asks in its asserts how addresses are aligned, which crux cannot tell, so
  dcfs's code has no asserts there. Of `MarkWrittenFailed` nothing is said of a
  written file that is no longer held. It may say that it failed though the rows
  are marked: what counts them comes after.
- Of `GetXattr` nothing is said of another name, or of one that has a row to say
  that it is absent or not known. `EndWrittenHold` is proved for a file that the
  last run's connection holds; for any other it is `EndHold`. Of
  `MarkUnseenStore` nothing is said of a row of an access time, or of a call in
  an open transaction, as it is made; of a new row's reason only that it is not
  a mutation's.
- Of `CountLinkOff` and `FillXattrs` nothing is said of a call in an open
  transaction, as a removal and a release make them. Of `FillXattrs` nothing is
  said of a file in `Context::written`, for which a release withholds the
  capability: the proof withholds it for one that got its row back. Nor is
  anything said of a set of more xattrs than two, or of other names, of a file
  whose set is recorded whole before, of an inode without a row, of a mutation
  in flight, of a capability that is withheld though none is given, or of the
  rules for mountpoint names.
- Of `MarkAtimeDirty` nothing is said of a row of a failure or of a new object's
  directory, of a call in an open transaction, as it is made, of whether a row
  that stays still says that it is of a store, or of `MarkAtimeRow` alone, which
  moves no guard. Of `XattrsRecordedWhole` nothing is said there of a set with a
  name that is not known, but by `fill_xattrs_withheld`. Of `GetSubvolume`
  nothing is said of two rows of one stub, of which it answers the newer, or of
  one without a time of birth.
- Of `HoldersOf` and `DirtySince` nothing is said of a dirty row that is no
  mutation's, or of an object with names in two directories: that the least
  number is taken is not proved. The two dirty rows of the setup have one
  number, but with `_failed` two. Of `CachedParentOf` nothing is said of a
  directory with two names, which it refuses. Of `EnsureDirectory` nothing is
  said of the root's row, of the epoch of a listing, or of a call in an open
  transaction, as it is made.
- Of `MarkDirty` nothing is said of two inodes at once, of a failure that no
  sync clears, of one that dcfs has open for writing, or of a call in an open
  transaction, as it is made. Of `UpsertRoot` nothing is said of a statx of
  other numbers or without a time of birth, of a root whose times are known, of
  a handle of another length, or of two rows with its number.
- Of `UpsertInode` nothing is said of a statx of other numbers, with a time that
  is no time or without one of birth, of an object that its handle or its time
  of birth tells from the row with its number, of a row without either, of a
  generation that is not known, of two rows with one number, of an object that a
  removed record holds, of the rules for mountpoint names, or of a call in an
  open transaction, as it is made. What it draws at random is another
  generator's here.
- Of the holds nothing is said of `MarkHeld` at `Durability::kSync`, or of one
  in an open transaction, as `MarkWrittenHeld`, `EndHold` and `EndWrittenHold`
  are called: they are proved alone.
- Of `MarkAttrsUnknown` nothing is said of what `GetAttr` does not read: the
  handle, the other columns of the row, the names and the other tables.
- A failure is EIO with nothing done. A write of Linux may also put down a part
  of its bytes, or say ENOSPC after that, for which SQLite has another path, and
  a lock may say EAGAIN.
- The salts of the log and SQLite's random numbers are those of the setup.
- Bounds are those of what malloc gave. SQLite cuts its small blocks
  (lookaside) and its pages out of larger ones, and a step from one of those
  into the next is not found.
- An unknown integer that is stored in a row is some seven paths, one for each
  size SQLite stores it in. One is cheap; two (measured: a rowid and a value)
  ran out of 12 GB. A row of sixteen unknown attributes needs all but one fixed,
  a run for each.
- An unknown 64-bit value written and read back through the C API: 63 s
  (measured), so the first is no trouble.
- A break that made one name of the 65,536 go unwritten ended in no memory
  (13 GB), not in a find: a proof that fails can cost more than one that holds.
- Names of an unknown length were not tried, nor were tables of many pages, a
  checkpoint in the middle, a second writer, or SQLite's parser on unknown SQL.
- Of a power loss (`power_loss_*`): that the disk honours a flush is assumed.
  Of the first entry of the log that is lost, the disk has the first half or
  nothing; for another part of its sectors the proof relies on SQLite's
  checksum, which can miss one in 2^64. (A proof for every part would be of the
  bytes of these two commits alone.) That no sync succeeds after one that failed
  is what dcfs and its VFS see to: with one that does, Linux may have dropped
  the earlier writes.
  A file is as long as if none of the later writes were there,
  or all, and never between.

## What it is for

The proofs of whole requests (`tools/parser_proof`) stand in for the functions
of `metadata_cache.cc`, and say what those do. A proof here is of such a
function down to the system calls, so it can say that the stand-in tells the
truth. That is the order to go on in: for each function that a stand-in
replaces, the smallest database that has its cases.
