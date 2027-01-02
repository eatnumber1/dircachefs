// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
#ifndef DCFS_SQL_STATEMENTS_H_
#define DCFS_SQL_STATEMENTS_H_

#include <array>
#include <span>
#include <string_view>

#include "dcfs/fixed_string.h"

namespace dcfs {

// Fragments for attribute columns, matching the order BindAttrs binds them,
// joined into the statements below at compile time.
inline constexpr auto kAttrExcluded = FixedString(
    "mode = excluded.mode, nlink = excluded.nlink, uid = excluded.uid, "
    "gid = excluded.gid, rdev = excluded.rdev, size = excluded.size, "
    "blocks = excluded.blocks, blksize = excluded.blksize, "
    "atime_s = excluded.atime_s, atime_ns = excluded.atime_ns, "
    "mtime_s = excluded.mtime_s, mtime_ns = excluded.mtime_ns, "
    "ctime_s = excluded.ctime_s, ctime_ns = excluded.ctime_ns, "
    "btime_s = excluded.btime_s, btime_ns = excluded.btime_ns");

// Of an object that is not known to be outside every mountpoint name (nlink
// NULL) no later time is kept: programs change it without dcfs.
inline constexpr auto kKeepStamp = FixedString(
    "nlink IS NOT NULL AND (mode & 61440) IN (16384, 40960) AND (mode & 61440) "
    "= (:mode & 61440) "
    "AND (atime_s > :atime_s OR (atime_s = :atime_s AND atime_ns > "
    ":atime_ns))");

// The attribute assignments of the writers that keep (R2 of the btime
// design note): kSqlUpdateMatchingRow (UpsertInode's match), kSqlUpdateRoot
// (UpsertRoot) and kSqlUpdateAttr (UpdateAttr). The birth time a reply does
// not report binds NULL, and COALESCE keeps the row's known one over it; a
// reported one, the epoch included, overwrites. kAttrExcluded (only
// kSqlPutSubvolume) overwrites instead: the row stands for a name, and the
// subvolume there may be another.
inline constexpr auto kAttrAssignments =
    FixedString(
        "attrs_valid = 1, "
        "mode = :mode, nlink = ?, uid = ?, gid = ?, rdev = ?, "
        "size = ?, blocks = ?, blksize = ?, "
        "atime_s = CASE WHEN ") +
    kKeepStamp +
    FixedString(
        " THEN atime_s ELSE :atime_s END, "
        "atime_ns = CASE WHEN ") +
    kKeepStamp +
    FixedString(
        " THEN atime_ns ELSE :atime_ns "
        "END, "
        "mtime_s = ?, mtime_ns = ?, ctime_s = ?, ctime_ns = ?, "
        "btime_s = COALESCE(?, btime_s), "
        "btime_ns = COALESCE(?, btime_ns)");

inline constexpr auto kAttrColumns = FixedString(
    "mode, nlink, uid, gid, rdev, size, blocks, blksize, atime_s, atime_ns, "
    "mtime_s, mtime_ns, ctime_s, ctime_ns, btime_s, btime_ns");

inline constexpr auto kAttrNulls = FixedString(
    "NULL, NULL, NULL, NULL, NULL, NULL, NULL, NULL, NULL, NULL, NULL, NULL, "
    "NULL, NULL, NULL, NULL");

inline constexpr auto kAttrPlaceholders =
    FixedString("?, ?, ?, ?, ?, ?, ?, ?, ?, ?, ?, ?, ?, ?, ?, ?");

inline constexpr int kNumAttrColumns = 16;

// SQL statements prepared by dcfs/metadata_cache.cc.
inline constexpr std::string_view kSqlRequireInode =
    "SELECT 1 FROM inodes WHERE id = ?";

inline constexpr std::string_view kSqlMarkIncomplete =
    "UPDATE directories SET children_complete = 0, "
    "epoch = epoch + 1 WHERE inode = ?";

inline constexpr std::string_view kSqlLookup =
    "SELECT d.state, d.inode, s.id FROM dentries d "
    "LEFT JOIN subvolumes s ON s.parent = d.parent AND s.name = d.name "
    "WHERE d.parent = ? AND d.name = ?";

inline constexpr auto kSqlGetAttrText =
    FixedString("SELECT attrs_valid, fuse_gen, backing_ino, backing_gen, ") +
    kAttrColumns + FixedString(" FROM inodes WHERE id = ?");

inline constexpr std::string_view kSqlGetAttr = kSqlGetAttrText;

// kSqlGetAttr's columns and the handle's type and bytes.
inline constexpr auto kSqlGetAttrAndHandleText =
    FixedString("SELECT attrs_valid, fuse_gen, backing_ino, backing_gen, ") +
    kAttrColumns +
    FixedString(", handle_type, handle FROM inodes WHERE id = ?");

inline constexpr std::string_view kSqlGetAttrAndHandle =
    kSqlGetAttrAndHandleText;

// The row of subvolume nodeid ?1: the one inserted last, if another name
// holds it too (schema.sql's `subvolumes`).
inline constexpr auto kSqlGetSubvolumeText =
    FixedString("SELECT parent, name, id, fuse_gen, ") + kAttrColumns +
    FixedString(" FROM subvolumes WHERE id = ? ORDER BY rowid DESC LIMIT 1");
inline constexpr auto kSqlFindSubvolumeText =
    FixedString("SELECT parent, name, id, fuse_gen, ") + kAttrColumns +
    FixedString(" FROM subvolumes WHERE parent = ? AND name = ?");

// How many `subvolumes` rows have been deleted: the sweep of the pins whose
// row went (DirCacheFS::SweepPins) looks only once it has moved.
inline constexpr std::string_view kSqlGetSubvolumeRowsDropped =
    "SELECT subvolume_rows_dropped FROM cache_state WHERE id = 1";

inline constexpr std::string_view kSqlGetSubvolume = kSqlGetSubvolumeText;
inline constexpr std::string_view kSqlFindSubvolume = kSqlFindSubvolumeText;

inline constexpr std::string_view kSqlGetGeneration =
    "SELECT fuse_gen FROM inodes WHERE id = ?";

inline constexpr auto kSqlListDirText =
    FixedString(
        "SELECT d.rowid, d.name, d.inode, i.attrs_valid, i.fuse_gen, "
        "i.backing_ino, i.backing_gen, ") +
    kAttrColumns +
    FixedString(
        " FROM dentries d JOIN inodes i ON i.id = d.inode "
        "WHERE d.parent = ?1 AND d.rowid > ?2 AND d.state = 'present' "
        "UNION ALL "
        "SELECT d.rowid, d.name, s.id, NULL, NULL, NULL, NULL, ") +
    kAttrNulls +
    FixedString(
        " FROM dentries d JOIN subvolumes s ON s.parent = d.parent AND "
        "s.name = d.name "
        "WHERE d.parent = ?1 AND d.rowid > ?2 AND d.state = 'refused' "
        "ORDER BY 1 LIMIT ?3");

inline constexpr std::string_view kSqlListDir = kSqlListDirText;

// The listed names (schema.sql) that a listing of the names gives beside those.
inline constexpr std::string_view kSqlListedRows =
    "SELECT rowid, name, d_ino, d_type FROM dentries "
    "WHERE parent = ? AND rowid > ? AND d_ino IS NOT NULL "
    "ORDER BY rowid LIMIT ?";

inline constexpr std::string_view kSqlChildrenComplete =
    "SELECT children_complete FROM directories WHERE inode = ?";

// All in one statement: a listing reads them for every reply.
inline constexpr std::string_view kSqlGetListingState =
    "SELECT children_complete, "
    "(SELECT rowid FROM dentries WHERE parent = ?1 AND rowid > ?2 "
    "AND state = 'unknown' AND d_ino IS NULL ORDER BY rowid LIMIT 1), "
    "NULL FROM directories WHERE inode = ?1";
// For a listing that needs the objects: the first listed name too.
inline constexpr std::string_view kSqlGetObjectListingState =
    "SELECT children_complete, "
    "(SELECT rowid FROM dentries WHERE parent = ?1 AND rowid > ?2 "
    "AND state = 'unknown' AND d_ino IS NULL ORDER BY rowid LIMIT 1), "
    "(SELECT rowid FROM dentries WHERE parent = ?1 AND rowid > ?2 "
    "AND d_ino IS NOT NULL ORDER BY rowid LIMIT 1) "
    "FROM directories WHERE inode = ?1";

// With what TouchAtime asks of the row, so that it reads nothing for it.
inline constexpr std::string_view kSqlReadLink =
    "SELECT target, attrs_valid, atime_s, atime_ns, mtime_s, mtime_ns, "
    "ctime_s, ctime_ns FROM symlinks JOIN inodes ON id = inode "
    "WHERE inode = ?";

inline constexpr std::string_view kSqlXattrsComplete =
    "SELECT xattrs_complete FROM inodes WHERE id = ?";

inline constexpr std::string_view kSqlAnyXattrUnknown =
    "SELECT 1 FROM xattrs WHERE inode = ? AND state = 'unknown' "
    "LIMIT 1";

// A row if inode ?1's xattr set is complete with no name unknown but ?2
// where the record itself left it unknown (cache::XattrsRecordedWhole):
// one step.
inline constexpr std::string_view kSqlXattrsRecordedWhole =
    "SELECT 1 FROM inodes WHERE id = ?1 AND xattrs_complete AND NOT EXISTS ("
    "SELECT 1 FROM xattrs WHERE inode = ?1 AND state = 'unknown' "
    "AND (name != ?2 OR recorded = 0))";

inline constexpr std::string_view kSqlListPresentXattrs =
    "SELECT name FROM xattrs WHERE inode = ? AND state = 'present' "
    "ORDER BY name";

inline constexpr std::string_view kSqlGetXattr =
    "SELECT state, value FROM xattrs WHERE inode = ? AND name = ?";

inline constexpr std::string_view kSqlGetHandle =
    "SELECT handle_type, handle FROM inodes WHERE id = ?";

inline constexpr std::string_view kSqlPresentDentryByInode =
    "SELECT parent, name FROM dentries WHERE inode = ? AND "
    "state = 'present' LIMIT 1";

inline constexpr std::string_view kSqlParentOf =
    "SELECT d.parent FROM inodes i LEFT JOIN dentries d "
    "ON d.inode = i.id AND d.state = 'present' WHERE i.id = ? "
    "LIMIT 2";

inline constexpr std::string_view kSqlFindMatchingInodes =
    "SELECT id, fuse_gen, backing_gen, handle_type, handle, "
    "btime_s, btime_ns FROM inodes "
    "WHERE backing_ino = ?";

inline constexpr auto kSqlUpdateMatchingRowText =
    FixedString(
        "UPDATE inodes SET handle_type = ?, handle = "
        "?, ") +
    kAttrAssignments + FixedString(" WHERE id = ?");

inline constexpr std::string_view kSqlUpdateMatchingRow =
    kSqlUpdateMatchingRowText;

// UpdateMatchingRow and UpsertRoot for a statx whose times are not times
// (StatxTimesAreTimes): the identity and the handle are written, the row's
// attributes are left as they were and unknown, but for the link count, which
// must not stay below the object's (schema.sql, inodes.nlink). The root's mode
// too: its row starts with none, and it may have no other statx, while what is
// done to directories asks for its type (kSqlMarkDirectoriesFailed).
inline constexpr std::string_view kSqlUpdateMatchingHandle =
    "UPDATE inodes SET attrs_valid = 0, handle_type = ?, handle = ?, "
    "nlink = ? WHERE id = ?";

// UpsertInode of a row that its fill may not fill (CanFill): the handle is
// written, and nothing else, the link count least of all, which a LINK since
// the fill's read may have raised.
inline constexpr std::string_view kSqlUpdateOverlappedHandle =
    "UPDATE inodes SET handle_type = ?, attrs_valid = 0, handle = ? "
    "WHERE id = ?";

inline constexpr std::string_view kSqlUpdateRootIdentity =
    "UPDATE inodes SET backing_ino = ?, backing_gen = ?, handle_type = ?, "
    "handle = ?, attrs_valid = 0, mode = ?, nlink = ? WHERE id = ?";

inline constexpr auto kSqlInsertNewRowText =
    FixedString(
        "INSERT INTO inodes (backing_ino, "
        "backing_gen, fuse_gen, handle_type, handle, "
        "attrs_valid, ") +
    kAttrColumns + FixedString(") VALUES (?, ?, ?, ?, ?, 1, ") +
    kAttrPlaceholders + FixedString(")");

inline constexpr std::string_view kSqlInsertNewRow = kSqlInsertNewRowText;

inline constexpr auto kSqlReinstateInodeText =
    FixedString(
        "INSERT INTO inodes (id, backing_ino, "
        "backing_gen, fuse_gen, handle_type, handle, "
        "attrs_valid, ") +
    kAttrColumns + FixedString(") VALUES (?, ?, ?, ?, ?, ?, 1, ") +
    kAttrPlaceholders + FixedString(")");

inline constexpr std::string_view kSqlReinstateInode = kSqlReinstateInodeText;

inline constexpr std::string_view kSqlFindStaleRootInodes =
    "SELECT id FROM inodes "
    "WHERE backing_ino = ? AND id != ?";

inline constexpr auto kSqlUpdateRootText =
    FixedString(
        "UPDATE inodes SET backing_ino = ?, backing_gen = ?, "
        "handle_type = ?, handle = ?, ") +
    kAttrAssignments + FixedString(" WHERE id = ?");

inline constexpr std::string_view kSqlUpdateRoot = kSqlUpdateRootText;

inline constexpr std::string_view kSqlPutDentry =
    "INSERT INTO dentries (parent, name, state, inode, d_ino, d_type) "
    "VALUES (?, ?, ?, ?, ?, ?) "
    "ON CONFLICT (parent, name) DO UPDATE SET "
    "state = excluded.state, inode = excluded.inode, "
    "d_ino = excluded.d_ino, d_type = excluded.d_type";

// A refused dentry's subvolume: written in place, or put in place of
// another's (SetRefused).
inline constexpr auto kSqlPutSubvolumeText =
    FixedString("INSERT INTO subvolumes (parent, name, id, fuse_gen, ") +
    kAttrColumns + FixedString(") VALUES (?, ?, ?, ?, ") + kAttrPlaceholders +
    FixedString(
        ") ON CONFLICT (parent, name) DO UPDATE SET id = excluded.id, "
        "fuse_gen = excluded.fuse_gen, ") +
    kAttrExcluded;

inline constexpr std::string_view kSqlPutSubvolume = kSqlPutSubvolumeText;

inline constexpr std::string_view kSqlMarkDirComplete =
    "INSERT INTO directories (inode, children_complete) "
    "VALUES (?, ?) ON CONFLICT (inode) DO UPDATE SET "
    "children_complete = excluded.children_complete, "
    "epoch = epoch + (excluded.children_complete = 0)";

inline constexpr std::string_view kSqlDirEpoch =
    "SELECT epoch FROM directories WHERE inode = ?";

inline constexpr std::string_view kSqlEnsureDirectory =
    "INSERT INTO directories (inode, children_complete) "
    "VALUES (?, 0) ON CONFLICT (inode) DO NOTHING";

inline constexpr std::string_view kSqlSelectDentryNamesInParent =
    "SELECT name FROM dentries WHERE parent = ?";

// inodes.nlink says whether an object is known to be outside every mountpoint
// name (KnownOutside).
inline constexpr std::string_view kSqlKnownOutside =
    "SELECT 1 FROM inodes WHERE id = ? AND nlink IS NOT NULL";
inline constexpr std::string_view kSqlModeIfNotKnownOutside =
    "SELECT mode FROM inodes WHERE id = ? AND nlink IS NULL";
inline constexpr std::string_view kSqlForgetSide =
    "UPDATE inodes SET nlink = NULL, attrs_valid = 0 WHERE id = ?";
inline constexpr std::string_view kSqlCountNamesOf =
    "SELECT COUNT(*) FROM dentries WHERE inode = ?";

// ForgetSides: all of a directory's names at once.
inline constexpr std::string_view kSqlDeleteDentriesOfParent =
    "DELETE FROM dentries WHERE parent = ?";

inline constexpr std::string_view kSqlEnsureDentry =
    "INSERT INTO dentries (parent, name, state) VALUES (?, ?, 'unknown') "
    "ON CONFLICT (parent, name) DO NOTHING";

inline constexpr std::string_view kSqlIsNameLeftUnknown =
    "SELECT 1 FROM dentries "
    "WHERE parent = ? AND name = ? AND state = 'unknown' AND d_ino IS NULL";

inline constexpr std::string_view kSqlMoveDentryToTheEnd =
    "UPDATE dentries SET rowid = (SELECT MAX(rowid) + 1 FROM dentries) "
    "WHERE parent = ? AND name = ?";

inline constexpr std::string_view kSqlDeleteDentry =
    "DELETE FROM dentries WHERE parent = ? AND name = ?";

inline constexpr std::string_view kSqlNegativeDentriesToUnknown =
    "UPDATE dentries SET state = 'unknown' "
    "WHERE parent = ? AND state IN ('absent', 'refused')";

inline constexpr std::string_view kSqlPositiveDentriesToUnknown =
    "UPDATE dentries SET state = 'unknown', inode = NULL, d_ino = NULL, "
    "d_type = NULL "
    "WHERE parent = ? AND (state = 'present' OR d_ino IS NOT NULL)";

inline constexpr std::string_view kSqlInvalidateAttr =
    "UPDATE inodes SET attrs_valid = 0 WHERE id = ?";

// kSqlInvalidateAttr of an object a LINK gives a link.
inline constexpr std::string_view kSqlInvalidateLinked =
    "UPDATE inodes SET attrs_valid = 0, nlink = nlink + 1 WHERE id = ?";

// The phase 3 of a removal that could not read the object.
inline constexpr std::string_view kSqlCountLinkOff =
    "UPDATE inodes SET nlink = nlink - 1 WHERE id = ? AND nlink > 0";

inline constexpr auto kSqlUpdateAttrText = FixedString("UPDATE inodes SET ") +
                                           kAttrAssignments +
                                           FixedString(" WHERE id = ?");

inline constexpr std::string_view kSqlUpdateAttr = kSqlUpdateAttrText;

// A row that holds no times (its time pairs NULL) keeps none: the stamp
// written alone would give it an atime with no mtime or ctime.
inline constexpr std::string_view kSqlDropAtimeStamp =
    "UPDATE inodes SET atime_s = ?, atime_ns = 0 "
    "WHERE id = ? AND attrs_valid = 0 AND (mode & ?) IN (?, ?) "
    "AND atime_s IS NOT NULL";

// RestoreAtimeStamp: a directory's or symlink's dropped stamp put back, on
// a row still unknown that holds the drop's marker (kSqlDropAtimeStamp's
// atime_s): only what phase 1 dropped, untouched since.
inline constexpr std::string_view kSqlRestoreAtimeStamp =
    "UPDATE inodes SET atime_s = ?, atime_ns = ? "
    "WHERE id = ? AND attrs_valid = 0 AND (mode & ?) IN (?, ?) "
    "AND atime_s = ?";

inline constexpr std::string_view kSqlSelectTimesForTouchAtime =
    "SELECT attrs_valid, atime_s, atime_ns, mtime_s, mtime_ns, "
    "ctime_s, ctime_ns FROM inodes WHERE id = ?";

inline constexpr std::string_view kSqlUpdateAtime =
    "UPDATE inodes SET atime_s = ?, atime_ns = ? "
    "WHERE id = ? AND attrs_valid = 1 AND atime_s = ? "
    "AND atime_ns = ?";

inline constexpr std::string_view kSqlUpsertSymlink =
    "INSERT INTO symlinks (inode, target) VALUES (?, ?) "
    "ON CONFLICT (inode) DO UPDATE SET target = excluded.target";

inline constexpr std::string_view kSqlPutXattr =
    "INSERT INTO xattrs (inode, name, state, recorded, value) "
    "VALUES (?, ?, ?, ?, ?) "
    "ON CONFLICT (inode, name) DO UPDATE SET "
    "state = excluded.state, value = excluded.value, "
    "recorded = excluded.recorded";

// The absent row of inode ?1's name ?2, if the set is complete
// (cache::FillXattr).
inline constexpr std::string_view kSqlDropImpliedAbsentXattr =
    "DELETE FROM xattrs WHERE inode = ?1 AND name = ?2 AND state = 'absent' "
    "AND EXISTS (SELECT 1 FROM inodes WHERE id = ?1 AND xattrs_complete)";

inline constexpr std::string_view kSqlSetXattrsComplete =
    "UPDATE inodes SET xattrs_complete = ? WHERE id = ?";

inline constexpr std::string_view kSqlDeleteAllXattrs =
    "DELETE FROM xattrs WHERE inode = ?";

inline constexpr std::string_view kSqlDeleteInode =
    "DELETE FROM inodes WHERE id = ?";

// Of a row already there only what it needs may rise: a new object's directory
// covers it as it was made, not a read since.
inline constexpr std::string_view kSqlMarkAtimeDirty =
    "INSERT INTO dirty (inode, reason, seq) "
    "VALUES (?, 'atime', ?) ON CONFLICT (inode) DO UPDATE SET needs = 1 "
    "WHERE needs = 0";

// cache::MarkUnseenStore: a row an unseen store's, unless it is a
// mutation's (formal/dcfs_steps.tla, WrittenCloseCode); either way one a
// write may have grown (dirty.needs).
inline constexpr std::string_view kSqlMarkUnseenStore =
    "INSERT INTO dirty (inode, reason, seq, needs) VALUES (?, 'store', ?, 2) "
    "ON CONFLICT (inode) DO UPDATE SET "
    "needs = CASE WHEN needs < 2 THEN 2 ELSE needs END, "
    "reason = CASE reason WHEN 'atime' THEN 'store' ELSE reason END "
    "WHERE reason = 'atime' OR needs < 2";

// (A CASE, not MAX: that is a call of a function, which alone makes a rename
// 1% more instructions: dcfs/instruction_counts.txt.)
inline constexpr std::string_view kSqlInsertDirty =
    "INSERT INTO dirty (inode, reason, seq, needs) "
    "VALUES (?, 'mutation', ?, ?) "
    "ON CONFLICT (inode) DO UPDATE SET reason = 'mutation', carried = 0, "
    "needs = CASE WHEN needs < excluded.needs THEN excluded.needs "
    "ELSE needs END";

// A mutation's row that stays, for a phase 1 whose rows are durable already
// (BeginMutation).
inline constexpr std::string_view kSqlRaiseDirtyNeeds =
    "UPDATE dirty SET needs = ?1 WHERE inode = ?2 AND needs < ?1";

inline constexpr std::string_view kSqlCarryDirty =
    "UPDATE dirty SET carried = 1 WHERE carried = 0";

inline constexpr std::string_view kSqlUncarryDirty =
    "UPDATE dirty SET carried = 0 WHERE carried = 1";

inline constexpr std::string_view kSqlIsInodeDirty =
    "SELECT 1 FROM dirty WHERE inode = ?";

inline constexpr std::string_view kSqlIsInodeMutationDirty =
    "SELECT 1 FROM dirty WHERE inode = ? AND reason = 'mutation'";

// The reason as 0, a mutation's, or 1, another's; 2 for one the schema does
// not have, which ListRowsToRecover refuses.
inline constexpr std::string_view kSqlSelectRowsToRecover =
    "SELECT d.inode, CASE d.reason WHEN 'mutation' THEN 0 WHEN 'atime' THEN 1 "
    "WHEN 'store' THEN 1 ELSE 2 END AS reason, "
    "COALESCE(r.children_complete, 0) "
    "FROM dirty AS d LEFT JOIN directories AS r ON r.inode = d.inode "
    "WHERE d.carried = 0 ORDER BY d.inode";

inline constexpr std::string_view kSqlKeepDirtyRow =
    "UPDATE dirty SET seq = ? WHERE inode = ? AND seq <= ?";

// schema.sql's held_inodes. cache::HoldInode: the row, with a copy of the
// inode's attributes if they are current (copied = attrs_valid), of the
// kind it was, if there was one (a cold read-only open of a file whose
// written hold stands: formal/dcfs_atime.tla's OpenMark keeps fWHold).
inline constexpr auto kSqlHoldInodeText =
    FixedString(
        "INSERT OR REPLACE INTO held_inodes "
        "(inode, copied, written, ") +
    kAttrColumns +
    FixedString(
        ") SELECT id, attrs_valid, COALESCE((SELECT h.written FROM "
        "held_inodes AS h WHERE h.inode = inodes.id), 0), ") +
    kAttrColumns + FixedString(" FROM inodes WHERE id = ?");
inline constexpr std::string_view kSqlHoldInode = kSqlHoldInodeText;

// cache::MarkHeld: an open's hold, for an inode with a row: the row, with
// no copy, unless there is one (whose copy, if any, stays); a written hold
// becomes an open's (formal/dcfs_steps.tla, DestroyWriting).
inline constexpr std::string_view kSqlMarkHeld =
    "INSERT INTO held_inodes (inode, copied) "
    "SELECT id, 0 FROM inodes WHERE id = ? "
    "ON CONFLICT (inode) DO UPDATE SET written = 0";

// cache::MarkWrittenHeld: a written hold, with no copy, for an inode with a
// row (formal/dcfs_atime.tla, FOpenW's WrittenHoldMark).
inline constexpr std::string_view kSqlMarkWrittenHeld =
    "INSERT INTO held_inodes (inode, copied, written) "
    "SELECT id, 0, 1 FROM inodes WHERE id = ? "
    "ON CONFLICT (inode) DO UPDATE SET copied = 0, written = 1";

// cache::EndWrittenHold for a file kept for a dead connection: the row
// stays, the connection's, an open's (formal/dcfs_atime.tla,
// FilledAtForget).
inline constexpr std::string_view kSqlUnmarkWritten =
    "UPDATE held_inodes SET written = 0 WHERE inode = ?";

inline constexpr std::string_view kSqlIsHeld =
    "SELECT 1 FROM held_inodes WHERE inode = ?";

// cache::HeldCopy: the copy as DecodeAttr reads a row (copied in
// attrs_valid's place), the identity columns the inode's own.
inline constexpr std::string_view kSqlHeldCopy =
    "SELECT h.copied, i.fuse_gen, i.backing_ino, "
    "i.backing_gen, h.mode, h.nlink, h.uid, h.gid, h.rdev, h.size, "
    "h.blocks, h.blksize, h.atime_s, h.atime_ns, h.mtime_s, h.mtime_ns, "
    "h.ctime_s, h.ctime_ns, h.btime_s, h.btime_ns FROM held_inodes AS h "
    "JOIN inodes AS i ON i.id = h.inode WHERE h.inode = ?";

inline constexpr std::string_view kSqlEndHold =
    "DELETE FROM held_inodes WHERE inode = ?";

// cache::ListHeld: the holds the last run left, and their kinds, for the
// start's late close.
inline constexpr std::string_view kSqlListHeld =
    "SELECT inode, written FROM held_inodes ORDER BY inode";

// The start's dead-open rows (RecoverDirty with a dead connection alive;
// formal/dcfs_steps.tla, DeadOpenRow): every held inode's row a
// mutation's, every regular file with a mutation's row held, and every
// hold an open's with no copy (this run's written-file set is empty).
inline constexpr std::string_view kSqlDeadOpenMark =
    "INSERT INTO dirty (inode, reason, seq, needs) "
    "SELECT inode, 'mutation', ?, 2 FROM held_inodes WHERE true "
    "ON CONFLICT (inode) DO UPDATE SET reason = 'mutation', needs = "
    "CASE WHEN needs < 2 THEN 2 ELSE needs END";

inline constexpr std::string_view kSqlDeadOpenHold =
    "INSERT INTO held_inodes (inode, copied) "
    "SELECT d.inode, 0 FROM dirty AS d JOIN inodes AS i ON i.id = d.inode "
    "WHERE d.reason = 'mutation' AND (i.mode & ?) = ? "
    "ON CONFLICT (inode) DO NOTHING";

inline constexpr std::string_view kSqlDeadOpenOpensHolds =
    "UPDATE held_inodes SET copied = 0, written = 0 "
    "WHERE copied = 1 OR written = 1";

// The stop's clear keeps these rows (FinishRun; formal/dcfs_steps.tla,
// StopKeepsF): an open's hold with a mutation's row, a writer's or one
// kept for a dead connection; not a written hold's, which keeps the file's
// attributes and capability unknown itself.
inline constexpr std::string_view kSqlHeldMutationRows =
    "SELECT h.inode FROM held_inodes AS h JOIN dirty AS d "
    "ON d.inode = h.inode WHERE d.reason = 'mutation' AND h.written = 0 "
    "ORDER BY h.inode";

// (Not a written file's: a syncfs fails for one file's data and does not say
// whose, so the row stays for the file's own fsync, which still does:
// formal/writeback.tla, SyncfsLeavesWritten.)
inline constexpr std::string_view kSqlClearSyncedDirty =
    "DELETE FROM dirty WHERE seq <= ? AND needs < 2";

inline constexpr std::string_view kSqlMaxDirtySeq =
    "SELECT COALESCE(MAX(seq), 0) FROM dirty";

inline constexpr std::string_view kSqlSweepUnlinkedInodes =
    "DELETE FROM inodes WHERE id != ? AND nlink = 0 "
    "AND (mode & ?) != ? "
    "AND NOT EXISTS (SELECT 1 FROM dentries "
    "WHERE dentries.inode = inodes.id AND state = 'present')";

inline constexpr std::string_view kSqlDoubtUnlinked =
    "UPDATE inodes SET nlink = NULL, attrs_valid = 0 WHERE nlink = 0";

inline constexpr std::string_view kSqlCountDirty = "SELECT COUNT(*) FROM dirty";

inline constexpr std::string_view kSqlCountDirtyToRecover =
    "SELECT COUNT(*) FROM dirty WHERE carried = 0";

// MarkWrittenFailed, and ReviseNeeds after a death: the daemon may have died
// between a written file's failed fsync and the mark of it, whatever row that
// fsync was for, one carried from an earlier stop and one the start has just
// made too (formal/writeback.tla, Recovered).
inline constexpr std::string_view kSqlMarkWrittenFailed =
    "UPDATE dirty SET needs = 3 WHERE needs = 2";
// ReviseNeeds, over another boot: what it shows is what the disk has, so
// nothing is left of a failure, and nothing writes a file but this run.
inline constexpr std::string_view kSqlRebootedNeeds =
    "UPDATE dirty SET needs = 1, untold = 0 WHERE needs > 1";

// MarkSyncFailed.
inline constexpr std::string_view kSqlMarkHeldFailed =
    "INSERT INTO dirty (inode, reason, seq, needs) "
    "SELECT inode, 'mutation', ?, 3 FROM held_inodes WHERE written = 1 "
    "ON CONFLICT (inode) DO UPDATE SET reason = 'mutation', needs = 3";
inline constexpr std::string_view kSqlMarkSyncFailed =
    "INSERT INTO dirty (inode, reason, seq, needs, untold) "
    "VALUES (?, 'mutation', ?, 3, ?) "
    "ON CONFLICT (inode) DO UPDATE SET reason = 'mutation', needs = 3, "
    "untold = excluded.untold";
// MarkDirectoriesFailed.
inline constexpr std::string_view kSqlMarkDirectoriesFailed =
    "UPDATE dirty SET needs = 3 WHERE needs < 3 AND reason = 'mutation' AND "
    "EXISTS (SELECT 1 FROM inodes WHERE id = dirty.inode AND mode & ? = ?)";
// ReviseNeeds, TellWriteError.
inline constexpr std::string_view kSqlUntoldFailures =
    "SELECT inode, untold FROM dirty WHERE untold != 0";
inline constexpr std::string_view kSqlForgetUntold =
    "UPDATE dirty SET untold = 0 WHERE untold != 0";
inline constexpr std::string_view kSqlFailureTold =
    "UPDATE dirty SET untold = 0 WHERE inode = ? AND untold != 0";

// StartClean.
inline constexpr std::string_view kSqlDropDirtyOfAnother =
    "DELETE FROM dirty WHERE inode = ? AND fuse_gen != ?";

// NextDirty: the dirty rows of a stretch of the table, (?1, ?2], which
// kSqlStretchEnd bounds by a number of rows whatever they are: so a long run of
// rows a sync point has nothing to do for holds up no request. One whose inode
// is gone has a mode of 0.
inline constexpr std::string_view kSqlStretchEnd =
    "SELECT inode FROM dirty WHERE inode > ? ORDER BY inode LIMIT 1 OFFSET ?";
inline constexpr auto kSqlStretchText = FixedString(
    "SELECT d.inode, COALESCE(i.mode, 0), d.needs, d.seq, "
    "CASE d.reason WHEN 'mutation' THEN 0 WHEN 'atime' THEN 1 ELSE 2 END "
    "FROM dirty AS d LEFT JOIN inodes AS i ON i.id = d.inode "
    "WHERE d.inode > ?1 AND d.inode <= ?2 AND ");
inline constexpr auto kSqlIsDirectory =
    FixedString("COALESCE(i.mode, 0) & 61440 = 16384 ");
inline constexpr auto kSqlInOrder = FixedString("ORDER BY d.inode");
inline constexpr auto kSqlDirtyChangedDirectoriesText =
    kSqlStretchText + FixedString("d.needs > 0 AND ") + kSqlIsDirectory +
    kSqlInOrder;
inline constexpr std::string_view kSqlDirtyChangedDirectories =
    kSqlDirtyChangedDirectoriesText;
inline constexpr auto kSqlDirtyDirectoriesText =
    kSqlStretchText + kSqlIsDirectory + kSqlInOrder;
inline constexpr std::string_view kSqlDirtyDirectories =
    kSqlDirtyDirectoriesText;
inline constexpr auto kSqlDirtyOthersText =
    kSqlStretchText + FixedString("d.needs < 3 AND NOT ") + kSqlIsDirectory +
    kSqlInOrder;
inline constexpr std::string_view kSqlDirtyOthers = kSqlDirtyOthersText;
inline constexpr auto kSqlDirtyWrittenText =
    kSqlStretchText + FixedString("d.needs = 2 ") + kSqlInOrder;
inline constexpr std::string_view kSqlDirtyWritten = kSqlDirtyWrittenText;
inline constexpr auto kSqlDirtyAllText =
    kSqlStretchText + FixedString("d.needs < 3 ") + kSqlInOrder;
inline constexpr std::string_view kSqlDirtyAll = kSqlDirtyAllText;
// HasNewObject.
inline constexpr std::string_view kSqlHasNewObject =
    "SELECT EXISTS (SELECT 1 FROM dirty WHERE inode > ? AND inode <= ? "
    "AND needs = 0)";
// ListCoveredNew and ClearCoveredNew: the new objects of a stretch, as they
// were made at ?3 of the table's clock, in a directory with no row that old.
inline constexpr auto kSqlCoveredNewText = FixedString(
    "inode > ?1 AND inode <= ?2 AND needs = 0 AND seq <= ?3 "
    "AND EXISTS (SELECT 1 FROM dentries AS n "
    "WHERE n.inode = dirty.inode AND n.state = 'present' AND NOT EXISTS "
    "(SELECT 1 FROM dirty AS h WHERE h.inode = n.parent "
    "AND h.reason = 'mutation' AND (h.seq <= ?3 OR h.needs = 3)))");
inline constexpr auto kSqlListCoveredNewText =
    FixedString("SELECT inode FROM dirty WHERE ") + kSqlCoveredNewText +
    FixedString(" ORDER BY inode");
inline constexpr std::string_view kSqlListCoveredNew = kSqlListCoveredNewText;
inline constexpr auto kSqlClearCoveredNewText =
    FixedString("DELETE FROM dirty WHERE ") + kSqlCoveredNewText;
inline constexpr std::string_view kSqlClearCoveredNew = kSqlClearCoveredNewText;

// HoldersOf: whether the cache knows a directory that holds the object, and the
// oldest row of those (0: none has one), a failed one (-1, kFailedDirectory)
// before any. A row an access time alone made changed no name.
inline constexpr std::string_view kSqlHolders =
    "SELECT EXISTS (SELECT 1 FROM dentries WHERE inode = ?1 AND "
    "state = 'present'), "
    "(SELECT COALESCE(MIN(CASE d.needs WHEN 3 THEN -1 ELSE d.seq END), 0) "
    "FROM dentries AS n JOIN dirty AS d "
    "ON d.inode = n.parent AND d.reason = 'mutation' "
    "WHERE n.inode = ?1 AND n.state = 'present')";
// DirtySince.
inline constexpr std::string_view kSqlDirtySince =
    "SELECT COALESCE(MIN(CASE needs WHEN 3 THEN -1 ELSE seq END), 0) "
    "FROM dirty WHERE inode = ? AND reason = 'mutation'";

// ClearSynced: the object's own row.
inline constexpr std::string_view kSqlClearSynced =
    "DELETE FROM dirty WHERE inode = ? AND needs < 3";

// RecountDirty: the oldest rows of a reason that an fsync may clear.
inline constexpr std::string_view kSqlOldestDirty =
    "SELECT inode, seq FROM dirty WHERE reason = ? AND needs < 3 AND seq > ? "
    "ORDER BY seq LIMIT ?";

// The inodes of the dirty rows of a mutation that the last run left, not
// carried: the one subquery that six statements of RecoverDirty share.
inline constexpr auto kRecoveredMutationInodes = FixedString(
    "(SELECT inode FROM dirty WHERE reason = 'mutation' AND carried = 0)");

// ListNotShownOutside: the directories in one, by their names; and each inode
// with the parents of its names, or none, an inode's together. Not the names of
// what the recovery will make unknown.
inline constexpr auto kSqlDirectoriesInText =
    FixedString(
        "SELECT d.inode, d.name FROM dentries AS d "
        "JOIN directories AS r ON r.inode = d.inode "
        "WHERE d.parent = ? AND d.state = 'present' "
        "AND d.inode NOT IN ") +
    kRecoveredMutationInodes;
inline constexpr std::string_view kSqlDirectoriesIn = kSqlDirectoriesInText;
inline constexpr auto kSqlListNamesOfInodesText =
    FixedString(
        "SELECT i.id, i.mode, i.nlink, d.parent FROM inodes AS i "
        "LEFT JOIN dentries AS d ON d.inode = i.id "
        "AND i.id NOT IN ") +
    kRecoveredMutationInodes + FixedString(" ORDER BY i.id");
inline constexpr std::string_view kSqlListNamesOfInodes =
    kSqlListNamesOfInodesText;
// ListInodes (dcfs/fsck_source.h).
inline constexpr std::string_view kSqlListInodes =
    "SELECT id FROM inodes ORDER BY backing_ino";
// ForgetValues (dcfs/fsck_source.h).
inline constexpr std::string_view kSqlForgetValues =
    "UPDATE inodes SET attrs_valid = 0, mode = NULL, nlink = NULL, "
    "uid = NULL, gid = NULL, rdev = NULL, size = NULL, blocks = NULL, "
    "blksize = NULL, atime_s = NULL, atime_ns = NULL, mtime_s = NULL, "
    "mtime_ns = NULL, ctime_s = NULL, ctime_ns = NULL, btime_s = NULL, "
    "btime_ns = NULL WHERE id = ?";
inline constexpr std::string_view kSqlHasRowBelowRoot =
    "SELECT EXISTS (SELECT 1 FROM inodes WHERE id > 1)";
inline constexpr std::string_view kSqlHasDoubtedRow =
    "SELECT EXISTS (SELECT 1 FROM dirty "
    "WHERE reason = 'mutation' AND carried = 0)";

inline constexpr auto kSqlRecoverResetDirectoriesText =
    FixedString(
        "UPDATE directories SET children_complete = 0, "
        "epoch = epoch + children_complete WHERE inode IN ") +
    kRecoveredMutationInodes;
inline constexpr std::string_view kSqlRecoverResetDirectories =
    kSqlRecoverResetDirectoriesText;

// (Not deleted: a listing's offsets are the rows' numbers.)
inline constexpr auto kSqlRecoverResetDentriesText =
    FixedString(
        "UPDATE dentries SET state = 'unknown', inode = NULL, d_ino = NULL, "
        "d_type = NULL "
        "WHERE parent IN ") +
    kRecoveredMutationInodes;
inline constexpr std::string_view kSqlRecoverResetDentries =
    kSqlRecoverResetDentriesText;

inline constexpr auto kSqlRecoverResetDentriesUnknownText =
    FixedString(
        "UPDATE dentries SET inode = NULL, state = 'unknown' WHERE inode IN ") +
    kRecoveredMutationInodes;
inline constexpr std::string_view kSqlRecoverResetDentriesUnknown =
    kSqlRecoverResetDentriesUnknownText;

// What the statement above is about to forget, and with a dead connection alive
// (the argument) the names of the held files too, whose rows kSqlDeadOpenMark
// makes a mutation's first. In the order the names were made.
inline constexpr auto kSqlNamesToForgetText =
    FixedString("SELECT parent, name FROM dentries WHERE inode IN ") +
    kRecoveredMutationInodes +
    FixedString(
        " OR inode IN (SELECT inode FROM held_inodes WHERE ?) ORDER BY rowid");
inline constexpr std::string_view kSqlNamesToForget = kSqlNamesToForgetText;

inline constexpr auto kSqlRecoverInvalidateInodesText =
    FixedString(
        "UPDATE inodes SET attrs_valid = 0, xattrs_complete = 0 WHERE id IN ") +
    kRecoveredMutationInodes;
inline constexpr std::string_view kSqlRecoverInvalidateInodes =
    kSqlRecoverInvalidateInodesText;

// An access time's and an unseen store's rows: the attributes alone.
inline constexpr std::string_view kSqlRecoverInvalidateInodesAtime =
    "UPDATE inodes SET attrs_valid = 0 WHERE id IN "
    "(SELECT inode FROM dirty WHERE reason != 'mutation' AND carried = 0)";

// All that a mount's id mapping changes (cache::ForgetEveryOwner).
inline constexpr std::string_view kSqlForgetAllAttributes =
    "UPDATE inodes SET attrs_valid = 0";
// A stub's row has its owner too: the name is looked up again.
inline constexpr std::string_view kSqlForgetAllRefused =
    "UPDATE dentries SET state = 'unknown' WHERE state = 'refused'";
inline constexpr std::string_view kSqlForgetAllXattrValues =
    "UPDATE xattrs SET state = 'unknown', value = NULL, recorded = 0 "
    "WHERE state = 'present'";
// cache::ForgetEverySide. The link counts stay, and with them the access times
// that only the cache has (kKeepStamp): a name that is found again reads the
// count again, and DoubtUnlinkedRows takes the counts of 0.
inline constexpr std::string_view kSqlForgetAllSides =
    "UPDATE inodes SET attrs_valid = 0, xattrs_complete = 0";
inline constexpr std::string_view kSqlForgetAllXattrs =
    "UPDATE xattrs SET state = 'unknown', value = NULL, recorded = 0";
inline constexpr std::string_view kSqlForgetAllListings =
    "UPDATE directories SET children_complete = 0, epoch = epoch + 1";
// (Not deleted: a listing's offsets are the rows' numbers, and a stub's nodeid
// goes with its name.)
inline constexpr std::string_view kSqlForgetAllNames =
    "UPDATE dentries SET state = 'unknown', inode = NULL, d_ino = NULL, "
    "d_type = NULL";
// cache::ForgetEveryFilesAttrs, of the regular files.
inline constexpr std::string_view kSqlForgetFilesAttributes =
    "UPDATE inodes SET attrs_valid = 0 WHERE (mode & ?) = ?";

// An unseen store's rows: and the one xattr (?, security.capability) a
// mapping's MADV_REMOVE removes, unknown (formal/dcfs_base.tla,
// CapForgetting). For an inode with a row (the xattrs foreign key).
inline constexpr std::string_view kSqlRecoverForgetStoredXattr =
    "INSERT INTO xattrs (inode, name, state) "
    "SELECT d.inode, ?, 'unknown' FROM dirty AS d "
    "JOIN inodes AS i ON i.id = d.inode "
    "WHERE d.reason = 'store' AND d.carried = 0 "
    "ON CONFLICT (inode, name) DO UPDATE SET state = 'unknown', value = NULL, "
    "recorded = 0";

inline constexpr auto kSqlRecoverResetXattrsText =
    FixedString("DELETE FROM xattrs WHERE inode IN ") +
    kRecoveredMutationInodes;
inline constexpr std::string_view kSqlRecoverResetXattrs =
    kSqlRecoverResetXattrsText;

inline constexpr auto kSqlRecoverResetSymlinksText =
    FixedString("DELETE FROM symlinks WHERE inode IN ") +
    kRecoveredMutationInodes;
inline constexpr std::string_view kSqlRecoverResetSymlinks =
    kSqlRecoverResetSymlinksText;

// Of the unknown names, listed or not, each in its index.
inline constexpr std::string_view kSqlNextWithUnknownNames =
    "SELECT parent FROM dentries "
    "WHERE state = 'unknown' AND d_ino IS NULL AND parent > ?1 "
    "UNION ALL "
    "SELECT parent FROM dentries WHERE d_ino IS NOT NULL AND parent > ?1 "
    "ORDER BY 1 LIMIT 1";

// Without the listed ones (kSqlListedRows).
inline constexpr std::string_view kSqlUnknownRows =
    "SELECT rowid, name FROM dentries WHERE parent = ? AND rowid > ? "
    "AND state = 'unknown' AND d_ino IS NULL ORDER BY rowid LIMIT ?";

// SQL statements prepared by dcfs/migrate.cc.
inline constexpr std::string_view kSqlTableExists =
    "SELECT 1 FROM sqlite_master WHERE type = 'table' AND name = ?";

inline constexpr std::string_view kSqlDatabaseBytes =
    "SELECT page_count * page_size FROM pragma_page_count, pragma_page_size";

// SchemaStep::gives_derived_nodeids, in order: the tables that name an inode,
// which find its new id by the old one, so `inodes` is last. ?1 is
// kDerivedNodeidBase; 1 is the root, and `but` the rows that keep what they
// have.
struct SqlRenumber {
  std::string_view table;
  std::string_view set;
  std::string_view but;
};
inline constexpr std::string_view kSqlNewIdOfInode =
    "inode = (SELECT ?1 + i.backing_ino FROM inodes AS i WHERE i.id = inode)";
inline constexpr std::array<SqlRenumber, 8> kSqlGiveDerivedNodeids = {{
    {.table = "dentries",
     .set = "inode = (SELECT ?1 + i.backing_ino FROM inodes AS i "
            "WHERE i.id = dentries.inode), "
            "parent = CASE parent WHEN 1 THEN 1 ELSE (SELECT ?1 + "
            "i.backing_ino FROM inodes AS i WHERE i.id = dentries.parent) END",
     .but = "FALSE"},
    {.table = "subvolumes",
     .set = "parent = (SELECT ?1 + i.backing_ino FROM inodes AS i "
            "WHERE i.id = subvolumes.parent)",
     .but = "parent = 1"},
    {.table = "directories", .set = kSqlNewIdOfInode, .but = "inode = 1"},
    {.table = "symlinks", .set = kSqlNewIdOfInode, .but = "inode = 1"},
    {.table = "xattrs", .set = kSqlNewIdOfInode, .but = "inode = 1"},
    {.table = "held_inodes", .set = kSqlNewIdOfInode, .but = "inode = 1"},
    {.table = "dirty",
     .set = kSqlNewIdOfInode,
     .but = "inode = 1 OR inode NOT IN (SELECT id FROM inodes)"},
    {.table = "inodes",
     .set = "id = ?1 + backing_ino, "
            "fuse_gen = handle_generation(handle_type, handle)",
     .but = "id = 1"},
}};

inline constexpr std::string_view kSqlRootRow =
    "SELECT backing_ino, backing_gen, handle_type, handle, "
    "btime_s, btime_ns, "
    "iif(attrs_valid = 1 AND ctime_s <> 0, ctime_s, NULL), ctime_ns, "
    "EXISTS (SELECT 1 FROM dirty WHERE inode = 1), c.boot_id, c.mount_id "
    "FROM inodes AS i, cache_state AS c WHERE i.id = 1 AND c.id = 1";

// The rows the start may find on SOURCE as they were left (migrate.cc,
// RowsToTry), with known attributes or without (the argument): oldest first,
// which are nearest the root.
inline constexpr std::string_view kSqlRowsToTry =
    "SELECT backing_ino, handle_type, handle, ctime_s, ctime_ns "
    "FROM inodes AS i WHERE i.id > 1 AND i.attrs_valid = ? "
    "AND i.ctime_s <> 0 "
    "AND NOT EXISTS (SELECT 1 FROM dirty AS d WHERE d.inode = i.id) "
    "ORDER BY i.id LIMIT ?";

// The root's columns that a start refuses out of range (migrate.cc,
// CheckStoredValues).
inline constexpr std::string_view kSqlRootStoredValues =
    "SELECT i.fuse_gen, d.children_complete FROM inodes AS i "
    "LEFT JOIN directories AS d ON d.inode = i.id WHERE i.id = 1";

inline constexpr std::string_view kSqlCreateSchemaState =
    "INSERT INTO cache_state "
    "(id, schema_version, source_identity, clean_shutdown, "
    " boot_id, mount_id, sync_owed) VALUES (1, ?, ?, 1, NULL, NULL, 1)";

inline constexpr std::string_view kSqlCreateSchemaInode =
    "INSERT INTO inodes "
    "(id, backing_ino, backing_gen, handle_type, handle, fuse_gen, "
    " attrs_valid) "
    "VALUES (1, ?, ?, ?, ?, 0, 0)";

inline constexpr std::string_view kSqlCreateSchemaDirectory =
    "INSERT INTO directories (inode, children_complete) "
    "VALUES (1, 0)";

inline constexpr std::string_view kSqlGetSchemaVersion =
    "SELECT schema_version FROM cache_state WHERE id = 1";

inline constexpr std::string_view kSqlSetSchemaVersion =
    "UPDATE cache_state SET schema_version = ? WHERE id = 1";

inline constexpr std::string_view kSqlGetSourceIdentity =
    "SELECT source_identity FROM cache_state WHERE id = 1";

inline constexpr std::string_view kSqlGetCleanShutdown =
    "SELECT clean_shutdown FROM cache_state WHERE id = 1";

inline constexpr std::string_view kSqlSetCleanShutdown =
    "UPDATE cache_state SET clean_shutdown = ? WHERE id = 1";

inline constexpr std::string_view kSqlGetBootId =
    "SELECT boot_id FROM cache_state WHERE id = 1";

inline constexpr std::string_view kSqlSetBootId =
    "UPDATE cache_state SET boot_id = ? WHERE id = 1";

inline constexpr std::string_view kSqlGetHiddenNameKey =
    "SELECT key FROM hidden_name_key WHERE id = 1";

inline constexpr std::string_view kSqlSetHiddenNameKey =
    "INSERT INTO hidden_name_key (id, key) VALUES (1, ?)";

inline constexpr std::string_view kSqlGetBootsOfRuns =
    "SELECT boot_id, missed_boot_id FROM cache_state WHERE id = 1";

inline constexpr std::string_view kSqlSetMissedBootId =
    "UPDATE cache_state SET missed_boot_id = ? WHERE id = 1";

inline constexpr std::string_view kSqlNoteDirectory =
    "INSERT INTO noted_directories (handle_type, handle, boot_id, connection) "
    "VALUES (?, ?, ?, ?) ON CONFLICT DO NOTHING";

inline constexpr std::string_view kSqlForgetNotedDirectory =
    "DELETE FROM noted_directories WHERE handle_type = ? AND handle = ?";

inline constexpr std::string_view kSqlListNotedDirectories =
    "SELECT handle_type, handle, boot_id, connection FROM noted_directories "
    "ORDER BY seq";

inline constexpr std::string_view kSqlTakeName =
    "INSERT INTO taken_name (id, handle_type, handle, name, hidden_name) "
    "VALUES (1, ?, ?, ?, ?)";

inline constexpr std::string_view kSqlGiveNameBack =
    "DELETE FROM taken_name WHERE id = 1";

inline constexpr std::string_view kSqlGetTakenName =
    "SELECT name, hidden_name, handle_type, handle FROM taken_name "
    "WHERE id = 1";

inline constexpr std::string_view kSqlNoteLateObject =
    "INSERT INTO late_objects (handle_type, handle, ino, changed, boot_id) "
    "VALUES (?, ?, ?, ?, ?) "
    "ON CONFLICT DO UPDATE SET changed = max(changed, excluded.changed)";

// What a killed run was changing, noted as NoteLateObjects does.
inline constexpr std::string_view kSqlNoteLastRunsChanges =
    "INSERT INTO late_objects (handle_type, handle, ino, changed, boot_id) "
    "SELECT i.handle_type, i.handle, i.backing_ino, 1, s.boot_id "
    "FROM dirty AS d JOIN inodes AS i ON i.id = d.inode "
    "JOIN cache_state AS s "
    "WHERE d.reason = 'mutation' AND i.attrs_valid = 0 "
    "AND s.clean_shutdown = 0 AND s.boot_id IS NOT NULL "
    "ON CONFLICT DO UPDATE SET changed = 1";

inline constexpr std::string_view kSqlListLateObjects =
    "SELECT handle_type, handle, ino, changed FROM late_objects ORDER BY ino";

inline constexpr std::string_view kSqlForgetLateObjects =
    "DELETE FROM late_objects WHERE boot_id <> ?";

inline constexpr std::string_view kSqlGetMountId =
    "SELECT mount_id FROM cache_state WHERE id = 1";

inline constexpr std::string_view kSqlSetMountId =
    "UPDATE cache_state SET mount_id = ? WHERE id = 1";

inline constexpr std::string_view kSqlGetLastPlaceholderId =
    "SELECT last_placeholder_id FROM cache_state WHERE id = 1";

inline constexpr std::string_view kSqlSetLastPlaceholderId =
    "UPDATE cache_state SET last_placeholder_id = ? WHERE id = 1";

inline constexpr std::string_view kSqlGetSyncOwed =
    "SELECT sync_owed FROM cache_state WHERE id = 1";

inline constexpr std::string_view kSqlSetSyncOwed =
    "UPDATE cache_state SET sync_owed = ? WHERE id = 1";

inline constexpr std::string_view kSqlGetMadeOnBoot =
    "SELECT made_on_boot FROM cache_state WHERE id = 1";

inline constexpr std::string_view kSqlSetMadeOnBoot =
    "UPDATE cache_state SET made_on_boot = ? WHERE id = 1";

inline constexpr std::string_view kSqlGetUnnamedRows =
    "SELECT unnamed_rows FROM cache_state WHERE id = 1";

inline constexpr std::string_view kSqlSetUnnamedRows =
    "UPDATE cache_state SET unnamed_rows = 1 WHERE id = 1";

inline constexpr std::string_view kSqlGetSourceIdMap =
    "SELECT source_id_map FROM cache_state WHERE id = 1";
inline constexpr std::string_view kSqlSetSourceIdMap =
    "UPDATE cache_state SET source_id_map = ? WHERE id = 1";
inline constexpr std::string_view kSqlForgetSourceIdMap =
    "UPDATE cache_state SET source_id_map = NULL WHERE id = 1";

inline constexpr std::string_view kSqlGetClosedMountpoints =
    "SELECT closed_mountpoints FROM cache_state WHERE id = 1";
inline constexpr std::string_view kSqlSetClosedMountpoints =
    "UPDATE cache_state SET closed_mountpoints = ? WHERE id = 1";

inline constexpr std::string_view kSqlListHeldMounts =
    "SELECT connection FROM held_mounts ORDER BY connection";

inline constexpr std::string_view kSqlAddHeldMount =
    "INSERT OR IGNORE INTO held_mounts (connection) VALUES (?)";

inline constexpr std::string_view kSqlRemoveHeldMount =
    "DELETE FROM held_mounts WHERE connection = ?";

// Every table of a database, whatever its schema (migrate.cc's fresh start
// drops them); SQLite's own (sqlite_sequence) cannot be dropped.
inline constexpr std::string_view kSqlListTables =
    "SELECT name FROM sqlite_schema WHERE type = 'table' "
    "AND name NOT LIKE 'sqlite\\_%' ESCAPE '\\'";

inline constexpr std::string_view kSqlMigrateSelectMetaSchemaVersion =
    "SELECT value FROM meta WHERE key = 'schema_version'";

// SQL statements prepared by dcfs/fsck.cc.
// A row of held_mounts or of kTablesOfNotes, which a cold start cannot
// reconstruct from SOURCE.
inline constexpr std::string_view kSqlFsckOnlyRecords =
    "SELECT COUNT(*) FROM (SELECT 1 FROM held_mounts "
    "UNION ALL SELECT 1 FROM hidden_name_key "
    "UNION ALL SELECT 1 FROM noted_directories UNION ALL SELECT 1 FROM "
    "taken_name UNION ALL SELECT 1 FROM late_objects LIMIT 1)";

// The flags, of every column that holds one, that are neither 0 nor 1 (and a
// dirty row's reason that is none of its three), each a line that names its
// table, column, row and value (a NULL is integrity_check's to find: every
// one of the columns is NOT NULL).
inline constexpr std::string_view kSqlFsckDamagedFlags =
    "SELECT format('dirty.carried of row %d is %d', inode, carried) FROM "
    "dirty WHERE carried NOT IN (0, 1) UNION ALL SELECT "
    "format('dirty.reason of row %d is %s', inode, reason) FROM "
    "dirty WHERE reason NOT IN ('mutation', 'atime', 'store') UNION ALL SELECT "
    "format('dirty.needs of row %d is %d', inode, needs) FROM "
    "dirty WHERE needs NOT IN (0, 1, 2, 3) UNION ALL SELECT "
    "format('held_inodes.copied of row %d is %d', inode, copied) FROM "
    "held_inodes WHERE copied NOT IN (0, 1) UNION ALL SELECT "
    "format('held_inodes.written of row %d is %d', inode, written) FROM "
    "held_inodes WHERE written NOT IN (0, 1) UNION ALL SELECT "
    "format('xattrs.recorded of row %d is %d', inode, recorded) FROM "
    "xattrs WHERE recorded NOT IN (0, 1) UNION ALL SELECT "
    "format('inodes.attrs_valid of row %d is %d', id, attrs_valid) FROM "
    "inodes WHERE attrs_valid NOT IN (0, 1) UNION ALL SELECT "
    "format('inodes.xattrs_complete of row %d is %d', id, xattrs_complete) "
    "FROM inodes WHERE xattrs_complete NOT IN (0, 1) UNION ALL SELECT "
    "format('directories.children_complete of row %d is %d', inode, "
    "children_complete) FROM directories WHERE children_complete NOT IN (0, "
    "1) UNION ALL SELECT format('cache_state.clean_shutdown of row %d is "
    "%d', id, clean_shutdown) FROM cache_state WHERE clean_shutdown NOT IN "
    "(0, 1) UNION ALL SELECT format('cache_state.sync_owed of row %d is "
    "%d', id, sync_owed) FROM cache_state WHERE sync_owed NOT IN (0, 1)";

// IsCarried.
inline constexpr std::string_view kSqlIsCarried =
    "SELECT 1 FROM dirty WHERE inode = ? AND carried = 1";

// SQL statements prepared by dcfs/fsck_source.cc, and kSqlCountInodes by
// dcfs/migrate.cc too.
inline constexpr std::string_view kSqlCountInodes =
    "SELECT COUNT(*) FROM inodes";

// All SQL statements prepared by dcfs against the real schema.
inline constexpr std::array kAllSqlStatements = {
    kSqlRequireInode,
    kSqlMarkIncomplete,
    kSqlLookup,
    kSqlGetAttr,
    kSqlGetAttrAndHandle,
    kSqlGetSubvolume,
    kSqlGetSubvolumeRowsDropped,
    kSqlFindSubvolume,
    kSqlGetGeneration,
    kSqlListDir,
    kSqlListedRows,
    kSqlChildrenComplete,
    kSqlGetListingState,
    kSqlGetObjectListingState,
    kSqlReadLink,
    kSqlXattrsComplete,
    kSqlAnyXattrUnknown,
    kSqlXattrsRecordedWhole,
    kSqlDropImpliedAbsentXattr,
    kSqlListPresentXattrs,
    kSqlGetXattr,
    kSqlGetHandle,
    kSqlPresentDentryByInode,
    kSqlParentOf,
    kSqlFindMatchingInodes,
    kSqlUpdateMatchingRow,
    kSqlUpdateMatchingHandle,
    kSqlUpdateOverlappedHandle,
    kSqlUpdateRootIdentity,
    kSqlInsertNewRow,
    kSqlReinstateInode,
    kSqlFindStaleRootInodes,
    kSqlUpdateRoot,
    kSqlPutDentry,
    kSqlEnsureDentry,
    kSqlIsNameLeftUnknown,
    kSqlMoveDentryToTheEnd,
    kSqlPutSubvolume,
    kSqlMarkDirComplete,
    kSqlDirEpoch,
    kSqlEnsureDirectory,
    kSqlSelectDentryNamesInParent,
    kSqlDirectoriesIn,
    kSqlListNamesOfInodes,
    kSqlListInodes,
    kSqlHasRowBelowRoot,
    kSqlHasDoubtedRow,
    kSqlKnownOutside,
    kSqlModeIfNotKnownOutside,
    kSqlForgetSide,
    kSqlCountNamesOf,
    kSqlDeleteDentriesOfParent,
    kSqlDeleteDentry,
    kSqlNegativeDentriesToUnknown,
    kSqlPositiveDentriesToUnknown,
    kSqlInvalidateAttr,
    kSqlInvalidateLinked,
    kSqlCountLinkOff,
    kSqlUpdateAttr,
    kSqlDropAtimeStamp,
    kSqlRestoreAtimeStamp,
    kSqlSelectTimesForTouchAtime,
    kSqlUpdateAtime,
    kSqlUpsertSymlink,
    kSqlPutXattr,
    kSqlSetXattrsComplete,
    kSqlDeleteAllXattrs,
    kSqlDeleteInode,
    kSqlMarkAtimeDirty,
    kSqlMarkUnseenStore,
    kSqlInsertDirty,
    kSqlRaiseDirtyNeeds,
    kSqlRebootedNeeds,
    kSqlMarkWrittenFailed,
    kSqlMarkHeldFailed,
    kSqlMarkSyncFailed,
    kSqlMarkDirectoriesFailed,
    kSqlUntoldFailures,
    kSqlForgetUntold,
    kSqlFailureTold,
    kSqlDropDirtyOfAnother,
    kSqlStretchEnd,
    kSqlDirtyChangedDirectories,
    kSqlDirtyDirectories,
    kSqlDirtyOthers,
    kSqlDirtyWritten,
    kSqlDirtyAll,
    kSqlHasNewObject,
    kSqlListCoveredNew,
    kSqlClearCoveredNew,
    kSqlHolders,
    kSqlDirtySince,
    kSqlClearSynced,
    kSqlOldestDirty,
    kSqlCarryDirty,
    kSqlUncarryDirty,
    kSqlIsInodeDirty,
    kSqlIsInodeMutationDirty,
    kSqlSelectRowsToRecover,
    kSqlKeepDirtyRow,
    kSqlHoldInode,
    kSqlMarkHeld,
    kSqlMarkWrittenHeld,
    kSqlUnmarkWritten,
    kSqlIsHeld,
    kSqlHeldCopy,
    kSqlEndHold,
    kSqlListHeld,
    kSqlDeadOpenMark,
    kSqlDeadOpenHold,
    kSqlDeadOpenOpensHolds,
    kSqlHeldMutationRows,
    kSqlClearSyncedDirty,
    kSqlMaxDirtySeq,
    kSqlSweepUnlinkedInodes,
    kSqlDoubtUnlinked,
    kSqlCountDirty,
    kSqlCountDirtyToRecover,
    kSqlRecoverResetDirectories,
    kSqlRecoverResetDentries,
    kSqlRecoverResetDentriesUnknown,
    kSqlNamesToForget,
    kSqlRecoverInvalidateInodes,
    kSqlRecoverInvalidateInodesAtime,
    kSqlRecoverForgetStoredXattr,
    kSqlRecoverResetXattrs,
    kSqlForgetAllAttributes,
    kSqlForgetAllRefused,
    kSqlForgetAllXattrValues,
    kSqlForgetAllSides,
    kSqlForgetAllXattrs,
    kSqlForgetAllListings,
    kSqlForgetAllNames,
    kSqlForgetFilesAttributes,
    kSqlRecoverResetSymlinks,
    kSqlNextWithUnknownNames,
    kSqlUnknownRows,
    kSqlTableExists,
    kSqlRootRow,
    kSqlRowsToTry,
    kSqlRootStoredValues,
    kSqlCreateSchemaState,
    kSqlCreateSchemaInode,
    kSqlCreateSchemaDirectory,
    kSqlListTables,
    kSqlGetSchemaVersion,
    kSqlSetSchemaVersion,
    kSqlGetSourceIdentity,
    kSqlGetCleanShutdown,
    kSqlSetCleanShutdown,
    kSqlGetBootId,
    kSqlSetBootId,
    kSqlGetHiddenNameKey,
    kSqlSetHiddenNameKey,
    kSqlGetBootsOfRuns,
    kSqlSetMissedBootId,
    kSqlNoteDirectory,
    kSqlForgetNotedDirectory,
    kSqlListNotedDirectories,
    kSqlTakeName,
    kSqlGiveNameBack,
    kSqlGetTakenName,
    kSqlNoteLateObject,
    kSqlListLateObjects,
    kSqlForgetLateObjects,
    kSqlGetMountId,
    kSqlSetMountId,
    kSqlGetLastPlaceholderId,
    kSqlSetLastPlaceholderId,
    kSqlGetSyncOwed,
    kSqlSetSyncOwed,
    kSqlGetMadeOnBoot,
    kSqlSetMadeOnBoot,
    kSqlGetUnnamedRows,
    kSqlSetUnnamedRows,
    kSqlGetSourceIdMap,
    kSqlSetSourceIdMap,
    kSqlForgetSourceIdMap,
    kSqlGetClosedMountpoints,
    kSqlSetClosedMountpoints,
    kSqlListHeldMounts,
    kSqlAddHeldMount,
    kSqlRemoveHeldMount,
    kSqlFsckDamagedFlags,
    kSqlFsckOnlyRecords,
    kSqlIsCarried,
    kSqlCountInodes,
    kSqlForgetValues,
};

inline std::span<const std::string_view> AllSqlStatements() {
  return kAllSqlStatements;
}

}  // namespace dcfs

#endif  // DCFS_SQL_STATEMENTS_H_
