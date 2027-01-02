-- SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
-- dcfs schema v26 (see kSchemaVersion in dcfs/migrate.h for the history;
-- Migrate() starts a cache of an older version fresh).
--
-- Executed as a script against a fresh database by Migrate() (see
-- dcfs/migrate.h). PRAGMA foreign_keys is already ON, set by the connection
-- factory (dcfs/sqlite.h) before this runs.
--
-- Identity model: the 64-bit inodes.id is the FUSE nodeid. Where the backing's
-- file handles are an inode number and a generation (ext4, xfs, btrfs), it is
-- 2^62 and that number, and inodes.fuse_gen is that generation: so an object
-- has the same pair in every cache, and the id comes back when the backing
-- uses the number again (what is kept by id and outlives a row says of which
-- generation it is: `dirty`). Elsewhere the id counts up and is never reused.
-- The backing identity is (backing_ino, backing_gen), unique per
-- row -- hard links to the same backing file share a row. Which filesystem
-- the rows are of is not in them: a database serves one, which
-- cache_state.source_identity names (a btrfs subvolume below SOURCE is a stub,
-- not a filesystem of its own: see `subvolumes`). The
-- FUSE generation of an id that counts up is a uniformly
-- random nonzero 32-bit value drawn for each new row, so neither a rebuilt
-- cache nor a power loss that rolls back recent inserts (and so lets
-- AUTOINCREMENT hand an id out again) reissues an old (id, gen) pair,
-- except with probability 2^-32 per reissued id. The root row has id 1
-- (= FUSE_ROOT_ID) and reports generation 0 by convention. Directory
-- entries have explicit states; see the dentries table.
--
-- All tables are STRICT (SQLite 3.37+ -- this build uses 3.53).

-- Cache-wide state: exactly one row (id 1), written by Migrate() when the
-- cache is created and afterwards only through the typed accessors in
-- dcfs/migrate.h.
--
--   schema_version    The schema version of this database (kSchemaVersion
--                     in dcfs/migrate.h). Written at creation and by each
--                     upgrade step Migrate() runs.
--   source_identity   SourceIdentity::Serialize() of the source filesystem the
--                     cache was built for, and every row and handle is of.
--                     Written once, at creation; startup refuses SOURCE on
--                     another filesystem.
--   clean_shutdown    1 once a run has stopped in order (its
--                     commits on the disk, no writer's row left: FinishRun;
--                     the backing is not synced and the dirty set
--                     stays), 0 while a run is going (set durably by
--                     StartRun at every start). 0 at the next start
--                     means the last run crashed, or the machine lost
--                     power, and the dirty set must be recovered. 1 at
--                     creation.
--   boot_id           /proc/sys/kernel/random/boot_id as of the last
--                     start (StartRun): a start whose boot id differs
--                     recovers the dirty set, and its log tells a
--                     machine crash from a daemon crash. NULL until the
--                     first start.
--   mount_id          the unique mount id (statx STATX_MNT_ID_UNIQUE) of
--                     the mount SOURCE was opened in at the last start
--                     (StartRun): the instance of the backing filesystem
--                     that run served. A start after a clean stop on the
--                     same boot over the same one carries the dirty set
--                     as it is. NULL until the first start.
--   sync_owed         1 in every fresh cache (CreateSchema): the backing
--                     may hold changes not yet durable that no dirty set
--                     names, so the start syncs the backing once before
--                     it caches anything (InitRoot's SyncIfOwed) and
--                     clears it durably. 0 once paid.
--   subvolume_rows_dropped  how many `subvolumes` rows have been deleted
--                     (trigger subvolumes_dropped: a relisting, a cascade
--                     from a parent's inode row, an invalidation). The
--                     sweep of the stub pins (DirCacheFS::SweepPins) looks
--                     for a pin whose row went only once it has moved.
--   last_placeholder_id  the highest nodeid (subvolumes.id) ever handed to
--                     a snapshot's placeholder of a nested subvolume, NULL
--                     before the first: cache::SetRefused hands out the
--                     next one up, so no two placeholders share a nodeid,
--                     even after one went (a kernel may still hold it). A
--                     wipe resets it and a power loss may roll it back:
--                     the new row's random generation (fuse_gen) keeps an
--                     old handle of the nodeid stale.
--   source_id_map     how the mount SOURCE was opened in mapped ids at the
--                     last start (StartRun; SourceIdMap, dcfs/mount_fds.h):
--                     '' if not at all, else with the ids by which a stat
--                     then showed what the mount does not map (IdMapRecord;
--                     also set when a request finds them changed). Every
--                     owner, group, ACL and file capability here is as that
--                     mount shows it. NULL: not
--                     known (before the first start, after an update from
--                     v0.3.0, whose starts did not look, or while a start
--                     forgets them), so the next start forgets them.
--   closed_mountpoints  the names of mountpoints= that the last start had
--                     (not those of subvolumes), with a / before each and after
--                     the last, a . first if one was taken out since the
--                     machine booted; "/" if none. A start that has another
--                     forgets what may be below it. (Up to v0.3.0: the ids of
--                     their inodes, or nothing, which may have been one whose
--                     row it did not know.)
--   unnamed_rows      1 once an NFS client's handle has made the row of a file
--                     that the cache had no name of, where SOURCE is a
--                     directory inside its filesystem (RecordByNumber): the
--                     file may be outside SOURCE, so its `inodes.nlink` is
--                     NULL until a name of it is known. Never 0 again. (Any
--                     other number than 0 is as 1.)
--   missed_boot_id    the boot, if any, of the runs that have to doubt what
--                     they read since this cache was made on it: an earlier
--                     run may have had another cache (HiddenNameNotes::Before).
--                     NFS sources only.
--   made_on_boot      the boot that this cache was made on, if a write may
--                     have failed before (AskForFailedWrites), until a start
--                     on another one (StartRun): what it says may be a change
--                     that the kernel showed and could not write, told before
--                     the cache was there. So a start on another boot, or over
--                     another mount, forgets it all. Set by each start that
--                     owes the sync (sync_owed), until it has asked.
CREATE TABLE cache_state (
  id INTEGER PRIMARY KEY CHECK (id = 1),
  schema_version INTEGER NOT NULL,
  source_identity BLOB NOT NULL,
  clean_shutdown INTEGER NOT NULL,
  boot_id TEXT NULL,
  mount_id INTEGER NULL,
  sync_owed INTEGER NOT NULL DEFAULT 0,
  last_placeholder_id INTEGER NULL,
  subvolume_rows_dropped INTEGER NOT NULL DEFAULT 0,
  closed_mountpoints TEXT NOT NULL DEFAULT '',
  source_id_map TEXT NULL,
  unnamed_rows INTEGER NOT NULL DEFAULT 0,
  missed_boot_id TEXT NULL,
  made_on_boot TEXT NULL
) STRICT;

-- One row per unique backing identity (backing_ino, backing_gen).
-- `nlink` is never below the object's link count while a name of it is
-- known, attributes current or not: a LINK's phase 1 raises it, and only a
-- removal that happened lowers it. NULL: the object is not known to be outside
-- every name of mountpoints=, or is a file not known to be below SOURCE
-- (cache_state.unnamed_rows), so none of its attributes, xattrs and names are
-- here (formal/README.md, "The names below model").
-- `removing_only_link` is not used (F3078).
-- `id` is the FUSE nodeid (see the identity model above). `fuse_gen` is the
-- FUSE generation reported to the kernel for this nodeid -- the root row
-- (id = FUSE_ROOT_ID = 1) always reports generation 0.
-- `btime_s` and `btime_ns` are both NULL when the backing reported no birth
-- time (unknown); both set otherwise, a reported epoch (0, 0) included
-- (KnownBtime); the checker rejects one set without the other.
-- `xattrs_complete` is 1 if every xattr name with no row in `xattrs` is known
-- absent (the name set is known), 0 if such a name is unknown. Only a full
-- listing (cache::ReplaceXattrs) sets it; no single-name operation clears it.
-- (No comment inside: SQLite keeps it in sqlite_schema, which every start
-- reads whole.)
CREATE TABLE inodes (
  id INTEGER PRIMARY KEY AUTOINCREMENT,
  backing_ino INTEGER NOT NULL,
  backing_gen INTEGER NOT NULL,
  fuse_gen INTEGER NOT NULL,
  handle_type INTEGER NULL,
  handle BLOB NULL,
  attrs_valid INTEGER NOT NULL DEFAULT 0,
  mode INTEGER,
  nlink INTEGER,
  uid INTEGER,
  gid INTEGER,
  rdev INTEGER,
  size INTEGER,
  blocks INTEGER,
  blksize INTEGER,
  atime_s INTEGER,
  atime_ns INTEGER,
  mtime_s INTEGER,
  mtime_ns INTEGER,
  ctime_s INTEGER,
  ctime_ns INTEGER,
  btime_s INTEGER,
  btime_ns INTEGER,
  xattrs_complete INTEGER NOT NULL DEFAULT 0,
  removing_only_link INTEGER NOT NULL DEFAULT 0,
  UNIQUE (backing_ino, backing_gen)
) STRICT;

-- Not used (F3078).
CREATE TABLE kept_rows (
  inode INTEGER PRIMARY KEY
) STRICT;

-- The rows with a recorded link count of 0 (an unnamed O_TMPFILE file, an
-- unlinked file dcfs has open): cache::ForgetUnnamedRows, at every start,
-- reads only these (step 12.4b), not the whole table.
CREATE INDEX inodes_unlinked ON inodes (id) WHERE nlink = 0;

-- Cached directory entries, each in an explicit state:
--   present  the name exists and is `inode`;
--   absent   the name is known not to exist (a negative entry);
--   unknown  what the name leads to is not known (e.g. phase 1 of a mutation
--            that is about to change it; its inode row was deleted). It may
--            be `listed`: a reading of the directory met it, and nobody has
--            looked at its object (d_ino, below);
--   refused  the name exists on the backing filesystem but dcfs refuses to
--            cache what is behind it (a btrfs subvolume below SOURCE; see
--            README.md's Limitations): it is served as a stub directory
--            (its `subvolumes` row) and must never be reported absent
--            (ENOENT).
-- A name with no row is absent if its directory's children_complete is set,
-- unknown otherwise. Deliberately an ordinary rowid table, not WITHOUT
-- ROWID: the readdir cursor is defined as a dentry's rowid, so the implicit
-- rowid column (and an index to look entries up by inode) is exactly what's
-- needed.
CREATE TABLE dentries (
  parent INTEGER NOT NULL REFERENCES inodes (id) ON DELETE CASCADE,
  name BLOB NOT NULL,
  state TEXT NOT NULL
      CHECK (state IN ('present', 'absent', 'unknown', 'refused')),
  -- No ON DELETE action: the trigger below makes these rows unknown first.
  inode INTEGER NULL REFERENCES inodes (id),
  -- What a listed name's directory says of it, which is all that a READDIR
  -- gives: the inode number and the file type (S_IFMT's bits; NULL if it does
  -- not say). Any other write of the row takes them away. Beside `unknown`,
  -- and no state of its own, so that whoever asks for the object probes the
  -- name.
  d_ino INTEGER NULL CHECK (d_ino IS NULL OR state = 'unknown'),
  d_type INTEGER NULL CHECK (d_type IS NULL OR d_ino IS NOT NULL),
  CHECK ((state = 'present') = (inode IS NOT NULL)),
  PRIMARY KEY (parent, name)
) STRICT;

CREATE INDEX dentries_inode ON dentries (inode);

-- The two directory-wide questions a listing asks (cache::ListDir and
-- cache::GetListingState), as partial indexes holding only the rows that
-- answer them: "the present names of `parent` after rowid `cursor`, in
-- rowid order" is a range scan of dentries_present (an index's entries are
-- ordered by rowid after their key columns), with no sort; "does `parent`
-- have an unknown name" is a lookup in dentries_unknown and, for a listing
-- that needs the objects, in dentries_listed, two that no row is in both of (a
-- mutation makes its names unknown, and pays for one). Without them the
-- planner used the primary key's index for `parent = ?` and then scanned and
-- sorted every entry of the directory for each page of 64 names, so listing n
-- names cost O(n^2) (Phase 6.2: 10000 names took 3.5 s). The queries must
-- keep the literal state they are indexed by, or SQLite will not use the
-- index.
CREATE INDEX dentries_present ON dentries (parent) WHERE state = 'present';
CREATE INDEX dentries_unknown ON dentries (parent)
  WHERE state = 'unknown' AND d_ino IS NULL;
CREATE INDEX dentries_listed ON dentries (parent) WHERE d_ino IS NOT NULL;
-- The subvolumes a listing shows next to the present names (cache::ListDir
-- merges the two in rowid order); a directory rarely has any.
CREATE INDEX dentries_refused ON dentries (parent) WHERE state = 'refused';

-- Deleting an inode row (an invalidation) forgets what it was, not the names
-- that led to it: those become unknown, never absent (audit F8).
CREATE TRIGGER inodes_delete_unknowns BEFORE DELETE ON inodes BEGIN
  UPDATE dentries SET state = 'unknown', inode = NULL WHERE inode = OLD.id;
END;

-- The stub directory a refused dentry is served as: the btrfs subvolume at
-- the name (docs/plan/notes/clone-of-source-plan-2026-12-15.md, slice S5a).
-- A row exists while dentry (parent, name) is 'refused', or 'unknown' since
-- it was (forgotten: a mutation's phase 1, cache::ForgetNegativeDentries
-- before a relisting), so that a kernel holding its nodeid is answered
-- meanwhile. cache::SetRefused writes both in one transaction; the triggers
-- below delete the row when the dentry is recorded present or absent
-- (relisted as something else, or gone) or deleted, and the foreign key with
-- its parent.
--   id        its FUSE nodeid (and the inode number it reports): 2^63 plus
--             its tree id (dcfs/subvolume.h), so negative as a signed 64-bit
--             SQLite integer. Derived from the subvolume, not handed out: a
--             wiped or fresh cache derives the same one. Not unique: a
--             subvolume moved behind dcfs's back is at its old name until
--             that is relisted. A snapshot's placeholder of a nested
--             subvolume has none to derive: its own, from 2^63 + 2^62 up,
--             handed out once (cache_state.last_placeholder_id).
--   fuse_gen  its FUSE generation, derived from its uuid (a placeholder's:
--             random, drawn with its row, as inodes.fuse_gen): nonzero.
--   the attribute columns: the subvolume root's statx when the name was
--             last probed. Writes inside it never reach dcfs, so a reply
--             carries the statx of a descriptor pinned on the root instead
--             (russ, 2026-12-15, Q3 refined: "Yes. Option 2.";
--             DirCacheFS::PinnedRootStat), and a READDIR reads only the
--             type here.
CREATE TABLE subvolumes (
  parent INTEGER NOT NULL REFERENCES inodes (id) ON DELETE CASCADE,
  name BLOB NOT NULL,
  id INTEGER NOT NULL CHECK (id < 0),
  fuse_gen INTEGER NOT NULL CHECK (fuse_gen > 0),
  mode INTEGER NOT NULL,
  nlink INTEGER NOT NULL,
  uid INTEGER NOT NULL,
  gid INTEGER NOT NULL,
  rdev INTEGER NOT NULL,
  size INTEGER NOT NULL,
  blocks INTEGER NOT NULL,
  blksize INTEGER NOT NULL,
  atime_s INTEGER NOT NULL,
  atime_ns INTEGER NOT NULL,
  mtime_s INTEGER NOT NULL,
  mtime_ns INTEGER NOT NULL,
  ctime_s INTEGER NOT NULL,
  ctime_ns INTEGER NOT NULL,
  -- Both NULL when the backing reported no birth time, as inodes.
  btime_s INTEGER NULL,
  btime_ns INTEGER NULL,
  PRIMARY KEY (parent, name)
) STRICT;

-- A request names a stub by its nodeid (cache::GetSubvolume).
CREATE INDEX subvolumes_id ON subvolumes (id);

CREATE TRIGGER subvolumes_dropped AFTER DELETE ON subvolumes BEGIN
  UPDATE cache_state SET subvolume_rows_dropped = subvolume_rows_dropped + 1
    WHERE id = 1;
END;

CREATE TRIGGER dentries_unrefused AFTER UPDATE OF state ON dentries
    WHEN OLD.state IN ('refused', 'unknown')
         AND NEW.state IN ('present', 'absent') BEGIN
  DELETE FROM subvolumes WHERE parent = OLD.parent AND name = OLD.name;
END;

CREATE TRIGGER dentries_refused_deleted AFTER DELETE ON dentries
    WHEN OLD.state IN ('refused', 'unknown') BEGIN
  DELETE FROM subvolumes WHERE parent = OLD.parent AND name = OLD.name;
END;

-- epoch: bumped by every write that clears children_complete, so that a
-- mutation's phase 3 can restore the completeness its own phase 1 cleared
-- only if nothing else cleared it meanwhile (cache::RestoreDirComplete). While
-- it is 0 no change of the directory behind dcfs was seen, and a first listing
-- probes no name that a lookup has read (dcfs/backing.cc:TakeKnown). So a
-- recovery leaves it alone where children_complete is 0 already.
CREATE TABLE directories (
  inode INTEGER PRIMARY KEY REFERENCES inodes (id) ON DELETE CASCADE,
  children_complete INTEGER NOT NULL DEFAULT 0,  -- bool
  epoch INTEGER NOT NULL DEFAULT 0
) STRICT;

CREATE TABLE symlinks (
  inode INTEGER PRIMARY KEY REFERENCES inodes (id) ON DELETE CASCADE,
  target BLOB NOT NULL
) STRICT;

-- One row per xattr name whose state is known to differ from what
-- inodes.xattrs_complete says about names with no row: 'present' (with
-- its value), 'absent' (known not to exist, even while the set is
-- incomplete), or 'unknown' (e.g. phase 1 of a mutation that is about to
-- change it, even while the set is complete). `recorded` (an 'unknown' row
-- only): the whole-set record itself left the name unknown, the
-- security.capability it read present while a mapping may remove it
-- (cache::RecordXattrSet; row F3014). Nothing is served from it: it only
-- tells that unknown from a mutation's (cache::XattrsRecordedWhole), and
-- every other write of the row clears it.
CREATE TABLE xattrs (
  inode INTEGER NOT NULL REFERENCES inodes (id) ON DELETE CASCADE,
  name BLOB NOT NULL,
  state TEXT NOT NULL CHECK (state IN ('present', 'absent', 'unknown')),
  value BLOB NULL,
  recorded INTEGER NOT NULL DEFAULT 0 CHECK (recorded IN (0, 1)),
  CHECK ((state = 'present') = (value IS NOT NULL)),
  CHECK (recorded = 0 OR state = 'unknown'),
  PRIMARY KEY (inode, name)
) STRICT;

-- The durable dirty set: every inode whose cached attributes, dentries (as
-- a parent), symlink target or xattrs a mutation has changed since the
-- backing filesystems were last synced (SyncBacking: syncfs, then
-- DELETE FROM dirty). Phase 1 of every mutation inserts the inodes it is
-- about to change, in a transaction committed with synchronous=FULL, before
-- the backing syscall; phase 3 never removes rows. After an unclean
-- shutdown, startup recovery (cache::RecoverDirty) treats everything cached
-- about these inodes as unknown, which is exactly what a power loss may
-- have made disagree with the backing filesystems, and keeps the rows: only
-- a sync point removes them. No foreign key: a row
-- may outlive its inode (recovery skips it), and must not vanish with it.
--
-- reason (formal/dcfs_base.tla's FDirtyVals): what the row stands for.
--   'mutation'  a mutation's phase 1 (or a write's, or a file kept for a
--               dead connection): recovery forgets everything cached about
--               the inode, its names and listing included, and the start
--               probes it. A mutation's phase 1 makes a row this, whatever
--               it was.
--   'atime'     (step 23.8) only a regular file's access time, which the
--               backing filesystem changes on its own reads and writes back
--               lazily: a cold read-only open's row (the reads it allows),
--               and any record of the attributes of a file dcfs holds open
--               (they may carry an access time not written back yet).
--               Recovery forgets the attributes alone.
--   'store'     (row F3014) an unseen store's: a written hold's late close
--               on the same boot (cache::MarkUnseenStore), a mapping having
--               maybe stored or punched a hole since the last sync point
--               with no request. Recovery forgets the attributes and
--               security.capability (a punch removes it), nothing else.
--               Never made 'atime' again.
-- Only 'mutation' rows make a sync point run (Context::dirty.any) once old;
-- 'atime' rows once older than the dirtytime expiry; 'store' rows never by
-- themselves: such a syncfs would force the write-back the backing mount
-- defers (lazytime: by a day), and a 'store' row only covers what a power
-- loss could undo, which any later sync point covers.
--
-- seq (row F150): the dirty table's clock (Context::dirty.seq) when the row
-- was inserted, or when a sync point last kept it; an insert that finds the
-- row leaves it. A sync point's snapshot is that clock at BeginSync, one
-- number: the rows it saw are those with seq at most it, since every later
-- insert or keep takes a later value. So no sync point holds the dirty set
-- in memory (docs/rules/design/bounded-memory.md). No default: an insert
-- that forgot it would be a row a sync point already running could clear.
--
-- carried: 1 for a row this run carries from an orderly stop as that stop
-- left it (CarryDirty), until a mutation's phase 1 marks its inode again
-- (InsertDirty sets it 0 in the phase 1's own commit, so before the backing
-- changes). A start after a crash of the daemon alone, on the same boot over
-- the same instance of the backing filesystem, recovers only the rows with
-- 0: the crashed run did not change the others' objects
-- (formal/dcfs_steps.tla, CarriedAcross; known_bugs/carry_touched_row).
--
-- needs (row F3061; cache::DirtyNeeds; formal/writeback.tla, Needs): what has
-- to be made durable before the row may go, a higher value covering the
-- lower ones, so a row's only rises while it is there:
--   0  created: a new object not changed since its create, which its
--      directory's durability brings with it.
--   1  changed: any later change of the object, a rename and a link too.
--   2  written: its data may have grown it, by an open for writing or by
--      stores no request shows (row F3025: any row made while such stores may
--      come).
--   3  failed: an fsync of it was told that its data could not be written, so
--      its size may never reach the disk, and the kernel says so once: the
--      next fsync returns 0. No sync point tries or clears such a row, and
--      only a start on another boot, which shows what the disk has, makes it
--      changed again: another mount may show the superblock that failed.
--
-- untold: the errno of that failure while no program has been told of it, which
-- the next fsync of the file by one is told
-- (cache::TellWriteError); else 0.
--
-- fuse_gen: the generation (inodes.fuse_gen) of the inode row that went last
-- while this row was there, which the trigger below writes in the deletion's
-- own transaction; NULL if none has. The same nodeid may come back, for the
-- same object, whose failure is then still to be told of, or for another that
-- the source has given the inode number: the generation tells which
-- (cache::StartClean).
CREATE TABLE dirty (
  inode INTEGER PRIMARY KEY,
  -- (Not an IN list: SQLite builds a table for one of more than two values
  -- each time a statement runs, in every phase 1.)
  reason TEXT NOT NULL DEFAULT 'mutation'
    CHECK (reason = 'mutation' OR reason = 'atime' OR reason = 'store'),
  seq INTEGER NOT NULL,
  carried INTEGER NOT NULL DEFAULT 0 CHECK (carried IN (0, 1)),
  needs INTEGER NOT NULL DEFAULT 1 CHECK (needs BETWEEN 0 AND 3),
  untold INTEGER NOT NULL DEFAULT 0,
  fuse_gen INTEGER NULL
) STRICT;

CREATE TRIGGER inodes_deleted_dirty AFTER DELETE ON inodes BEGIN
  UPDATE dirty SET fuse_gen = OLD.fuse_gen WHERE inode = OLD.id;
END;

CREATE TRIGGER inodes_inserted_dirty AFTER INSERT ON inodes BEGIN
  DELETE FROM dirty WHERE inode = NEW.id AND fuse_gen != NEW.fuse_gen;
END;

-- The regular files dcfs holds a backing descriptor for (a passthrough
-- open), whose attributes are unknown on read (russ, 2026-12-19, row
-- F1630; formal/dcfs_atime.tla's fHeldMark and fKnown): the kernel may
-- read such a file at any moment, which moves its access time on the
-- backing filesystem alone, so nothing records its attributes current
-- while it is held, and its last release records what a statx reads then
-- (DirCacheFS::Release). A cold read-only open writes the row, in the
-- transaction that makes the attributes unknown (cache::HoldInode), and the
-- last release deletes it in the transaction that records
-- (FillReleasedAttrs, dcfs/backing.h). A writable open writes a written
-- hold (below) in its phase 1 (cache::BeginWrites). A row the last run left
-- (a crash, a stop with the file open) names a file whose last release it
-- never recorded: the start delivers that release late (LateClose), or,
-- while a FUSE connection of an earlier run lives, keeps the file unknown
-- until every such connection has gone (StartRun; held_mounts below).
--   copied   1: the attribute columns are a copy of the inode's attributes
--            as they were, current, at the cold open, which the last
--            release compares its statx with: unchanged, the record is
--            clean. 0: no copy (they were unknown, or a writable open
--            came since, whose writes move them); the columns mean
--            nothing then.
--   the attribute columns: as inodes', the copy's.
--   written  1: a written hold (row F3014; formal/dcfs_atime.tla's fWHold),
--            from a writable open's phase 1 to the kernel's last FORGET of
--            the file (DirCacheFS::ReconcileWritten), not to its last
--            release: a shared writable mapping outlives the open and
--            stores to the backing file with no request
--            (kernel_facts_mapping_test). Its attributes and
--            security.capability are never recorded while it stands. A
--            stop keeps it and stays clean; the next start keeps the file
--            if a connection of the last run lives, else ends the hold
--            reading nothing and, on the same boot, marks the dirty row an
--            unseen store's (LateClose). 0: an open's hold.
CREATE TABLE held_inodes (
  inode INTEGER PRIMARY KEY REFERENCES inodes (id) ON DELETE CASCADE,
  copied INTEGER NOT NULL CHECK (copied IN (0, 1)),
  written INTEGER NOT NULL DEFAULT 0 CHECK (written IN (0, 1)),
  mode INTEGER,
  nlink INTEGER,
  uid INTEGER,
  gid INTEGER,
  rdev INTEGER,
  size INTEGER,
  blocks INTEGER,
  blksize INTEGER,
  atime_s INTEGER,
  atime_ns INTEGER,
  mtime_s INTEGER,
  mtime_ns INTEGER,
  ctime_s INTEGER,
  ctime_ns INTEGER,
  btime_s INTEGER,
  btime_ns INTEGER
) STRICT;

-- The FUSE connections of this cache's runs (row F1630, option 1): a
-- passthrough read or write needs no daemon, so a program that held a file
-- open when a run stopped or crashed goes on reading or writing it through
-- that run's dead mount. A run adds its own connection once mounted; a row
-- goes when a start or a run finds the connection gone (main.cc,
-- LiveDeadConnections; DirCacheFS::CheckDeadConnections), or with its own
-- run's clean stop if its mount's superblock is gone by then (FinishRun;
-- dcfs/superblock_probe.h). connection is its
-- number (the minor of the mount's device, the name of its directory in
-- fusectl), which alone names it (bedrock/fusectl.h, ConnectionLives, says why
-- no inode does): the directory exists exactly as long as the connection's
-- superblock (fs/fuse/inode.c:fuse_ctl_add_conn at setup,
-- fuse_conn_destroy's fuse_ctl_remove_conn at its kill), which an open file
-- or a mapping on the dead mount pins (kernel_facts_fusectl_test).
-- Pinned: FusectlFactsTest.OpenFileAfterUmountLAfterAKill
-- Pinned: FusectlFactsTest.MappingAfterUmountLAfterAKill
CREATE TABLE held_mounts (
  connection INTEGER PRIMARY KEY
) STRICT;

-- What a later run has to know of the removed files that dcfs keeps by hidden
-- names, on an NFS source (dcfs/hidden_name_notes.h; formal/nfs_removal.tla,
-- rules 4, 5 and 13). It is of the backing filesystem and is nowhere else, so
-- these four tables stay when a start makes a cold cache (kTablesOfNotes in
-- dcfs/migrate.h).
--
-- The key of those names. Never logged. No row until the first start over an
-- NFS source, which makes it.
CREATE TABLE IF NOT EXISTS hidden_name_key (
  id INTEGER PRIMARY KEY CHECK (id = 1),
  key BLOB NOT NULL
) STRICT;

-- The directories in which a run made a hidden name, or was about to: the
-- directory's handle, the run's boot, and the number of its FUSE connection.
CREATE TABLE IF NOT EXISTS noted_directories (
  seq INTEGER PRIMARY KEY,
  handle_type INTEGER NOT NULL,
  handle BLOB NOT NULL,
  boot_id TEXT NOT NULL,
  connection INTEGER NOT NULL,
  UNIQUE (handle_type, handle, boot_id, connection)
) STRICT;

-- The one name, if any, that a replacement took from its file and that is no
-- file's yet: the directory's handle, the name, and the file's hidden one.
CREATE TABLE IF NOT EXISTS taken_name (
  id INTEGER PRIMARY KEY CHECK (id = 1),
  handle_type INTEGER NOT NULL,
  handle BLOB NOT NULL,
  name BLOB NOT NULL,
  hidden_name BLOB NOT NULL
) STRICT;

-- The objects that a killed run was changing, by their handles, until the
-- client machine boots: the server may still do that change. `changed` is 0 for
-- one that was found in such a directory since.
CREATE TABLE IF NOT EXISTS late_objects (
  handle_type INTEGER NOT NULL,
  handle BLOB NOT NULL,
  ino INTEGER NOT NULL,
  changed INTEGER NOT NULL CHECK (changed IN (0, 1)),
  boot_id TEXT NOT NULL,
  PRIMARY KEY (handle_type, handle)
) STRICT;
