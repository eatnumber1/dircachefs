\* SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
----------------------------- MODULE nfs_removal -----------------------------
(***************************************************************************)
(* Removing and replacing a file on an NFS backing (row F1628; question 4  *)
(* of docs/plan/notes/nfs-backing-recheck-2026-12-23.md). README.md ("The  *)
(* NFS removal model") explains it; this comment says what is in it.       *)
(*                                                                         *)
(* An NFS server forgets a file with its last name, whoever has it open.   *)
(* So the kernel's client changes a directory behind its caller: a rename  *)
(* over a name whose dentry something holds (a descriptor, O_PATH too, or  *)
(* a mapping) first gives that file a .nfs name in the same directory, in  *)
(* a request of its own (Linux v6.18 fs/nfs/dir.c:nfs_rename); an unlink   *)
(* of such a name does that alone (nfs_unlink); and when the last holder   *)
(* of the dentry goes, the client sends a REMOVE of the .nfs name that     *)
(* nobody waits for (nfs_dentry_iput, fs/nfs/unlink.c:                     *)
(* nfs_complete_unlink). A holder on ANOTHER dentry of the file, one that  *)
(* an open by handle made with no name, does not count.                    *)
(*                                                                         *)
(* dcfs keeps a removed file itself, under a hidden name that it makes and *)
(* removes. It shows no hidden name, and a file's link count is without    *)
(* them. The client still makes a .nfs name in a few cases. That is what a *)
(* program on the NFS mount itself would see too, so dcfs shows it (russ,  *)
(* 2026-12-25: where NFS and a native file system differ, "DCFS is allowed *)
(* to pick either behavior"), and records nothing that the client's own    *)
(* removal of it will make wrong.                                          *)
(*                                                                         *)
(* One directory D that dcfs serves, with a file 1 at "b", perhaps a       *)
(* second name of it "c", in D or in a directory of its own (SecondApart), *)
(* and perhaps a file 2 at "a" that is renamed over "b" or removed. An     *)
(* entry e is one name of a file at the server and the client's dentry of  *)
(* it: name[e] says where it is now.                                       *)
(*                                                                         *)
(* The rules:                                                              *)
(*  1. dcfs opens a backing file by one of its names, the hidden ones too, *)
(*     so that it is on the dentry of that name: the client then keeps it  *)
(*     for a program that outlives dcfs. A file whose last name is removed *)
(*     it holds so until the kernel's FORGET, and opens it from that.      *)
(*  2. Before a removal or a replacement it closes each descriptor of the  *)
(*     file that serves no open, and at the last RELEASE one that is on a  *)
(*     name of the client's.                                               *)
(*  3. An unlink is a rename to a hidden name; or the plain unlink, if the *)
(*     file has another name and dcfs has not opened it on this one since  *)
(*     the kernel's last FORGET (`used`), so that nothing holds this       *)
(*     dentry. (A program may have it by an O_PATH descriptor on dcfs's    *)
(*     mount, of which dcfs is not told. That is safe: the other name keeps*)
(*     the file, and when that one goes, it is renamed to a hidden one.) If*)
(*     the rename fails, it is the plain unlink. A server may do a call and*)
(*     say that it failed (it started again, and the call was sent twice). *)
(*     So the hidden name is in `mine` before dcfs asks for it, and after  *)
(*     an error dcfs asks the server which of the two names is there. If   *)
(*     that fails too, or neither is there, the hidden name stays in       *)
(*     `mine`, the request fails, and dcfs asks again before it serves     *)
(*     another that needs the directory or the file.                       *)
(*  4. A rename over a file comes after a link of that file to a hidden    *)
(*     name, if it has no other. If that fails, looked at as in rule 3,    *)
(*     it is the plain rename. But if dcfs has the file open by the name   *)
(*     that is replaced, or has opened it by that since the last FORGET    *)
(*     and it has another name, the name is renamed to a hidden one        *)
(*     first, or else the client could rename it to one of its own. The    *)
(*     name is missing for a moment then, as on NFS. The notes say so      *)
(*     before, and synced, that it is to come back (`intent`), and is      *)
(*     synced again once it says so no more, before the reply. After an    *)
(*     error of the rename over it dcfs asks the server for the name. If   *)
(*     it is there, the replacement has happened, though the server said   *)
(*     no; a rename back would remove the new file. If it is not, dcfs     *)
(*     renames the hidden name back. A start that finds the note does the  *)
(*     same. If the server gives no answer or refuses, the note and the    *)
(*     hidden name stay, and dcfs begins again with the question at the    *)
(*     next start and before each change of D, one of its times too, which *)
(*     fails if that does. (Until then the kernel is given no entry that   *)
(*     says that the name is not there.) No other name is removed until    *)
(*     then either, in any directory: it may be the file's.                *)
(*  5. dcfs removes a hidden name once no program can have the file on     *)
(*     its dentry: when the kernel has forgotten the file, or, if the      *)
(*     file has a name that is shown, when dcfs has not opened it on       *)
(*     this one since the last FORGET. A file with a name that is shown    *)
(*     holds no space by the hidden one, whose removal would only move     *)
(*     D's times: that waits for D's next change, or for the other name    *)
(*     to go. Before it makes a hidden name, dcfs writes the directory     *)
(*     into the notes (`noted`, rule 13), with the number of its           *)
(*     FUSE connection. It syncs that (`synced`) if the file has another   *)
(*     link, whose count a power loss would leave wrong. If the note       *)
(*     cannot be written and the file has another link, the removal is     *)
(*     the plain call. A start lists the directories in there before it    *)
(*     serves; one that answers ESTALE is gone, with its note: an rmdir    *)
(*     removes D before the note ("X"). If it cannot list one, the start   *)
(*     fails: a program could be told a count with a hidden link in it. A  *)
(*     hidden name of this boot                                            *)
(*     (`prior`) goes once the connection of the run that made it is       *)
(*     gone, for which dcfs looks before each request while it has such    *)
(*     a name: a program of its mount may have the file. (The mount may    *)
(*     stay without one: `connected`.) A clean stop leaves the names of    *)
(*     files that programs still have in the same way. A name that a       *)
(*     power loss left (`aged`) waits for D's next change (`waits`), so    *)
(*     that no time moves by itself. So does one that the server would     *)
(*     not remove.                                                         *)
(*  6. A request is served after every FORGET that was queued before it:   *)
(*     dcfs reads /dev/fuse until EAGAIN before it serves what it has      *)
(*     read. (One reader of one queue; FUSE over io_uring has two:         *)
(*     F3161.) After a call that failed though it was done the kernel      *)
(*     keeps its entry, and queues no FORGET (fs/fuse/dir.c:               *)
(*     fuse_unlink): dcfs answers that it was done, or EINTR if it cannot  *)
(*     tell, on which the kernel asks for the name again.                  *)
(*  7. The removal of a hidden name makes what is recorded of D and of the *)
(*     file unknown, in the kernel too, before the server is asked and     *)
(*     whatever it answers. After an error dcfs looks, as in rule 3. No    *)
(*     program changed D then, so dcfs puts D's modification time back     *)
(*     (`mtime`): before it tells anybody of D's times, or stops; not if   *)
(*     a change that a program asked for has been made since, whose time   *)
(*     is the right one. One that failed does not count, and what dcfs did *)
(*     for it (a hidden name made, a name brought back) is put back in the *)
(*     same way. If the server refuses that, dcfs says so in its log and   *)
(*     tells of the time that is there. (The change time moves, as on NFS  *)
(*     at a program's last close.)                                         *)
(*  8. dcfs knows its hidden names in memory alone (`mine`). What a crash  *)
(*     could make wrong stays marked dirty while it has one, and while D   *)
(*     may have a name of the client's (`suspect`). A start lists the      *)
(*     directories that are dirty as well (`unsearched`) before it serves. *)
(*  9. The row's link count (db.count): a removal that happened takes one  *)
(*     off, also if the call failed but the name has gone. A read records  *)
(*     the lower of the row's and the server's less the hidden names, and  *)
(*     nothing if the server counts more than the row. A start doubts the  *)
(*     count of a dirty row. It is known again when the server says 1 of a *)
(*     file that has a name in the cache, or when no directory is suspect; *)
(*     then dcfs asks the server and not the client's cache. What a stat   *)
(*     is told is the lower of the two as well.                            *)
(* 10. After every removal of a name, a plain one's, a replacement's and   *)
(*     a hidden name's, dcfs asks whether the client kept the file by a    *)
(*     name of its own: the client counts those (NFSIOS_SILLYRENAME in     *)
(*     /proc/self/mountstats), and it has the count at once, without a     *)
(*     request. It asks also where nothing has the file for all that it    *)
(*     knows, as a READ or a WRITE that the client has under way holds     *)
(*     the dentry after the last close (`reading`). The directory is       *)
(*     then suspect until a listing finds none. A name of the client's     *)
(*     form that the start finds, or the first listing in a cache that     *)
(*     doubts (rule 13), makes it suspect too, but only if there was a     *)
(*     run before on this boot (`earlier`), however that ended: the client *)
(*     that would remove the name is gone with its boot, and the name is a *)
(*     file like any other ("nfs"). Nothing is recorded of a suspect       *)
(*     directory.                                                          *)
(* 11. The file's row goes once its count is 0 and dcfs has it open for    *)
(*     nobody.                                                             *)
(* 12. A hidden name says that it is dcfs's: it has the file's inode       *)
(*     number, a random one, and a checksum of both and of the handles of  *)
(*     the file and of its directory, that only who has this cache's key   *)
(*     can make. So a copy that a restore made under the name does not fit,*)
(*     also if the server gave it the number of the file that went, and    *)
(*     neither does a copy of D by hard links. (Nor does a leftover on an  *)
(*     export with subtree_check, if dcfs read its handle in another       *)
(*     directory than a later run will: it stays, as a file like any       *)
(*     other.) One that fits and is not of this run is left over from a    *)
(*     crash or a power loss. A listing that finds it takes it in as one of*)
(*     this run's, marks D, and doubts what is recorded of the file. dcfs  *)
(*     asks the server for D before it lists it, as the client may have    *)
(*     names from before another mount changed them.                       *)
(* 13. The key is in the cache database, and never rewritten. So are       *)
(*     the notes: the directories of rule 5, those of earlier boots too    *)
(*     (`before`), until a listing has found no hidden name there, and     *)
(*     the name of rule 4 (`intent`). A start that makes an empty cache    *)
(*     by itself leaves them. If the cache is deleted they go with it:     *)
(*     what was left over is a file like any other from then on            *)
(*     ("left"). An empty cache doubts till the next boot                  *)
(*     (`db.doubts`): a program of a dead mount may keep a file by a       *)
(*     name of the client's. It records D's times only once D was          *)
(*     listed (`db.listed`), and nothing of a file with other links        *)
(*     than the one name it knows. An old cache has the boot of its        *)
(*     last run in itself (`begun`).                                       *)
(* 14. An rmdir that finds hidden names, and nothing else in D, removes    *)
(*     those that rule 5 lets go, the ones that wait too. If the client    *)
(*     has made none of its own of them, it renames the others to D's      *)
(*     parent, which is noted before, and whose times it makes unknown,    *)
(*     in the kernel too. It does that only once the server has said       *)
(*     that D is not empty and a listing has shown that nothing but        *)
(*     hidden names is in it, so that an rmdir that fails for another      *)
(*     file moves nothing. The caller may remove D, as the server has      *)
(*     said nothing worse, so the move is dcfs's own, with its own         *)
(*     rights. If the server refuses one, for any reason (D is the root    *)
(*     of a btrfs subvolume, D's parent hands down a project that is not   *)
(*     the file's, a full disk), or if D has a name of the client's, the   *)
(*     rmdir fails as on NFS; what has moved is noted, and stays there.    *)
(*     A rename of a directory over D is an rmdir of D here ("over"),      *)
(*     but the client does not wait for its own REMOVEs then (nfs_rename   *)
(*     takes no rmdir_sem).                                                *)
(*                                                                         *)
(* A handle that answers ESTALE proves nothing. On an export with          *)
(* subtree_check it names the directory it was read in, and a server that  *)
(* has dropped the file's dentry finds the file in no other                *)
(* (fs/exportfs/expfs.c:exportfs_decode_fh_raw); on any export the server  *)
(* says ESTALE too when it cannot read the inode                           *)
(* (fs/nfsd/nfsfh.c:nfsd_set_fh_dentry): SaysStale. (Rule 5                *)
(* takes it for the end of a directory that it noted. If that is there after*)
(* all, a hidden name in it holds its space, and counts one link too many, *)
(* until the directory is listed.)                                         *)
(*                                                                         *)
(* Steps nobody waits for, each free to come at any moment or never: the   *)
(* client's REMOVE (LateRemove), a holder's end, the kernel's FORGET (but  *)
(* see Due), a RELEASE's serving (but see ReleaseInOrder), a crash, a      *)
(* power loss, the cache database's write-back (Flush). No step waits for  *)
(* a clock.                                                                *)
(*                                                                         *)
(* What dcfs rests on, and cannot check: one dcfs at a time has the        *)
(* directory, with this key; it alone writes the cache database; a kill of *)
(* dcfs leaves the page cache, so a note needs a sync for a power loss     *)
(* only; no other client changes the export.                               *)
(*                                                                         *)
(* Left out: that a start after a clean stop on the same boot takes the    *)
(* dirty rows as they are (dcfs_steps.tla, StartTrusts;                    *)
(* LeftHiddenNamesTest has it with such a name): here each start makes     *)
(* them unknown; a request of a client that has lost its power, or of a    *)
(* dcfs that was killed, carried out after the next start has looked; a    *)
(* LINK (gone_rows.tla has the count with one); an export that is changed  *)
(* by others; the times of D's parent while D is there; and what dcfs.tla  *)
(* has: requests that overlap, the fast path of phase 1, fills and their   *)
(* guards. dcfs serves one request at a time here, as it does.             *)
(***************************************************************************)
EXTENDS Naturals, FiniteSets, TLC

CONSTANTS
    Users,         \* programs that may use file 1
    HasSource,     \* file 2 is at "a"; it may be renamed over "b" or removed
    HasSecond,     \* file 1 has a second name, "c"
    SecondApart,   \* "c" is in another directory than D
    HasLinks,      \* the server's file system has hard links
    Refusals,      \* what the server may refuse a hidden name for, a
                   \* subset of these, each a limitation of its own: "disk"
                   \* and "quota" (an unlink's, with no space), "project"
                   \* (an unlink's or a replacement's, by a directory of
                   \* another project), "replace" (a replacement's, with no
                   \* space or quota). "note": dcfs cannot write the note of
                   \* rule 5. With any, a call may also fail for other
                   \* reasons (rule 3)
    SetsTimes,     \* programs set D's times
    MaxDowns,      \* bound on crashes and power losses
    CacheDeleted,  \* a stop may be followed by a start with an empty cache
    KeyLost,       \* and without the key and the notes
    Copies,        \* a name left behind may be replaced by a copy of the
                   \* file, through another mount, while dcfs is down
    PathUsers,     \* programs may hold file 1 by an O_PATH descriptor on
                   \* dcfs's mount, of which dcfs is not told (an open FIFO
                   \* is the same: the kernel opens it and sends no OPEN)
    Passthrough,   \* a program's open has a backing file of its own in the
                   \* kernel; FALSE: dcfs's descriptor is all it has
    ReleaseInOrder, \* a RELEASE is served before a request that began after
                   \* it. FALSE: it may be passed, as when more than
                   \* max_background requests are queued behind it
                   \* (fs/fuse/dev.c:flush_bg_queue)
    InFlight,      \* a READ or a WRITE that the client sent for a program or
                   \* for dcfs may still be under way once its file is closed;
                   \* it holds the dentry (fs/nfs/pagelist.c:nfs_page_create)
    MountStays,    \* a dead mount of dcfs may stay with no program on it
    SubtreeCheck,  \* the export has subtree_check: file 1's handle may be
                   \* from another directory
    Preserves,     \* the server keeps an open file whose name is removed,
                   \* and says so in each OPEN: the client then removes the
                   \* name of a held file (NFS_INO_PRESERVE_UNLINKED;
                   \* knfsd never says so)
    Bugs           \* the rules left out: a subset of the names below

\* Rule 1: dcfs opens the backing file by handle.
BugOpenByHandle == "open_by_handle" \in Bugs
\* Rule 1: dcfs does not hold the file.
BugNotHeld == "not_held" \in Bugs
\* Rule 2: dcfs keeps those descriptors.
BugKeepsOwn == "keeps_own" \in Bugs
\* Rule 3: an unlink is an unlink.
BugUnlinks == "unlinks" \in Bugs
\* Rule 3: a call that is said to have failed was not done, and dcfs does not
\* know the hidden name.
BugErrorTrusted == "error_trusted" \in Bugs
\* Rule 3: the same for the link of rule 4.
BugLinkErrorTrusted == "link_error_trusted" \in Bugs
\* Rule 3: dcfs forgets the hidden name if it cannot find out what is there.
BugLookTrusted == "look_trusted" \in Bugs
\* Rule 4: no link comes before the rename.
BugNoLink == "no_link" \in Bugs
\* Rule 5: the hidden name of a last one goes at the last RELEASE.
BugRemovedEarly == "removed_early" \in Bugs
\* Rule 5: the count is taken for a proof of another name.
BugReapsByCount == "reaps_by_count" \in Bugs
\* Rule 5: D's next change removes the names that wait, held or not.
BugWaitsUnchecked == "waits_unchecked" \in Bugs
\* Rule 5: no name waits for the file to be the last one.
BugNoWait == "no_wait" \in Bugs
\* Rule 5: an earlier run's names go though a program of its mount lives.
BugDeadIgnored == "dead_ignored" \in Bugs
\* Rule 5: a stop removes them though a program of its mount lives on.
BugStopRemoves == "stop_removes" \in Bugs
\* Rule 5: no note is synced.
BugNotSynced == "not_synced" \in Bugs
\* Rule 5: a start does not look at the notes of earlier boots.
BugOldNotes == "old_notes" \in Bugs
\* Rule 4: a file that dcfs has open is replaced like any other.
BugNotHidden == "not_hidden" \in Bugs
\* Rule 4: the notes do not say what is being replaced.
BugNoIntent == "no_intent" \in Bugs
\* Rule 4: that the notes say so no more is not synced.
BugIntentNotSynced == "intent_not_synced" \in Bugs
\* Rule 4: dcfs gives up a name that did not come back.
BugRestoreDropped == "restore_dropped" \in Bugs
\* Rule 4: dcfs does not ask for the name before it renames one back.
BugRestoreUnasked == "restore_unasked" \in Bugs
\* Rule 14: an rmdir moves no hidden name.
BugNotMoved == "not_moved" \in Bugs
\* Rule 14: what is recorded of the file stays when its name moves.
BugMoveKept == "move_kept" \in Bugs
\* Rule 14: the kernel is not told.
BugMoveNotTold == "move_not_told" \in Bugs
\* Rule 14: the parent is not noted.
BugMoveNotNoted == "move_not_noted" \in Bugs
\* Rule 6: a request passes a FORGET.
BugForgetPassed == "forget_passed" \in Bugs
\* Rule 7: what is recorded of D stays when a hidden name goes.
BugTimesKept == "times_kept" \in Bugs
\* Rule 7: the modification time is not put back.
BugTimeNotPutBack == "time_not_put_back" \in Bugs
\* Rule 7: dcfs forgets the time as the next change begins, also if it fails.
BugTimeForgotten == "time_forgotten" \in Bugs
\* Rule 7: the kernel is not told.
BugKernelNotTold == "kernel_not_told" \in Bugs
\* Rule 7: the records stay if the removal is said to have failed.
BugRefusalKept == "refusal_kept" \in Bugs
\* Rule 8: a sync point clears the mark while there is a hidden name.
BugMarkCleared == "mark_cleared" \in Bugs
\* Rule 8: or while D is suspect.
BugSuspectCleared == "suspect_cleared" \in Bugs
\* Rule 10: after a stop the next start expects no name of the client's.
BugStopTrusted == "stop_trusted" \in Bugs
\* Rule 8: a start serves before it has listed what is dirty.
BugNotSearched == "not_searched" \in Bugs
\* Rule 9: a start keeps the count of a dirty row.
BugCountKept == "count_kept" \in Bugs
\* Rule 9: a read records the server's count.
BugServerCount == "server_count" \in Bugs
\* Rule 9: a removal takes nothing off the row's count.
BugNotCounted == "not_counted" \in Bugs
\* Rule 9: a call that failed has removed nothing.
BugFailureNotCounted == "failure_not_counted" \in Bugs
\* Rule 9: a call that failed has removed the name.
BugFailureCounted == "failure_counted" \in Bugs
\* Rule 9: a doubted count is read from the client's cache.
BugCountCached == "count_cached" \in Bugs
\* Rule 10: dcfs does not ask.
BugNotAsked == "not_asked" \in Bugs
\* Rule 10: it asks only if it knows of something that may hold the name.
BugAskedIfUsed == "asked_if_used" \in Bugs
\* Rule 10: a listing records the names of the client's form that it finds.
BugRecordsClients == "records_clients" \in Bugs
\* Rule 13: a new cache records a file with several links at once.
BugNotLive == "not_live" \in Bugs
\* Rule 10: a new cache records D's times at once.
BugTimesUnlisted == "times_unlisted" \in Bugs
\* Rule 5: the directory of a hidden name is not written down.
BugNotNoted == "not_noted" \in Bugs
\* Rule 5: only a start that makes the cache lists the directories noted.
BugNotedOnce == "noted_once" \in Bugs
\* Rule 5: a note goes with the first listing, though a directory is unlisted.
BugNoteDropped == "note_dropped" \in Bugs
\* Rule 11: the row stays at the last RELEASE.
BugRowsLeft == "rows_left" \in Bugs
\* Rule 11: the row goes if the handle answers ESTALE.
BugStaleRetires == "stale_retires" \in Bugs
\* Rule 12: a listing records dcfs's hidden names.
BugRecordsHidden == "records_hidden" \in Bugs
\* Rule 12: a file whose name does not fit is taken for a leftover.
BugRemovesUnfit == "removes_unfit" \in Bugs
\* Rule 12: a leftover is taken in as an old listing has it.
BugOldListing == "old_listing" \in Bugs
\* Rule 12: the checksum is of the number and not of the handle.
BugByNumber == "by_number" \in Bugs
\* Rule 12: what is recorded of a leftover's file stays.
BugLeftoverCounted == "leftover_counted" \in Bugs
\* Rule 12: a listing that finds a leftover marks nothing.
BugLeftoverUnmarked == "leftover_unmarked" \in Bugs
\* Rule 12: a leftover goes as soon as it is found.
BugLeftoverAtOnce == "leftover_at_once" \in Bugs
\* Rule 14: an rmdir leaves a leftover where it is.
BugLeftoverStays == "leftover_stays" \in Bugs
\* Rule 5: a name that a killed run left waits as one that a power loss left.
BugLeftoverKept == "leftover_kept" \in Bugs
\* Rule 13: a new cache does not ask whether there was a run on this boot.
BugNotDoubted == "not_doubted" \in Bugs

ASSUME /\ MaxDowns \in Nat
       /\ Refusals \subseteq {"disk", "quota", "project", "replace", "note",
                             "move"}
       /\ {HasSource, HasSecond, SecondApart, HasLinks, SetsTimes,
           CacheDeleted, KeyLost, Copies, PathUsers, Passthrough,
           ReleaseInOrder, InFlight, MountStays, SubtreeCheck,
           Preserves} \subseteq BOOLEAN
       /\ Bugs \subseteq
            {"asked_if_used", "by_number", "count_cached", "count_kept",
             "dead_ignored", "error_trusted", "failure_counted",
             "failure_not_counted", "forget_passed", "intent_not_synced",
             "keeps_own", "kernel_not_told", "leftover_at_once",
             "leftover_counted", "leftover_kept", "leftover_stays",
             "leftover_unmarked", "link_error_trusted", "look_trusted",
             "mark_cleared", "move_kept", "move_not_noted", "move_not_told",
             "no_intent", "no_link", "no_wait", "not_asked", "not_counted",
             "not_doubted", "not_held", "not_hidden", "not_live", "not_moved",
             "not_noted", "not_searched", "not_synced", "note_dropped",
             "noted_once", "old_listing", "old_notes", "open_by_handle",
             "reaps_by_count", "records_clients", "records_hidden",
             "refusal_kept", "removed_early", "removes_unfit",
             "restore_dropped", "restore_unasked", "rows_left", "server_count",
             "stale_retires", "stop_removes", "stop_trusted", "suspect_cleared",
             "time_forgotten", "time_not_put_back", "times_kept",
             "times_unlisted", "unlinks", "waits_unchecked"}

(* The entries: a name at the server, and the client's dentry of it.       *)
Target == 1    \* file 1 at "b"
Source == 2    \* file 2 at "a"
Second == 3    \* file 1 at "c"
Extra == 4     \* file 1 at the hidden name of rule 4
Entries == {Target, Source, Second, Extra}
Entries1 == {Target, Second, Extra}      \* the entries of file 1
File(e) == IF e = Source THEN 2 ELSE 1

(* Where a holder of file 1 is: on an entry's dentry, on a dentry with no  *)
(* name (an open by handle with a cold dentry cache, fs/nfs/export.c:      *)
(* nfs_fh_to_dentry), or nowhere.                                          *)
Nameless == 5
Nowhere == 0
Places == Entries1 \cup {Nameless, Nowhere}

(* "hidden" is one of dcfs's hidden names, in the directory of the name    *)
(* removed; "client": the client's own; "nfs": one of the client's from    *)
(* before a boot, and "left": one of dcfs's without the key, which nobody  *)
(* will remove and which are files like any other; "copy": another such    *)
(* file, which the client may still take for the hidden one; "reused": and *)
(* one that has its inode number; "none": removed.                         *)
Served == {"a", "b", "c"}
Names == Served \cup {"hidden", "client", "nfs", "left", "copy", "reused",
                       "none"}
\* D, the directory of "c" if that is apart, D's parent, and a D that is gone
\* and of which there is still a note.
Dirs == {"D", "E", "P", "X"}
DirOf(e) == IF SecondApart /\ e = Second THEN "E" ELSE "D"
Unknown == {<<0, "unknown">>}   \* db.list: the listing is not known
Doubted == 5                    \* db.count: more than file 1 can have

VARIABLES
    (* The server and the kernel's NFS client.                             *)
    name,     \* name[e]: entry e's name
    late,     \* the dentries whose REMOVE by the client is on its way
    reading,  \* the dentries that a request of the client's own still holds
              \* though what sent it is closed (InFlight)
    dir,      \* "there"; "parent": an rmdir removed D, and all that is said
              \* of D here is of its parent from then on, which shows
              \* nothing; "gone": and that was removed too
    moved,    \* the entries whose hidden name is in D's parent
    asked,    \* file 1 was read while a REMOVE was on its way: the client,
              \* which forgets the link count as it sends that, has it back
              \* (fs/nfs/dir.c:nfs_dentry_iput)
    old,      \* and that is from before the REMOVE
    (* Holders of file 1.                                                  *)
    ust,      \* ust[u]: "none"; "path" (an O_PATH descriptor on dcfs's
              \* mount); "open"; "map" (a mapping whose descriptor is
              \* closed); "dead" (a file of a mount that is dead)
    uat,      \* uat[u]: the dentry u's backing file is on
    by,       \* by[u]: the entry by whose name u opened it, or took its
              \* O_PATH descriptor. dcfs cannot know it. (Target where it
              \* makes no difference which.)
    known,    \* the kernel knows the inode: no FORGET since its last LOOKUP
    used,     \* the dentries that dcfs opened the file on for a program
              \* since the last FORGET: a mapping may still be on one
    ending,   \* a call that removed or replaced a name has its reply and
              \* has not returned to its program
    serving,  \* the dentry that dcfs's descriptor for the opens is on, with
              \* its registered backing id; until the last RELEASE is served
    held,     \* the dentries that dcfs's other descriptors are on
    connected,  \* the FUSE connection of a dead mount is there, perhaps with
              \* no program (MountStays; else it goes with the last one)
    kdir, kfile,  \* the attributes of D and of file 1 in the cache of the
              \* kernel above dcfs: "none", "good" or "stale"
    (* dcfs.                                                               *)
    pc,       \* the step of the request being served, "idle", "down" or,
              \* after an orderly stop, "stopped"
    cur,      \* the entry being removed or replaced; else Target
    mine,     \* the entries that have a hidden name dcfs knows
    waits,    \* those of them that wait for the directory's next change
              \* though nobody has the file: rule 5
    prior,    \* those of them that an earlier run on this boot made
    suspect,  \* the directories of rule 10
    unsearched,  \* the directories that the start has yet to list
    begun,    \* a run began on this boot, as the cache has it
    earlier,  \* and one before this one had, as the start saw (kept
              \* while there are `unsearched`; `db.doubts` implies it)
    noted,    \* the directories noted on this boot: rule 5
    synced,   \* those of them that a power loss leaves there
    before,   \* and those that it has of earlier boots
    intent,   \* "yes": the notes say that "b" was renamed away, for "a"
              \* to come there: rule 4; "cleared": it says so no more, but
              \* would after a power loss (only by BugIntentNotSynced)
    db,       \* the cache database as of its last commit
    disk,     \* the commit of it that a power loss leaves
    (* The run's bound, and what the checks look at.                       *)
    downs,    \* crashes and power losses so far
    excused,  \* (only if HasSource)
              \* "b" may be missing: "gone": it was unlinked; "yes": a
              \* program holds the file by it, or did until a moment ago, and
              \* NFS itself has the gap; "hid": the same, but dcfs hides it
              \* first and mends the gap, rule 4; "ours": so it does, where
              \* NFS has none; "other": dcfs's file is on "b" for a program
              \* that has it by another name, or that has closed it, and is
              \* not hidden. ("no" again once "b" is there and no request
              \* or note is about it)
    off,      \* the entries that a program asked to remove or replace (not
              \* of a request that was cut off and left the name: a start)
    set,      \* "no"; "set": D has the times that a program gave it;
              \* "held": a program had a file then by a name that was
              \* removed from D, and NFS moves D's times at its end; "dead":
              \* the same, with a program of a dead mount; "race":
              \* an unlink had not returned. "moved", "raced": dcfs moved
              \* them after "set", "race"; "other", "parent", "killed":
              \* after "set" or "dead", by the limitations of those names
    mtime,    \* D's modification time: "own", a program's; "owed": dcfs has
              \* moved it by itself, and is to put it back; "moved": it has
              \* not; "cut": it cannot, as a crash came between, or the
              \* server gives no answer; "lapsed": it has forgotten that
              \* (only by BugTimeForgotten). (Kept if SetsTimes.)
    lied,     \* an rmdir failed over a directory that shows nothing, and no
              \* program has a file by a name that was removed from it:
              \* "refused", "mapped": the limitations; "yes". "torn": dcfs
              \* removed a hidden name that something held
    misled,   \* a stat was told a link count that is not the names'
    plain,    \* a plain unlink or rename took a file's last name while a
              \* program had it by an O_PATH descriptor alone
    aged,     \* the hidden names that a power loss left, while they are
    raised,   \* the entries that an rmdir has moved to a parent (only if
              \* SetsTimes)
    blind     \* a crash inside a replacement left a hidden name whose
              \* directory dcfs could not note, and the cache was deleted

marks == <<begun, earlier, noted, synced, before, intent>>
serverVars == <<name, late, reading, dir, moved, asked, old>>
holderVars == <<ust, uat, by, known, used, ending, serving, held,
                connected>>
kernelVars == <<kdir, kfile>>
dcfsVars == <<pc, cur, mine, prior, waits, suspect, unsearched, marks, db,
              disk>>
ghostVars == <<misled, plain, aged, raised, blind>>
runVars == <<downs, excused, off, set, mtime, lied, ghostVars>>
vars == <<serverVars, holderVars, kernelVars, dcfsVars, runVars>>

Tri == {"unknown", "good", "stale"}
TriFile == Tri \cup {"retired"}    \* file 1's row is deleted
Live == {"path", "open", "map"}

(* Where e's name is: an rmdir may have moved it, rule 14.                 *)
Where(e) == IF e \in moved THEN "P" ELSE DirOf(e)
InD(e) == Where(e) = "D"
Shows(nm, e) == nm[e] \in Served \cup {"nfs", "left", "copy", "reused"}
(* What dcfs shows of D, but for the client's names.                       *)
Content(nm) == {<<File(e), nm[e]>> : e \in {x \in Entries : InD(x)
                                                            /\ Shows(nm, x)}}
Count1 == Cardinality({e \in Entries1 : name[e] \in Served})
AtServer == Cardinality({e \in Entries1 : name[e] # "none"})
Shown1 == Cardinality({e \in Entries1 : Shows(name, e)})
Served1 == Count1 > 0
Named1 == \E e \in Entries1 : name[e] # "none"
LiveUser == \E u \in Users : ust[u] \in Live
HasFile == \E u \in Users : ust[u] # "none"
OpenUser == \E u \in Users : ust[u] = "open"
DeadUser == \E u \in Users : ust[u] = "dead"
(* File 1 is on the server: it has a name, or the server keeps it for an   *)
(* open one, this client's or a dead mount's.                              *)
Exists1 ==
    \/ Named1
    \/ Preserves /\ \/ serving # Nowhere
                    \/ \E u \in Users : ust[u] \in {"open", "map", "dead"}

TypeOK ==
    /\ name \in [Entries -> Names]
    /\ late \subseteq Entries1 /\ reading \subseteq Entries1
    /\ connected \in BOOLEAN
    /\ dir \in {"there", "parent", "gone"}
    /\ moved \subseteq Entries /\ raised \subseteq Entries
    /\ {asked, old, known, ending, begun, earlier} \subseteq BOOLEAN
    /\ {noted, synced, before} \subseteq SUBSET Dirs /\ synced \subseteq noted
    /\ intent \in {"no", "yes", "cleared"}
    /\ ust \in [Users -> {"none", "dead"} \cup Live]
    /\ uat \in [Users -> Places] /\ by \in [Users -> {0, 1, 3, 4}]
    /\ used \subseteq Places
    /\ serving \in Places /\ held \subseteq Places \ {Nowhere}
    /\ {kdir, kfile} \subseteq {"none", "good", "stale"}
    /\ pc \in {"idle", "down", "stopped", "u_hold", "u_rename", "u_plain",
               "r_hold", "r_hide", "r_back", "r_link", "r_rename", "r_rename2",
               "record", "failed", "rmdir", "rmdir_held", "over",
               "rmdir_moved", "over_moved", "rmdir_done", "stopping", "finish"}
    /\ cur \in Entries
    /\ mine \subseteq Entries /\ waits \subseteq mine
    /\ prior \subseteq mine
    /\ suspect \subseteq Dirs /\ unsearched \subseteq Dirs
    /\ {db.attr, disk.attr} \subseteq Tri
    /\ {db.file, disk.file} \subseteq TriFile
    /\ \A d \in {db, disk} : /\ d.list = Unknown
                                \/ d.list \subseteq {1, 2} \X Names
                             /\ {d.dirty, d.listed, d.doubts} \subseteq BOOLEAN
                             /\ d.count \in 0..Doubted
    /\ downs \in 0..MaxDowns
    /\ off \subseteq Entries
    /\ set \in {"no", "set", "held", "race", "moved", "raced", "other",
                "parent", "dead", "killed"}
    /\ mtime \in {"own", "owed", "moved", "cut", "lapsed"}
    /\ lied \in {"no", "refused", "mapped", "torn", "yes"}
    /\ aged \subseteq {e \in Entries : name[e] = "hidden"}
    /\ excused \in {"no", "yes", "hid", "ours", "other", "gone"}
    /\ {misled, plain, blind} \subseteq BOOLEAN

(* A row: D's attributes, file 1's but for the link count, and that        *)
(* (`count`, kept while the others are unknown), D's listing (the set of   *)
(* its entries, or Unknown), whether a start makes the row unknown         *)
(* (dirty; one bit for D and file 1, which every mutation here marks       *)
(* together), and rule 13: whether the cache doubts, and whether it has    *)
(* listed D since it was made.                                             *)
Init ==
    /\ name = [e \in Entries |->
                 CASE e = Target -> "b"
                   [] e = Source /\ HasSource -> "a"
                   [] e = Second /\ HasSecond -> "c"
                   [] OTHER -> "none"]
    /\ late = {} /\ reading = {} /\ connected = FALSE
    /\ dir = "there" /\ moved = {}
    /\ asked = FALSE /\ old = FALSE
    /\ ust = [u \in Users |-> "none"]
    /\ uat = [u \in Users |-> Nowhere]
    /\ by = [u \in Users |-> Nowhere] /\ used = {}
    /\ known = FALSE /\ ending = FALSE /\ serving = Nowhere /\ held = {}
    /\ kdir = "none" /\ kfile = "none"
    /\ pc = "idle" /\ cur = Target
    /\ mine = {} /\ prior = {} /\ waits = {} /\ suspect = {} /\ unsearched = {}
    /\ begun = TRUE /\ earlier = FALSE
    /\ noted = {} /\ synced = {} /\ before = {} /\ intent = "no"
    /\ db = [attr |-> "good", file |-> "good", count |-> Count1,
             list |-> Content(name), dirty |-> FALSE, listed |-> TRUE,
             doubts |-> FALSE]
    /\ disk = db
    /\ downs = 0 /\ excused = "no" /\ set = "no" /\ lied = "no"
    /\ mtime = "own"
    /\ off = {e \in Entries : name[e] = "none"}
    /\ plain = FALSE /\ aged = {} /\ raised = {}
    /\ blind = FALSE /\ misled = FALSE

-----------------------------------------------------------------------------
(* The backing's changes and the cache.                                    *)

Aged(value, changed) ==
    IF changed /\ value = "good" THEN "stale" ELSE value

AgedDb(d, dirChanged, fileChanged) ==
    [d EXCEPT !.attr = Aged(@, dirChanged), !.file = Aged(@, fileChanged)]

(* The names become `nm`: the server's times of D and of file 1 move, and  *)
(* what was read of them before is not true any more, except for the row   *)
(* `d`, which the caller may have made unknown.                            *)
DirChanged(nm) == \E e \in Entries : InD(e) /\ nm[e] # name[e]
FileChanged(nm) == \E e \in Entries1 : nm[e] # name[e]
NewNames(nm, d) ==
    /\ name' = nm
    /\ db' = AgedDb(d, DirChanged(nm), FileChanged(nm))
    /\ disk' = AgedDb(disk, DirChanged(nm), FileChanged(nm))
ServerNames(nm) ==
    /\ NewNames(nm, db)
    /\ kdir' = Aged(kdir, DirChanged(nm))
    /\ kfile' = Aged(kfile, FileChanged(nm))

Commit(new, durable) ==
    /\ db' = new
    /\ disk' = IF durable THEN new ELSE disk

FileUnknown(d) == [d EXCEPT !.file = IF @ = "retired" THEN @ ELSE "unknown"]
Marked(d) ==
    [FileUnknown(d) EXCEPT !.attr = "unknown", !.list = Unknown,
                           !.dirty = TRUE]

(* Whether a read of file 1 by its handle says ESTALE. With subtree_check  *)
(* the server may have forgotten the file's dentry, and may have it again  *)
(* by the next read, whoever asked for a name of the file.                 *)
SaysStale == IF Exists1 THEN {FALSE} \cup {SubtreeCheck} ELSE {TRUE}

(* The dentries that something holds: a program's own file, an open's with *)
(* passthrough only, and dcfs's descriptors.                               *)
HeldBy(st, at, sv, h) ==
    {at[u] : u \in {x \in Users : \/ st[x] \in {"map", "dead"}
                                  \/ st[x] = "open" /\ Passthrough}}
        \cup {sv} \cup h
Busy(e) == e \in reading \cup HeldBy(ust, uat, serving, held)
BusyByUser(e) == \E u \in Users : ust[u] # "none" /\ uat[u] = e

(* The holders become these: a dentry with one of the client's names that  *)
(* has lost its last one is gone, and its REMOVE is on its way.            *)
Clients == {e \in Entries1 : name[e] = "client"}
HoldersBy(st, n, at, sv, h) ==
    /\ ust' = st /\ uat' = at /\ serving' = sv /\ held' = h
    /\ by' = [u \in Users |-> CASE st[u] = "none" -> Nowhere
                                 [] SetsTimes \/ SecondApart -> n[u]
                                 [] OTHER -> Target]
    /\ LET left == {e \in HeldBy(ust, uat, serving, held)
                              \ HeldBy(st, at, sv, h) :
                        e \in Entries1 /\ name[e] # "none"}
       IN \E still \in IF InFlight THEN {{}, left} ELSE {{}} :
             /\ reading' = reading \cup still
             /\ late' = late \cup (Clients \ (HeldBy(st, at, sv, h)
                                                \cup reading \cup still))

Holders(st, at, sv, h) == HoldersBy(st, by, at, sv, h)

(* The dentries that an open by handle may find: one of the file's, or a   *)
(* new one with no name.                                                   *)
ByHandle == {e \in Entries1 \ late : name[e] # "none"} \cup {Nameless}
(* A name that dcfs shows, and one that it hides.                          *)
ByName == {e \in Entries1 : name[e] \in {"b", "c"}}
ByHidden == {e \in mine : File(e) = 1 /\ name[e] = "hidden"}
Leftovers == {e \in Entries \ mine : name[e] = "hidden"}
HiddenInD == {e \in Entries : InD(e) /\ name[e] = "hidden"}
ClientsInD == {e \in Clients : InD(e)}

-----------------------------------------------------------------------------
(* Requests on D. A request's steps run with nothing else served.          *)

Idle == pc = "idle"
Down == pc \in {"down", "stopped"}
Runs == ~Down
(* A count is not asked for while there is a hidden name that dcfs could   *)
(* not note, and the cache was deleted (the limitation cache_deleted).     *)
Sighted == Runs /\ (blind => Extra \notin Leftovers)
InRequest == pc \notin {"idle", "down", "stopped"}
InRmdir == pc \in {"rmdir", "rmdir_held", "over", "rmdir_moved", "over_moved"}
\* It has moved a hidden name to the parent.
HasMoved == pc \in {"rmdir_moved", "over_moved"}

(* Every RELEASE of a program that has closed the file was served.         *)
Connected == IF MountStays THEN connected ELSE DeadUser
Ordered == ReleaseInOrder => (serving = Nowhere \/ OpenUser)
(* The kernel has queued file 1's FORGET: it has dropped the last name's   *)
(* dentry, no program has the file, and the call that took the name has    *)
(* returned (fs/namei.c:do_unlinkat drops the inode before that).          *)
Due == known /\ ~LiveUser /\ ~Served1 /\ ~ending

(* A program has file 1, or may have it for all that dcfs knows, on e's    *)
(* dentry: an open or a mapping of this run's, or any of a dead mount.     *)
Used(e) == serving = e \/ e \in used \/ Connected
(* Whether the file has another name than e.                               *)
Linked(e) == File(e) = 1 /\ \E x \in Entries1 \ {e} : name[x] \in Served
(* Rule 5: e's hidden name may go. An earlier run's goes only once the     *)
(* connection of that run's mount is gone. (File 2, which nobody holds, is *)
(* forgotten as the call returns.)                                         *)
Free(e) ==
    /\ (e \in prior /\ ~BugDeadIgnored) => ~Connected
    /\ ~(e = Target /\ intent = "yes")
    /\ IF File(e) = 2 THEN ~ending
       ELSE \/ Served1 /\ ~Used(e)
            \/ serving = Nowhere /\ (~known \/ BugRemovedEarly)
               /\ (~Served1 \/ BugNoWait)
            \/ serving = Nowhere /\ BugReapsByCount /\ db.count > 0
(* It waits for the directory's next change while the file has another     *)
(* name. (It holds no space then.)                                         *)
Lingers(e) == e \in waits \/ (File(e) = 1 /\ Served1 /\ ~BugNoWait)
Reapable == {e \in mine : Free(e) /\ ~Lingers(e)}
(* What the notes still have to have, with the hidden names `m` known  *)
(* and the directories `dirs` not listed: rule 5.                          *)
Notes(old1, m, dirs) ==
    {x \in old1 : \/ x \in dirs /\ ~BugNoteDropped
                  \/ \E e \in m : Where(e) = x}
Renote(m, dirs) ==
    /\ noted' = Notes(noted, m, dirs)
    /\ synced' = Notes(synced, m, dirs)
    /\ before' = Notes(before, m, dirs)

(* A request is served: rule 6, and what rule 5 lets go has gone.          *)
Ready ==
    /\ Idle /\ Ordered
    /\ ~Due \/ BugForgetPassed
    /\ Reapable = {}
    /\ unsearched = {} \/ BugNotSearched
(* And it changes D, or removes a name anywhere: a name that is to come    *)
(* back has (rule 4), or the request fails.                                *)
ReadyToChange == Ready /\ intent # "yes"

There == \E e \in Entries : name[e] = "b"
(* dcfs has moved D's modification time by itself.                         *)
Moves == IF ~SetsTimes \/ mtime = "lapsed" THEN mtime
         ELSE IF BugTimeNotPutBack THEN "moved" ELSE "owed"
(* What a program asked for has been done to D: that is its time then. (A  *)
(* target that dcfs hid is not replaced before the new file is there.)     *)
Happened == /\ pc \in {"record", "failed"} /\ InD(cur)
            /\ name[cur] \notin Served
            /\ intent = "yes" => There
Settled == IF Happened THEN "own" ELSE mtime
(* dcfs is cut off, or cannot find out what has happened.                  *)
CutOff == IF Settled \in {"owed", "lapsed"} THEN "cut" ELSE Settled

(* Phase 1: `e` is removed.                                                *)
Begin(e, step) ==
    /\ Commit(Marked(db), TRUE)
    /\ pc' = step /\ cur' = e
    /\ known' = (known \/ File(e) = 1)
    /\ used' = used
    /\ off' = off \cup {e}
    /\ set' = IF InD(e) THEN "no" ELSE set
    /\ mtime' = IF BugTimeForgotten /\ InD(e) /\ mtime = "owed"
                THEN "lapsed" ELSE mtime
    /\ UNCHANGED <<serverVars, ust, uat, by, ending, serving, held,
                   kernelVars, mine, prior, waits, suspect, unsearched,
                   marks, downs, lied, ghostVars, connected>>

BeginUnlink(e) ==
    /\ ReadyToChange /\ dir # "gone" /\ name[e] \in Served
    /\ Begin(e, "u_hold")
    /\ excused' = IF HasSource /\ name[e] = "b" THEN "gone" ELSE excused

(* rename(a, b).                                                           *)
Links == HasLinks /\ ~BugNoLink
(* Rule 4: "b" is renamed to a hidden name before "a" comes.               *)
HideFirst == serving = Target \/ (Linked(Target) /\ Used(Target))
(* A program has the file by "b", where NFS has the gap too.               *)
HeldByName ==
    \E u \in Users : ust[u] # "none" /\ uat[u] = Target /\ by[u] = Target
BeginReplace ==
    /\ ReadyToChange /\ dir # "gone"
    /\ name[Source] = "a" /\ name[Target] = "b" /\ name[Extra] = "none"
    /\ Begin(Target, "r_hold")
    /\ excused' = "no"

(* Rule 4, for a file that nothing may hold by "b" for all dcfs knows.     *)
LinkOrRename == IF Links /\ ~Linked(Target) THEN "r_link" ELSE "r_rename"
(* Before the syscall dcfs closes what serves no open (rule 2).            *)
Hold ==
    /\ pc \in {"u_hold", "r_hold"}
    /\ Holders(ust, uat, serving,
               IF BugKeepsOwn \/ File(cur) = 2 THEN held ELSE {})
    /\ pc' = CASE pc = "u_hold" /\ BugUnlinks -> "u_plain"
               [] pc = "u_hold" /\ ~BugUnlinks ->
                     IF Linked(cur) /\ ~Used(cur) THEN "u_plain"
                     ELSE "u_rename"
               [] pc = "r_hold" /\ HideFirst /\ ~BugNotHidden
                     -> "r_hide"
               [] OTHER -> LinkOrRename
    /\ excused' = CASE pc = "u_hold" -> excused
                    [] pc = "r_hold" /\ HideFirst ->
                          IF HeldByName THEN "hid" ELSE "ours"
                    [] pc = "r_hold" /\ ~HideFirst ->
                          IF HeldByName THEN "yes"
                          ELSE IF BusyByUser(Target) THEN "other" ELSE "no"
    /\ UNCHANGED <<name, dir, moved, asked, old, known, used, ending,
                   connected, kernelVars, cur, mine, prior, waits, suspect,
                   unsearched, marks, db, disk, downs, off, set, mtime, lied,
                   ghostVars>>

(* What unlinkat of e leaves: a REMOVE, or a rename to one of the client's *)
(* names if the dentry is held (fs/nfs/dir.c:nfs_unlink).                  *)
Unlinked(e) == IF Busy(e) /\ ~Preserves THEN "client" ELSE "none"
(* Rule 10, after the names became `nm`.                                   *)
Asked(nm) ==
    suspect' = suspect \cup
        (IF BugNotAsked THEN {}
         ELSE {Where(e) : e \in {x \in Entries1 :
                                    /\ nm[x] = "client" /\ name[x] # "client"
                                    /\ Used(x) \/ ~BugAskedIfUsed}})
(* File 1's last name that dcfs knows goes by a plain call.                *)
PlainLoses(nm) ==
    /\ ust' = ust
    /\ plain' = (plain \/ /\ \E u \in Users : ust[u] = "path"
                          /\ \A e \in Entries1 :
                                /\ nm[e] \notin Served
                                /\ ~(e \in mine /\ nm[e] = "hidden"))

(* Before e's hidden name is made in directory x: rule 5.                  *)
Note(x, sync) ==
    /\ before' = before
    /\ \/ ~BugNotNoted /\ noted' = noted \cup {x}
          /\ synced' = IF sync /\ ~BugNotSynced THEN synced \cup {x}
                       ELSE synced
       \/ BugNotNoted /\ UNCHANGED <<noted, synced>>
       \/ "note" \in Refusals /\ ~Linked(cur) /\ UNCHANGED <<noted, synced>>

(* linkat(b, the hidden name), and the rename to one.                      *)
Link ==
    /\ pc = "r_link"
    /\ ServerNames([name EXCEPT ![Extra] = "hidden"])
    /\ mine' = mine \cup {Extra} /\ prior' = prior
    /\ Note(Where(Extra), TRUE)
    /\ pc' = "r_rename" /\ mtime' = Moves
    /\ UNCHANGED <<late, reading, dir, moved, asked, old, holderVars,
                   cur, waits, suspect, unsearched, begun, earlier,
                   intent, downs, excused, off, set, lied, ghostVars>>
Hide ==
    /\ pc = "u_rename"
    /\ ServerNames([name EXCEPT ![cur] = "hidden"])
    /\ mine' = mine \cup {cur} /\ prior' = prior
    /\ Note(Where(cur), Linked(cur))
    /\ pc' = "record" /\ mtime' = IF InD(cur) THEN Moves ELSE mtime
    /\ UNCHANGED <<late, reading, dir, moved, asked, old, holderVars,
                   cur, waits, suspect, unsearched, begun, earlier,
                   intent, downs, excused, off, set, lied, ghostVars>>
(* Rule 4, for a file that is hidden first. If the note cannot be written  *)
(* it is not.                                                              *)
HideTarget ==
    /\ pc = "r_hide"
    /\ ServerNames([name EXCEPT ![cur] = "hidden"])
    /\ mine' = mine \cup {cur} /\ prior' = prior
    /\ noted' = noted \cup {Where(cur)} /\ synced' = synced \cup {Where(cur)}
    /\ before' = before /\ intent' = IF BugNoIntent THEN "no" ELSE "yes"
    /\ UNCHANGED excused
    /\ pc' = "r_rename" /\ mtime' = Moves
    /\ UNCHANGED <<late, reading, dir, moved, asked, old, holderVars,
                   cur, waits, suspect, unsearched, begun, earlier, downs,
                   off, set, lied, ghostVars>>
Cleared == IF BugIntentNotSynced /\ intent = "yes" THEN "cleared" ELSE "no"
(* The rename of "a" was refused: "b" comes back, by a rename, looked at as *)
(* in rule 3. If that is refused too, or dcfs cannot find out whether it   *)
(* was done, the notes go on saying so; the count is doubted then.  *)
Restored == [name EXCEPT ![Target] = "b"]
(* What dcfs has hidden, once "b" has told it whether its file is back.    *)
Known == IF name[Target] = "hidden" THEN mine ELSE mine \ {Target}
PutBack ==
    /\ pc = "r_back" /\ pc' = "failed"
    /\ \/ /\ ServerNames(Restored)
          /\ mine' = mine \ {Target} /\ intent' = Cleared
       \/ /\ intent' = IF BugRestoreDropped THEN Cleared ELSE intent
          /\ UNCHANGED <<name, db, disk, kdir, kfile, mine>>
       \/ /\ NewNames(Restored, [db EXCEPT !.count = Doubted])
          /\ kdir' = Aged(kdir, TRUE) /\ kfile' = Aged(kfile, TRUE)
          /\ UNCHANGED <<mine, intent>>
    /\ prior' = prior \cap mine' /\ waits' = waits \cap mine'
    /\ UNCHANGED <<late, reading, dir, moved, asked, old, holderVars,
                   cur, suspect, unsearched, begun, earlier, noted,
                   synced, before, runVars>>
(* A call that the server did and said had failed is, by rule 3, the same  *)
(* step as one that it said it did. Without the rule:                      *)
Misheard ==
    /\ \/ /\ BugErrorTrusted /\ pc = "u_rename" /\ pc' = "u_plain"
          /\ ServerNames([name EXCEPT ![cur] = "hidden"])
       \/ /\ BugLinkErrorTrusted /\ pc = "r_link" /\ pc' = "r_rename"
          /\ ServerNames([name EXCEPT ![Extra] = "hidden"])
       \/ /\ BugErrorTrusted
          /\ pc = "u_plain" /\ name[cur] = "hidden" /\ pc' = "failed"
          /\ UNCHANGED <<name, db, disk, kdir, kfile>>
    /\ UNCHANGED <<late, reading, dir, moved, asked, old, holderVars,
                   cur, mine, prior, waits, suspect, unsearched, marks,
                   runVars>>
(* The call failed, or the server did it, and dcfs cannot find out: the    *)
(* request fails. (That dcfs asks again before it serves anything of D or  *)
(* of the file makes the look one step with this.)                         *)
LookFails ==
    /\ Refusals # {} /\ pc \in {"u_rename", "r_link"}
    /\ LET e == IF pc = "r_link" THEN Extra ELSE cur
       IN \E now \in {"hidden", name[e]} :
             /\ ServerNames([name EXCEPT ![e] = now])
             /\ mine' = IF now = "hidden" /\ ~BugLookTrusted
                        THEN mine \cup {e} ELSE mine
             /\ prior' = prior
             /\ Note(Where(e), pc = "r_link" \/ Linked(cur))
             /\ mtime' = IF now = "hidden" /\ InD(e) THEN Moves ELSE mtime
    /\ pc' = "failed"
    /\ UNCHANGED <<late, reading, dir, moved, asked, old, holderVars,
                   cur, waits, suspect, unsearched, begun, earlier,
                   intent, downs, excused, off, set, lied, ghostVars>>
(* The plain calls' answer is the program's: "failed", though it is done.  *)
Answers == {"record"} \cup IF Refusals # {} THEN {"failed"} ELSE {}
PlainUnlink ==
    /\ pc = "u_plain" /\ name[cur] \in Served
    /\ LET nm == [name EXCEPT ![cur] = Unlinked(cur)]
       IN ServerNames(nm) /\ Asked(nm) /\ PlainLoses(nm)
    /\ pc' \in Answers
    /\ UNCHANGED <<late, reading, dir, moved, asked, old, uat, by,
                   known, used, ending, serving, held, connected, cur, mine,
                   prior, waits, unsearched, marks, downs, excused, off, set,
                   mtime, lied, misled, aged, raised, blind>>

Moved == [name EXCEPT ![Source] = "b"]
(* fs/nfs/dir.c:nfs_rename: one RENAME; or, if the target's dentry has a   *)
(* holder, a rename of the target to one of the client's names first and   *)
(* then the RENAME, so that "b" is missing in between. (It does not ask    *)
(* what the server preserves.) After rule 4's rename there is no target.   *)
ReplaceSyscall ==
    LET first == pc = "r_rename" /\ name[cur] = "b" /\ Busy(cur)
        \* A request of the client's, for a program that has closed the
        \* file: NFS has the gap too, if that opened it by "b".
        flying == first /\ cur \in reading /\ excused = "no"
        nm == CASE first -> [name EXCEPT ![cur] = "client"]
                [] ~first /\ name[cur] = "b" -> [Moved EXCEPT ![cur] = "none"]
                [] OTHER -> Moved
    IN /\ pc \in {"r_rename", "r_rename2"}
       /\ ServerNames(nm) /\ Asked(nm) /\ PlainLoses(nm)
       /\ pc' \in IF first THEN {"r_rename2"} ELSE Answers
       /\ UNCHANGED <<late, reading, dir, moved, asked, old, uat, by,
                      known, used, ending, serving, held, connected, cur, mine,
                      prior, waits, unsearched, marks, downs, off, set, mtime,
                      lied, misled, aged, raised, blind>>
       /\ excused' = IF flying THEN "other" ELSE excused

(* The server refuses a call; a target that was held has the client's name *)
(* by then. Rules 3 and 4: the plain call follows a hidden name's.         *)
Fail ==
    /\ Refusals # {}
    /\ pc = "u_rename" => \/ Refusals \cap {"disk", "quota", "project"} # {}
                          \/ "note" \in Refusals /\ Linked(cur)
    /\ pc = "r_hide" => Refusals \cap {"disk", "quota", "project", "note"} # {}
    /\ pc = "r_link" => Refusals \cap {"project", "replace"} # {}
    /\ pc \in {"u_rename", "u_plain", "r_hide", "r_link", "r_rename",
              "r_rename2"}
    /\ pc' = CASE pc = "u_rename" -> "u_plain"
               [] pc = "r_hide" -> LinkOrRename
               [] pc = "r_link" -> "r_rename"
               [] pc = "r_rename" /\ name[cur] = "hidden" -> "r_back"
               [] OTHER -> "failed"
    /\ excused' = CASE pc = "r_hide" /\ excused = "hid" -> "yes"
                    [] pc = "r_hide" /\ excused = "ours" ->
                          IF Busy(Target) THEN "other" ELSE "no"
                    [] OTHER -> excused
    /\ UNCHANGED <<serverVars, holderVars, kernelVars, cur, mine, prior, waits,
                   suspect, unsearched, marks, db, disk, downs, off, set,
                   mtime, lied, ghostVars>>

(* What the client says of file 1's links from its cache, and what the     *)
(* server says.                                                            *)
Said == {AtServer} \cup IF old THEN {AtServer + 1} ELSE {}
(* A read of file 1's attributes while a REMOVE is on its way; `force`     *)
(* asks the server.                                                        *)
Asking(force) ==
    /\ asked' = (asked \/ late # {})
    /\ old' = (old /\ ~force)
(* Nothing is recorded of D that may change behind dcfs: rule 10.          *)
DirKept ==
    "D" \notin suspect /\ (db.listed \/ ~db.doubts \/ BugTimesUnlisted)
(* File 1's attributes are read into the row `d`: rule 9. (With no other   *)
(* name in the cache, one link may be an earlier run's.)                   *)
FileRead(d, n) ==
    LET shown == n - Cardinality(ByHidden)
    IN IF BugServerCount THEN [d EXCEPT !.file = "good", !.count = n]
       ELSE IF /\ ~d.doubts \/ shown < (IF Served1 THEN 2 ELSE 1) \/ BugNotLive
               /\ \/ d.count # Doubted /\ shown <= d.count
                  \/ d.count = Doubted /\ shown = 0
                  \/ d.count = Doubted /\ shown = 1 /\ Served1
                  \/ d.count = Doubted /\ suspect = {}
            THEN [d EXCEPT !.file = "good", !.count = shown]
            ELSE d
(* One link less.                                                          *)
CountOff(d) ==
    [d EXCEPT !.count = IF BugNotCounted \/ @ \in {0, Doubted} THEN @
                        ELSE @ - 1]
(* File 1's row goes if nothing can ask for it any more: rule 11. (What    *)
(* the kernel still knows, dcfs answers from its descriptor.)              *)
Retired(d, sv) ==
    IF d.count = 0 /\ sv = Nowhere
    THEN [d EXCEPT !.file = "retired"] ELSE d
(* Rule 1. (If dcfs has it open, the RELEASE keeps that descriptor.)       *)
HeldAfter(d) ==
    IF d.count = 0 /\ serving = Nowhere /\ ByHidden # {} /\ ~BugNotHeld
       /\ File(cur) = 1
    THEN \E e \in ByHidden : held' = {e}
    ELSE UNCHANGED held

(* A program has file 1 by a name that was removed from D. NFS keeps a     *)
(* name of the client's in D then, until the program's end.                *)
ByRemoved ==
    /\ dir = "there"
    /\ \E u \in Users : /\ by[u] # Nowhere /\ DirOf(by[u]) = "D"
                       /\ name[by[u]] \notin Served
(* A name of an earlier run's that had to wait for longer than a program   *)
(* had the file: the limitation killed_times.                              *)
Late(e) == /\ e \in prior /\ ~DeadUser
           /\ File(e) = 2 \/ MountStays \/ Refusals # {}
(* Rule 7: the unlinkat of a hidden name, for which dcfs closes the        *)
(* descriptor that it holds the file by; and rule 10.                      *)
(* (Also if the server did it and said that it failed: rule 3.)            *)
ReapWith(e, kept) ==
    \E flies \in IF InFlight /\ e \in held THEN BOOLEAN ELSE {FALSE} :
    LET busy == \/ e \in reading \cup HeldBy(ust, uat, serving, held \ {e})
                \/ flies
        \* What rule 5 waits for, though not for a request of the client's.
        torn == \/ serving = e
                \/ \E u \in Users :
                      /\ uat[u] = e
                      /\ \/ ust[u] = "map" \/ (ust[u] = "open" /\ Passthrough)
                         \/ ust[u] = "dead" /\ Served1
        nm == [name EXCEPT ![e] = IF busy /\ ~Preserves THEN "client"
                                  ELSE "none"]
    IN /\ held' = held \ {e}
       /\ reading' = IF flies /\ nm[e] = "client" THEN reading \cup {e}
                     ELSE reading
       /\ NewNames(nm, IF kept THEN db ELSE
                       [(IF File(e) = 1 THEN FileUnknown(db) ELSE db)
                        EXCEPT !.attr = IF InD(e) /\ ~BugTimesKept
                                        THEN "unknown" ELSE @,
                               !.count = IF e \in Leftovers /\ File(e) = 1
                                         THEN Doubted ELSE @])
       /\ kdir' = IF BugKernelNotTold THEN Aged(kdir, DirChanged(nm))
                  ELSE IF InD(e) THEN "none" ELSE kdir
       /\ kfile' = IF File(e) = 1 THEN "none" ELSE kfile
       /\ mine' = IF kept THEN mine ELSE mine \ {e}
       /\ prior' = prior \cap mine'
       /\ waits' = IF kept THEN waits \cup {e} ELSE waits \ {e}
       /\ Asked(nm) /\ aged' = aged \ {e}
       /\ lied' = IF torn THEN "torn" ELSE lied
       /\ Renote(mine', unsearched)
       /\ set' = CASE ~InD(e) -> set
                   [] set = "dead" ->
                         CASE ~ByRemoved -> "no"
                           [] e \in prior /\ DeadUser -> "moved"
                           [] OTHER -> "killed"
                   [] set = "held" ->
                         CASE ~ByRemoved -> "no"
                           [] ByRemoved /\ Late(e) -> "killed"
                           [] OTHER -> "moved"
                   [] set = "set" /\ e \in raised -> "parent"
                   [] set = "set" /\ File(e) = 1 /\ ~Served1
                      /\ (HasSecond /\ SecondApart) -> "other"
                   [] set = "set" /\ Late(e) -> "killed"
                   [] set = "set" -> "moved"
                   [] set = "race" -> "raced"
                   [] OTHER -> set
       /\ mtime' = IF InD(e) /\ pc # "record" THEN Moves ELSE mtime
       /\ UNCHANGED <<late, dir, moved, asked, old, ust, uat, by,
                      known, used, ending, serving, connected, pc, cur,
                      unsearched, begun, earlier, intent, downs, excused,
                      off, misled, plain, raised, blind>>

(* Rule 7: what is left for dcfs to do before it tells of D's times. The   *)
(* server may refuse.                                                      *)
PutTimeBack ==
    /\ pc \in {"idle", "stopping"} /\ mtime = "owed"
    /\ mtime' \in {"own"} \cup IF Refusals # {} THEN {"cut"} ELSE {}
    /\ db' = AgedDb(db, TRUE, FALSE) /\ disk' = AgedDb(disk, TRUE, FALSE)
    /\ kdir' = Aged(kdir, TRUE)
    /\ UNCHANGED <<serverVars, holderVars, kfile, pc, cur, mine, prior, waits,
                   suspect, unsearched, marks, downs, excused, off, set, lied,
                   ghostVars>>

Reap(e) == ReapWith(e, FALSE) \/ (BugRefusalKept /\ ReapWith(e, TRUE))

(* As soon as rule 5 lets it go. The server may refuse.                    *)
ReapNow(e) == Idle /\ e \in Reapable /\ Reap(e)
ReapRefused(e) ==
    /\ Refusals # {} /\ Idle /\ e \in Reapable
    /\ waits' = waits \cup {e}
    /\ Commit([(IF File(e) = 1 THEN FileUnknown(db) ELSE db)
               EXCEPT !.attr = IF InD(e) THEN "unknown" ELSE @], FALSE)
    /\ kdir' = IF InD(e) THEN "none" ELSE kdir
    /\ kfile' = IF File(e) = 1 THEN "none" ELSE kfile
    /\ UNCHANGED <<serverVars, holderVars, pc, cur, mine, prior, suspect,
                   unsearched, marks, runVars>>
(* One that waited goes with a change of its directory.                    *)
ReapWaiting(e) ==
    /\ pc = "record" /\ Where(cur) = Where(e)
    /\ e \in mine /\ Lingers(e) /\ (Free(e) \/ BugWaitsUnchecked)
    /\ Reap(e)

(* Phase 3 and the reply; the kernel drops what it had of D and the file   *)
(* (DropKernelAttrs). A removed name goes from the listing and the rest of *)
(* it stays; a directory that was never listed as a whole stays so. File 1 *)
(* is read by its handle; if that answers ESTALE, its attributes stay      *)
(* unknown.                                                                *)
FileAfter(d, n, stale) ==
    LET less == CountOff(d)
    IN IF BugStaleRetires /\ stale /\ serving = Nowhere
       THEN [less EXCEPT !.file = "retired"]
       ELSE Retired(IF stale \/ less.count = 0 THEN less
                    ELSE FileRead(less, n), serving)
(* Rule 9: what a read says, and whether it asks the server.               *)
Forced == db.count = Doubted /\ ~BugCountCached
Reads == IF Forced THEN {AtServer} ELSE Said

(* What allowed "b" to be missing is over with it: the next gap needs a    *)
(* reason of its own.                                                      *)
Excusing == IF There /\ intent' = "no" THEN "no" ELSE excused

Record ==
    /\ pc = "record"
    /\ \E list \in {Unknown} \cup IF db.listed THEN {Content(name)} ELSE {},
          n \in Reads, stale \in SaysStale :
           LET d == IF File(cur) = 1 THEN FileAfter(db, n, stale) ELSE db
           IN Commit(IF ~DirKept THEN d
                     ELSE [d EXCEPT !.attr = IF Settled = "owed" THEN @
                                             ELSE "good", !.list = list],
                     FALSE)
    /\ HeldAfter(db')
    /\ kdir' = "none" /\ kfile' = "none"
    /\ pc' = "idle" /\ cur' = Target /\ ending' = TRUE
    /\ Asking(Forced)
    /\ Renote(mine, unsearched) /\ intent' = Cleared /\ mtime' = Settled
    /\ excused' = Excusing
    /\ UNCHANGED <<name, late, reading, dir, moved, ust, uat, by,
                   known, used, serving, connected, mine, prior, waits,
                   suspect, unsearched, begun, earlier, downs, off, set,
                   lied, ghostVars>>

(* A call that failed: dcfs looks the name up (ReresolveAfterFailure). If  *)
(* it is gone, the file has lost it all the same. A hidden name that was   *)
(* made goes by rule 5. If the look fails too, the count is doubted.       *)
RecordFailure ==
    /\ pc = "failed"
    /\ LET gone == /\ File(cur) = 1
                   /\ \/ name[cur] \notin Served /\ ~BugFailureNotCounted
                      \/ BugFailureCounted
       IN \/ /\ Commit(Retired(IF gone THEN CountOff(db) ELSE db, serving),
                       FALSE)
             /\ intent' = IF There THEN Cleared ELSE intent
             /\ mine' = IF There THEN Known ELSE mine
             /\ mtime' = IF Settled = "lapsed" THEN "moved" ELSE Settled
          \/ /\ Refusals # {}
             /\ Commit(IF File(cur) = 1 THEN [db EXCEPT !.count = Doubted]
                       ELSE db, FALSE)
             /\ UNCHANGED <<mine, intent>> /\ mtime' = CutOff
    /\ HeldAfter(db')
    /\ kdir' = "none" /\ kfile' = "none"
    /\ pc' = "idle" /\ cur' = Target /\ ending' = TRUE
    /\ excused' = Excusing
    /\ prior' = prior \cap mine' /\ waits' = waits \cap mine'
    /\ Renote(mine', unsearched)
    /\ off' = IF name[cur] \in Served THEN off \ {cur} ELSE off
    /\ UNCHANGED <<serverVars, ust, uat, by, known, used, serving, connected,
                   suspect, unsearched, begun, earlier, downs, set,
                   lied, ghostVars>>

Return ==
    /\ ending /\ ending' = FALSE
    /\ ~InRmdir        \* or it returns after that one's reply: the same
    /\ UNCHANGED <<serverVars, ust, uat, by, known, used, serving, held,
                   kernelVars, dcfsVars, runVars, connected>>

(* rmdir of D, once dcfs shows nothing in it (else ENOTEMPTY, rightly).    *)
(* It may fail if a program has a file by a name that was removed from D,  *)
(* or had one as the rmdir began ("rmdir_held": its RELEASE is behind it). *)
(* The client's rmdir waits for a REMOVE under way (rmdir_sem, fs/nfs/     *)
(* dir.c:nfs_rmdir). If the server says that D is not empty, dcfs lists it *)
(* (rule 14), removes or moves what is its own if nothing else is there,   *)
(* and asks once more.                                                     *)
BeginRmdir ==
    /\ ReadyToChange /\ dir # "gone"
    /\ Content(name) = {}
    /\ Commit([db EXCEPT !.attr = "unknown", !.list = Unknown,
                         !.dirty = TRUE], TRUE)
    /\ pc' \in IF ByRemoved /\ ClientsInD # {} THEN {"rmdir_held"}
              ELSE {"rmdir", "over"}
    /\ set' = "no" /\ mtime' = mtime
    /\ UNCHANGED <<serverVars, holderVars, kernelVars, cur, mine, prior,
                   waits, suspect, unsearched, marks, downs, excused, off,
                   lied, ghostVars>>
Stays(e) == BugLeftoverStays /\ e \notin mine
RmdirReap(e) ==
    /\ InRmdir /\ ~HasMoved /\ e \in HiddenInD /\ Free(e) /\ ~Stays(e)
    /\ ClientsInD = {}
    /\ Reap(e)
(* The rename to the parent, which is noted before. D's times and the      *)
(* file's ctime move. (Their rows are dirty on the disk, as there is a     *)
(* hidden name: rule 8. So is the parent's, whose times the rmdir moves.)  *)
CanMove(e) == ~BugNotMoved /\ "move" \notin Refusals
              /\ ~("note" \in Refusals /\ Linked(e))
RmdirMove(e) ==
    /\ InRmdir /\ e \in HiddenInD /\ ~Stays(e)
    /\ HasMoved \/ \A x \in HiddenInD : ~Free(x) \/ Stays(x)
    /\ ClientsInD = {} /\ CanMove(e)
    /\ pc' = IF pc \in {"over", "over_moved"} THEN "over_moved"
             ELSE "rmdir_moved"
    /\ moved' = moved \cup {e} /\ mine' = mine \cup {e} /\ prior' = prior
    /\ raised' = IF SetsTimes THEN raised \cup {e} ELSE raised
    /\ \/ /\ noted' = noted \cup {"P"}
          /\ synced' = IF Linked(e) THEN synced \cup {"P"} ELSE synced
       \/ /\ BugMoveNotNoted \/ "note" \in Refusals
          /\ UNCHANGED <<noted, synced>>
    /\ kfile' = IF File(e) = 1 THEN "none" ELSE kfile
    /\ kdir' = IF BugMoveNotTold THEN Aged(kdir, TRUE) ELSE "none"
    /\ LET d == [AgedDb(db, TRUE, FALSE) EXCEPT
                    !.count = IF e \in Leftovers /\ File(e) = 1
                              THEN Doubted ELSE @]
       IN db' = IF File(e) = 1 /\ ~BugMoveKept THEN FileUnknown(d)
                ELSE AgedDb(d, FALSE, File(e) = 1)
    /\ disk' = AgedDb(disk, TRUE, File(e) = 1)
    /\ mtime' = Moves
    /\ UNCHANGED <<name, late, reading, dir, asked, old, holderVars,
                   cur, waits, suspect, unsearched, begun, earlier,
                   before, intent, downs, excused, off, set, lied, misled,
                   plain, aged, blind>>
(* D stands for its parent once D is gone. A cache with doubts that had     *)
(* listed the parent while a name of the client's was in it had made it    *)
(* suspect (List): where it is not, the cache has not listed it.           *)
ParentUnread == /\ db.doubts /\ "P" \notin suspect
                /\ \E e \in Clients : Where(e) = "P"
Raised(dirs) == (dirs \ {"D", "P"}) \cup (IF "P" \in dirs THEN {"D"} ELSE {})
(* A note of D outlives it: "X".                                           *)
RaisedNotes(dirs) == Raised(dirs) \cup (IF "D" \in dirs THEN {"X"} ELSE {})
(* The server has removed D. dcfs records that, and the reply goes.        *)
RmdirRecord ==
    /\ pc = "rmdir_done" /\ pc' = "idle"
    /\ noted' = noted \ {"X"} /\ synced' = synced \ {"X"}
    /\ before' = before \ {"X"}
    /\ Commit(db, TRUE)
    /\ UNCHANGED <<serverVars, holderVars, kernelVars, cur, mine, prior,
                   waits, suspect, unsearched, begun, earlier, intent,
                   runVars>>
(* A start asks for the names in it: ESTALE, rule 5.                       *)
ListGone ==
    /\ Idle /\ "X" \in unsearched
    /\ unsearched' = unsearched \ {"X"}
    /\ earlier' = (earlier /\ unsearched' # {})
    /\ Renote(mine, unsearched')
    /\ UNCHANGED <<serverVars, holderVars, kernelVars, pc, cur, mine, prior,
                   waits, suspect, begun, intent, db, disk, runVars>>
OverFails ==
    /\ pc \in {"over", "over_moved"} /\ pc' = "idle"
    /\ UNCHANGED <<serverVars, holderVars, kernelVars, cur, mine, prior,
                   waits, suspect, unsearched, marks, db, disk, runVars>>
Rmdir ==
    /\ InRmdir
    /\ ClientsInD = {} =>
          \A e \in HiddenInD :
              Stays(e) \/ ((~Free(e) \/ HasMoved) /\ ~CanMove(e))
    /\ late \cap ClientsInD = {} \/ pc \in {"over", "over_moved"}
    /\ IF HiddenInD \cup ClientsInD = {}
       THEN /\ dir' = IF dir = "there" THEN "parent" ELSE "gone"
            /\ moved' = {}
            /\ suspect' = Raised(suspect) /\ unsearched' = Raised(unsearched)
            /\ noted' = RaisedNotes(noted) /\ synced' = RaisedNotes(synced)
            /\ before' = RaisedNotes(before)
            /\ db' = [db EXCEPT !.listed = @ /\ ~blind /\ ~ParentUnread]
            /\ disk' = [disk EXCEPT !.listed = @ /\ ~blind /\ ~ParentUnread]
            /\ pc' = "rmdir_done"
            /\ kdir' = "none"
            /\ UNCHANGED lied
       ELSE /\ UNCHANGED <<dir, moved, suspect, unsearched, noted, synced,
                           before, db, disk, kdir>>
            /\ pc' = "idle"
            /\ lied' = CASE ClientsInD # {} ->
                              IF HasMoved THEN "yes"
                              ELSE IF \/ pc = "rmdir_held" \/ ByRemoved
                                      \/ (late \cup reading) \cap ClientsInD
                                            # {}
                              THEN lied
                              ELSE IF /\ lied # "yes"
                                      /\ \E u \in Users :
                                            /\ ust[u] \in {"map", "dead"}
                                            /\ uat[u] \in ClientsInD
                                            /\ name[by[u]] \notin Served
                              THEN "mapped" ELSE "yes"
                         [] OTHER ->
                              IF ByRemoved /\ ~BugNotMoved THEN lied
                              ELSE IF Refusals # {} /\ lied # "yes"
                              THEN "refused" ELSE "yes"
    /\ mtime' = IF HiddenInD \cup ClientsInD = {} THEN "own" ELSE mtime
    /\ UNCHANGED <<name, late, reading, asked, old, holderVars, kfile,
                   cur, mine, prior, waits, begun, earlier, intent,
                   downs, excused, off, set, ghostVars>>

(* A GETATTR of D: from the row; else read, and recorded.                  *)
GetattrDir ==
    /\ Ready /\ dir # "gone" /\ mtime # "owed"
    /\ IF db.attr # "unknown"
       THEN kdir' = db.attr /\ UNCHANGED <<db, disk>>
       ELSE IF DirKept
       THEN kdir' = "good" /\ Commit([db EXCEPT !.attr = "good"], FALSE)
       ELSE kdir' = "none" /\ UNCHANGED <<db, disk>>
    /\ UNCHANGED <<serverVars, holderVars, kfile, pc, cur, mine, prior,
                   waits, suspect, unsearched, marks, runVars>>

(* A program sets D's times.                                               *)
SetTimes ==
    /\ SetsTimes /\ ReadyToChange /\ dir # "gone"
    /\ set' = CASE ending -> "race"
                [] ByRemoved -> IF DeadUser THEN "dead" ELSE "held"
                [] OTHER -> "set"
    /\ mtime' = "own"
    /\ Commit([db EXCEPT !.attr = IF DirKept THEN "good" ELSE "unknown"],
              FALSE)
    /\ kdir' = "none"
    /\ UNCHANGED <<serverVars, holderVars, kfile, pc, cur, mine, prior,
                   waits, suspect, unsearched, marks, downs, excused, off,
                   lied, ghostVars>>

(* A LOOKUP and a GETATTR of file 1 by a name it still has. If the row is  *)
(* unknown and the handle says ESTALE, dcfs asks for the name              *)
(* (ForgetIfGone): the name gives the file, under a new handle, which is   *)
(* not modelled as a new row (README.md). The program is told no count of  *)
(* a hidden name; one of the client's it may be told of, as on NFS. Or an  *)
(* fstat of a file with no name left, of which nothing is recorded.        *)
GetattrFile ==
    /\ Ready /\ dir # "gone"
    /\ Served1 \/ \E u \in Users : ust[u] \in {"path", "open"}
    /\ \E n \in Reads :
          LET read == n - Cardinality(ByHidden)
              told == IF db.file = "good" \/ db.count < read
                      THEN db.count ELSE read
          IN /\ misled' = \/ misled
                          \/ /\ Sighted
                             /\ \/ told # Shown1 /\ db.count # Doubted
                                \/ told < Shown1
                                \/ told > Shown1 + Cardinality(Clients)
                                          + IF old THEN 1 ELSE 0
             /\ IF db.file # "unknown" \/ ~Served1
                THEN UNCHANGED <<db, disk, asked, old>>
                ELSE Commit(FileRead(db, n), FALSE) /\ Asking(Forced)
    /\ kfile' = CASE db'.file \in {"unknown", "retired"} -> "none"
                  [] db'.file = "good" /\ db'.count # Shown1 -> "stale"
                  [] OTHER -> db'.file
    /\ known' = TRUE /\ used' = used
    /\ UNCHANGED <<name, late, reading, dir, moved, ust, uat, by,
                   ending, serving, held, kdir, pc, cur, mine, prior, waits,
                   suspect, unsearched, marks, downs, excused, off, set, mtime,
                   lied, plain, aged, raised, blind, connected>>

(* A listing, a program's or the start's: rules 8, 10, 12 and 13. The bugs *)
(* of rule 12 are in it. (Only D's is recorded here.)                      *)
List(x) ==
    x # "X" /\
    LET found == {e \in Entries \ mine :
                    /\ Where(e) = x
                    /\ name[e] \in {"hidden"} \cup
                                     (IF BugOldListing THEN {"copy"} ELSE {})
                                     \cup
                                     IF BugByNumber THEN {"reused"} ELSE {}}
        clients == {e \in Entries1 : /\ Where(e) = x
                                     /\ name[e] \in {"client", "nfs"}}
        doubt == /\ clients # {}
                 /\ \/ x \in suspect
                    \/ x \in unsearched /\ earlier
                    \/ db.doubts /\ ~db.listed
                 /\ ~BugRecordsClients
        names == Content(name)
                 \cup (IF doubt THEN {}
                       ELSE {<<1, name[e]>> : e \in clients})
                 \cup (IF BugRecordsHidden
                       THEN {<<1, "hidden">> : e \in HiddenInD} ELSE {})
        file == IF (\E e \in found : File(e) = 1) /\ ~BugLeftoverCounted
                THEN [FileUnknown(db) EXCEPT !.count = Doubted] ELSE db
        killed == /\ (x \in unsearched \cap noted) \/ BugLeftoverAtOnce
                  /\ ~BugLeftoverKept
        mark == (found # {} \/ doubt) /\ ~BugLeftoverUnmarked
    IN /\ Ready \/ (Idle /\ x \in unsearched)
       /\ dir # "gone"
       /\ \/ x = "D" /\ db.list = Unknown
          \/ x \in unsearched \cup (suspect \ {"D"})
       /\ Commit([file EXCEPT !.list = IF x = "D" /\ ~doubt THEN names ELSE @,
                              !.listed = @ \/ (x = "D" /\ ~doubt),
                              !.dirty = @ \/ mark], mark)
       /\ mine' = mine \cup found
       /\ waits' = waits \cup (IF killed THEN {} ELSE found)
       /\ prior' = prior \cup (IF killed THEN found ELSE {})
       /\ suspect' = IF doubt THEN suspect \cup {x} ELSE suspect \ {x}
       /\ unsearched' = unsearched \ {x}
       /\ kdir' = "none" /\ kfile' = "none"
       /\ earlier' = (earlier /\ unsearched' # {})
       /\ Renote(mine', unsearched')
       /\ UNCHANGED <<serverVars, holderVars, begun, intent, pc, cur,
                      runVars>>
RemoveUnfit(e) ==
    /\ BugRemovesUnfit /\ Ready /\ Shows(name, e)
    /\ ServerNames([name EXCEPT ![e] = "none"])
    /\ UNCHANGED <<late, reading, dir, moved, asked, old, holderVars,
                   pc, cur, mine, prior, waits, suspect, unsearched, marks,
                   runVars>>

-----------------------------------------------------------------------------
(* The programs, and the descriptors dcfs has for them.                    *)

(* A program's file and dcfs's descriptor for the opens are on one dentry: *)
(* the kernel opens the backing file by the path of the registered one     *)
(* (fs/fuse/passthrough.c:fuse_passthrough_open), and one descriptor       *)
(* serves all opens of a file (BackingFile).                               *)
OpenOn(u, n, places) ==
    \E d \in (IF serving = Nowhere THEN places ELSE {serving}) :
        /\ HoldersBy([ust EXCEPT ![u] = "open"], [by EXCEPT ![u] = n],
                     [uat EXCEPT ![u] = d], d, held)
        /\ used' = used \cup {d}

(* A program takes an O_PATH descriptor of file 1 or opens it by a name.   *)
(* dcfs opens the backing file by one of its names, any (rule 1): it is    *)
(* not told by which name the program did.                                 *)
Open(u) ==
    /\ Ready /\ dir # "gone" /\ ust[u] = "none"
    /\ \E n \in ByName :
          \/ /\ PathUsers
             /\ HoldersBy([ust EXCEPT ![u] = "path"], [by EXCEPT ![u] = n],
                          uat, serving, held)
             /\ used' = used
          \/ OpenOn(u, n, IF BugOpenByHandle THEN ByHandle ELSE ByName)
    /\ known' = TRUE
    /\ UNCHANGED <<name, dir, moved, asked, old, ending, kernelVars,
                   dcfsVars, runVars, connected>>

(* It opens what its O_PATH descriptor is on, which may have no name left  *)
(* but the hidden one.                                                     *)
Reopens == CASE db.file = "retired" -> held
             [] db.file # "retired" /\ BugOpenByHandle -> ByHandle
             [] OTHER -> ByName \cup ByHidden
Reopen(u) ==
    /\ Ready /\ ust[u] = "path"
    /\ OpenOn(u, by[u], Reopens)
    /\ UNCHANGED <<name, dir, moved, asked, old, known, ending,
                   kernelVars, dcfsVars, runVars, connected>>

(* A mapping of a passthrough file outlives the descriptor and its RELEASE *)
(* (fs/backing-file.c:backing_file_mmap gives the mapping the backing      *)
(* file). Without passthrough it keeps the file open. (A file that was     *)
(* closed, and which the kernel has not let go of yet, is one too.)        *)
CloseButMapped(u) ==
    /\ Passthrough /\ ust[u] = "open"
    /\ Holders([ust EXCEPT ![u] = "map"], uat, serving, held)
    /\ UNCHANGED <<name, dir, moved, asked, old, known, used, ending,
                   kernelVars, dcfsVars, runVars, connected>>

EndUse(u) ==
    /\ ust[u] # "none"
    /\ Holders([ust EXCEPT ![u] = "none"], [uat EXCEPT ![u] = Nowhere],
               serving, held)
    /\ UNCHANGED <<name, dir, moved, asked, old, known, used, ending,
                   kernelVars, dcfsVars, runVars, connected>>

(* The last RELEASE is served. A written file keeps a descriptor until its *)
(* FORGET (HoldUntilForget), and so does one that was removed, whose row   *)
(* goes (rule 11): the descriptor of the opens, or, if that is on a name   *)
(* of the client's, none or one on a hidden name (rule 2).                 *)
Release ==
    /\ Idle /\ serving # Nowhere /\ ~OpenUser
    /\ LET ours == serving \notin Clients \/ BugKeepsOwn
           keep == IF ours THEN {serving} ELSE ByHidden
       IN \/ /\ db.count > 0 \/ keep = {}
             /\ Holders(ust, uat, Nowhere, held)
          \/ \E e \in keep : Holders(ust, uat, Nowhere, held \cup {e})
    /\ Commit(IF BugRowsLeft THEN db ELSE Retired(db, Nowhere), FALSE)
    /\ UNCHANGED <<name, dir, moved, asked, old, known, used, ending,
                   kernelVars, pc, cur, mine, prior, waits, suspect,
                   unsearched, marks, runVars, connected>>

(* The kernel's FORGET: no program of this mount uses the file. A backing  *)
(* file keeps the inode until it has let go of its own dentry              *)
(* (fs/file_table.c:__fput, backing_file_free's path_put).                 *)
Forget ==
    /\ Idle /\ known /\ ~LiveUser /\ Ordered
    /\ Served1 \/ ~ending
    /\ known' = FALSE /\ used' = {}
    /\ Holders(ust, uat, serving, {})
    /\ UNCHANGED <<name, dir, moved, asked, old, ending, kernelVars,
                   dcfsVars, runVars, connected>>

(* The client's REMOVE of its own name arrives.                            *)
LateRemove(e) ==
    /\ e \in late
    /\ late' = late \ {e}
    /\ ServerNames([name EXCEPT ![e] = "none"])
    /\ old' = (old \/ asked) /\ asked' = FALSE
    /\ UNCHANGED <<reading, dir, moved, holderVars, pc, cur, mine,
                   prior, waits, suspect, unsearched, marks, runVars>>

(* A READ or a WRITE of the client's ends, and lets go of its dentry.      *)
ReadEnds(e) ==
    /\ e \in reading /\ reading' = reading \ {e}
    /\ late' = late \cup (({e} \cap Clients)
                            \ HeldBy(ust, uat, serving, held))
    /\ UNCHANGED <<name, dir, moved, asked, old, holderVars,
                   kernelVars, dcfsVars, runVars>>

(* The dead mount is unmounted wherever it was, and no program is left.    *)
Unmounted ==
    /\ connected /\ ~DeadUser /\ connected' = FALSE
    /\ UNCHANGED <<serverVars, ust, uat, by, known, used, ending, serving,
                   held, kernelVars, dcfsVars, runVars>>

-----------------------------------------------------------------------------
(* Down and up.                                                            *)

Stopped ==
    /\ downs < MaxDowns /\ downs' = downs + 1
    /\ cur' = Target
    /\ mine' = {} /\ prior' = {} /\ waits' = {}
    /\ suspect' = {} /\ unsearched' = {}
    /\ known' = FALSE /\ used' = {} /\ ending' = FALSE
    /\ kdir' = "none" /\ kfile' = "none"
    /\ earlier' = FALSE
    /\ UNCHANGED <<excused, lied, misled, plain>>

(* A stop or a crash of dcfs: its descriptors close; the passthrough files *)
(* and the mappings of its programs live on, on a mount that is dead.      *)
Lives(u) == \/ ust[u] \in {"map", "dead"}
            \/ ust[u] = "open" /\ Passthrough
DcfsEnds ==
    Holders([u \in Users |-> IF Lives(u) THEN "dead" ELSE "none"],
            [u \in Users |-> IF Lives(u) THEN uat[u] ELSE Nowhere],
            Nowhere, {})
Crash ==
    /\ ~Down
    /\ Stopped /\ pc' = "down"
    /\ DcfsEnds /\ connected' = (connected \/ MountStays)
    /\ mtime' = CutOff
    /\ UNCHANGED <<begun, noted, synced, before, intent, name, dir,
                   moved, asked, old, db, disk, off, set, aged, raised,
                   blind>>
(* A stop on purpose. The hidden names go, but for those that wait, or if a *)
(* program of this mount lives on: a later run has them in the notes.     *)
Stop ==
    /\ Ready /\ downs < MaxDowns
    /\ pc' = "stopping" /\ known' = FALSE /\ used' = {}
    /\ ending' = FALSE
    /\ DcfsEnds
    /\ \E stays \in {TRUE, (\E u \in Users : ust'[u] = "dead")} :
          connected' = (connected \/ (MountStays /\ stays))
    /\ UNCHANGED <<name, dir, moved, asked, old, kernelVars, cur,
                   mine, prior, waits, suspect, unsearched, marks, db, disk,
                   runVars>>
AtStop == {e \in Reapable : ~Connected \/ BugStopRemoves}
ReapAtStop(e) == pc = "stopping" /\ e \in AtStop /\ Reap(e)
Stopping ==
    /\ pc = "stopping"
    /\ AtStop = {} \/ Refusals # {}
    /\ mtime # "owed"
    /\ Stopped /\ pc' = "stopped"
    \* The next start looks for names of the client's after a stop as well
    \* (FindNamesOfEarlierRuns, HiddenNameNotes::Before::on_this_boot).
    /\ begun' = ~BugStopTrusted
    /\ UNCHANGED <<name, late, reading, dir, moved, asked, old, ust,
                   uat, by, serving, held, noted, synced, before, intent,
                   db, disk, off, set, mtime, aged, raised, blind, connected>>

(* What a start makes of a row that is dirty.                              *)
Recovered(d) ==
    IF ~d.dirty THEN d
    ELSE [Marked(d) EXCEPT !.count = IF BugCountKept THEN @ ELSE Doubted]

(* These names are files like any other from now on.                       *)
Become(form, now) ==
    /\ name' = [e \in Entries |-> IF name[e] = form THEN now ELSE name[e]]
    /\ off' = off \ {e \in Entries : name[e] = form}

(* Another mount of the export, while dcfs is down: file 2's hidden name   *)
(* goes, and a copy of the file has it, which is a user's. (dcfs does not  *)
(* see that, so a start that took the rows as they are would tell what was *)
(* before it: no other client changes the export. What is asked here is    *)
(* whether a start that recovers leaves the copy.)                         *)
Copy ==
    /\ Copies /\ Down /\ name[Source] = "hidden"
    /\ pc' = "down"
    /\ \E new \in {"copy", "reused"} :
          ServerNames([name EXCEPT ![Source] = new])
    /\ off' = off \ {Source} /\ aged' = aged \ {Source}
    /\ UNCHANGED <<late, reading, dir, moved, asked, old, holderVars,
                   cur, mine, prior, waits, suspect, unsearched, marks,
                   downs, excused, set, mtime, lied, misled, plain, raised,
                   blind>>

(* A replacement left the hidden name of rule 4's link in a directory that *)
(* dcfs could not note: a cache made later does not know of it.            *)
Unnoted == /\ "note" \in Refusals /\ name[Extra] = "hidden"
           /\ Where(Extra) \notin noted \cup before
(* The client machine loses its power: every holder and every REMOVE not   *)
(* yet carried out goes, and the client's names stay for ever. The server  *)
(* has made every change it answered durable (a `sync` export). No time of *)
(* the directory's moves for a name that is only seen from now on.         *)
PowerLoss ==
    /\ Stopped /\ pc' = "down"
    /\ ust' = [u \in Users |-> "none"]
    /\ uat' = [u \in Users |-> Nowhere] /\ by' = uat'
    /\ serving' = Nowhere /\ held' = {}
    /\ late' = {} /\ reading' = {} /\ connected' = FALSE
    /\ asked' = FALSE /\ old' = FALSE
    /\ Become("client", "nfs")
    /\ begun' = FALSE
    /\ noted' = {} /\ synced' = {} 
    /\ intent' = IF intent = "no" THEN "no" ELSE "yes"
    /\ \E left \in {noted, synced} : before' = before \cup left
    /\ aged' = aged \cup {e \in Entries : name[e] = "hidden"}
    /\ raised' = raised
    /\ blind' = \/ blind \/ Unnoted
                \* A note that was not synced may go, of a name whose own
                \* note was refused.
                \/ /\ "note" \in Refusals
                   /\ name[Extra] = "hidden" /\ Where(Extra) \notin before'
    /\ set' = IF set \in {"held", "dead"} THEN "set" ELSE set
    /\ mtime' = CutOff
    /\ db' = [disk EXCEPT !.doubts = FALSE] /\ disk' = db'
    /\ UNCHANGED <<dir, moved>>

(* A start makes what is dirty unknown, which is read when somebody asks,  *)
(* as it could be at once, and deletes the row of a file with no link      *)
(* left. The deleted cache knows nothing. Without the key the hidden names *)
(* of the run before are files like any other. (The directory's times did  *)
(* not move for that.)                                                     *)
\* After an orderly stop on the same boot, with no dead mount left, the rows are
\* taken as they are, the dirty ones too (dcfs_steps.tla, StartTrusts).
Carries == pc = "stopped" /\ ~connected
Start ==
    /\ Down
    /\ \E empty \in IF CacheDeleted THEN BOOLEAN ELSE {FALSE},
          lost \in IF KeyLost THEN BOOLEAN ELSE {FALSE} :
         /\ lost => empty
         /\ LET new(d) == Retired(IF Carries THEN d ELSE Recovered(d),
                                  Nowhere)
                seen == IF empty THEN ~BugNotDoubted ELSE begun
                kept(notes) == IF lost THEN {} ELSE notes
                made == [attr |-> "unknown", file |-> "unknown",
                         count |-> Doubted, list |-> Unknown, dirty |-> FALSE,
                         listed |-> FALSE, doubts |-> seen]
            IN /\ IF lost THEN Become("hidden", "left") /\ aged' = {}
                  ELSE /\ off' = {e \in off : ~Shows(name, e)}
                       /\ UNCHANGED <<name, aged>>
               /\ IF empty THEN Commit(made, TRUE)
                  ELSE db' = new(db) /\ disk' = new(disk)
               /\ noted' = kept(noted) /\ synced' = kept(synced)
               /\ before' = kept(before)
               /\ intent' = CASE lost -> "no"
                              [] ~lost /\ intent = "yes" /\ (There
                                    \/ name[Target] # "hidden") -> Cleared
                              [] OTHER -> intent
               /\ pc' = IF intent' = "yes" THEN "finish" ELSE "idle"
               /\ unsearched' =
                      (IF BugNotedOnce /\ ~empty THEN {}
                       ELSE kept(noted) \cup IF BugOldNotes THEN {}
                                             ELSE kept(before))
                      \cup IF db.dirty /\ ~empty
                           THEN {Where(e) : e \in Entries} \cup {"D"} ELSE {}
               /\ earlier' = (seen /\ unsearched' # {})
               /\ blind' = (blind \/ (empty /\ Unnoted))
    /\ begun' = TRUE /\ excused' = Excusing
    /\ UNCHANGED <<late, reading, dir, moved, asked, old, holderVars,
                   kernelVars, cur, mine, prior, waits, suspect, downs,
                   set, mtime, lied, misled, plain, raised>>

(* The start brings "b" back where a replacement was cut off after rule    *)
(* 4's rename of it, and so does dcfs later, if it could not then: it asks *)
(* for "b" first. If the server refuses, dcfs serves D without "b", and    *)
(* tries again before a request that changes D. The row may have gone      *)
(* meanwhile: what is recorded is doubted, as a start does, and that is    *)
(* durable before the server is asked. D's modification time is dcfs's own *)
(* then, and a start does not know what it was.                            *)
Restoring == pc = "finish" \/ (Idle /\ Ordered /\ intent = "yes")
Restore ==
    /\ Restoring /\ pc' = "idle"
    /\ \/ /\ ~There \/ BugRestoreUnasked
          /\ name' = [e \in Entries |->
                         CASE e = Target -> "b"
                           [] e # Target /\ name[e] = "b" -> "none"
                           [] OTHER -> name[e]]
          /\ db' = [Marked(db) EXCEPT !.file = "unknown", !.count = Doubted]
          /\ disk' = db'
          /\ kdir' = "none" /\ kfile' = "none"
          /\ off' = off \ {Target}
          /\ set' = IF set = "set" THEN "moved" ELSE set
          /\ mtime' = IF SetsTimes /\ pc = "finish" THEN "cut" ELSE Moves
          /\ \/ mine' = mine \ {Target} /\ intent' = Cleared
             \/ Refusals # {} /\ UNCHANGED <<mine, intent>>
       \/ /\ There /\ ~BugRestoreUnasked
          /\ mine' = Known
          /\ intent' = Cleared
          /\ UNCHANGED <<name, db, disk, kdir, kfile, off, set, mtime>>
       \/ /\ pc = "finish" /\ Refusals # {}
          /\ intent' = IF BugRestoreDropped THEN Cleared ELSE intent
          /\ UNCHANGED <<name, db, disk, kdir, kfile, mine, off, set, mtime>>
    /\ prior' = prior \cap mine' /\ waits' = waits \cap mine'
    /\ Renote(mine', unsearched)
    /\ aged' = IF name'[Target] = "b" THEN aged \ {Target} ELSE aged
    /\ UNCHANGED <<late, reading, dir, moved, asked, old, holderVars,
                   cur, suspect, unsearched, begun, earlier, downs,
                   excused, lied, misled, plain, raised, blind>>

(* The database's write-back: any commit may reach the disk at any time,   *)
(* and only the durable ones must.                                         *)
Flush ==
    /\ disk # db /\ disk' = db
    /\ UNCHANGED <<serverVars, holderVars, kernelVars, pc, cur, mine, prior,
                   waits, suspect, unsearched, marks, db, runVars>>

(* A sync point: the server holds every change, so nothing is dirty, but   *)
(* for rule 8. It reads only what dcfs knows.                              *)
SyncPoint ==
    /\ Idle /\ db.dirty
    /\ mine = {} \/ BugMarkCleared
    /\ suspect = {} \/ BugSuspectCleared
    /\ unsearched = {} \/ BugNotSearched
    /\ Commit([db EXCEPT !.dirty = FALSE], TRUE)
    /\ UNCHANGED <<serverVars, holderVars, kernelVars, pc, cur, mine, prior,
                   waits, suspect, unsearched, marks, runVars>>

(* D is gone: a step that changes nothing, so that TLC reports every other *)
(* state without a next one.                                               *)
Over ==
    /\ Idle /\ dir = "gone"
    /\ UNCHANGED vars

-----------------------------------------------------------------------------
Next ==
    \/ \E e \in Entries :
          \/ BeginUnlink(e) \/ ReapNow(e) \/ ReapRefused(e) \/ ReapWaiting(e)
          \/ RmdirReap(e) \/ RmdirMove(e) \/ LateRemove(e) \/ ReadEnds(e)
          \/ RemoveUnfit(e) \/ ReapAtStop(e)
    \/ BeginReplace \/ Hold \/ Link \/ Hide \/ HideTarget \/ PutBack
    \/ Restore \/ Misheard \/ PlainUnlink
    \/ ReplaceSyscall
    \/ Fail \/ LookFails \/ Record \/ RecordFailure \/ Return
    \/ OverFails
    \/ BeginRmdir \/ Rmdir \/ RmdirRecord \/ ListGone
    \/ PutTimeBack \/ Unmounted \/ GetattrDir \/ SetTimes \/ GetattrFile
    \/ \E x \in Dirs : List(x)
    \/ \E u \in Users : Open(u) \/ Reopen(u) \/ CloseButMapped(u) \/ EndUse(u)
    \/ Release \/ Forget
    \/ Crash \/ PowerLoss \/ Copy \/ Stop \/ Stopping \/ Start
    \/ Flush \/ SyncPoint \/ Over

Spec == Init /\ [][Next]_vars

-----------------------------------------------------------------------------
(* The states that TLC takes for one in the configurations that are large  *)
(* without this (VIEW): they differ only in what no later step and no      *)
(* invariant reads, so the same can follow on them. No configuration that  *)
(* has a VIEW checks a temporal property. README.md, "What the large       *)
(* configurations leave out", has the proof that it is exact.              *)

(* No crash and no power loss can come any more, and no start: `downs` is  *)
(* spent, and only these three (Stopped, Start) read what is for the next  *)
(* run. They are PowerLoss's `disk`, `synced` and `before`, and Start's    *)
(* `begun`, `noted` and `before`.                                          *)
LastRun == downs = MaxDowns /\ ~Down

(* All that an invariant reads of `disk`: CountIsABound, LeftoverIsMarked. *)
Bound(d) == <<d.count, d.dirty, d.file = "retired">>
(* A row that the next thing to read is a start, which makes all of it     *)
(* unknown if it is dirty (Recovered), but for these. Until then the       *)
(* invariants of a row's values ask nothing (Runs), or read Bound. (After  *)
(* an orderly stop the start may take the rows as they are, Carries: then  *)
(* `db` is whole here. `disk` is read by a power loss alone, and the start *)
(* after that one recovers.)                                               *)
Row(d) == IF d.dirty /\ ~BugCountKept THEN <<Bound(d), d.listed, d.doubts>>
          ELSE <<d>>

View ==
    <<name, late, reading, dir, asked, old, ust, uat, by, known, ending,
      serving, held, connected, kernelVars, pc, cur, mine, waits, suspect,
      unsearched, downs, excused, off, set, mtime, lied, ghostVars,
      \* Where a name was that is gone: a start lists that directory.
      IF LastRun THEN {e \in moved : name[e] # "none"} ELSE moved,
      \* Used is asked of a name that is shown or hidden. One that is gone or
      \* the client's becomes neither again before a FORGET empties this.
      {e \in used : e # Nameless /\ name[e] \in Served \cup {"hidden"}},
      \* Free and RemovedIsGone read it with Connected, which only the end of
      \* a run makes true; and ReapWith reads it for `set`.
      IF LastRun /\ ~Connected /\ ~SetsTimes THEN {} ELSE prior,
      \* List reads `noted` of the directories that are yet to be listed.
      IF LastRun THEN <<earlier, intent, noted \cap unsearched>> ELSE marks,
      IF pc = "down" THEN Row(db) ELSE <<db>>,
      IF downs = MaxDowns THEN Bound(disk) ELSE Row(disk)>>

(* The programs are alike (every property is an invariant).                *)
UsersAlike == Permutations(Users)

-----------------------------------------------------------------------------
(* Properties. What is recorded, and what a stat is told, is asked for     *)
(* while dcfs runs.                                                        *)

(* Attributes recorded as known are what the server says now, and file 1's *)
(* link count is the names that dcfs shows.                                *)
DirAttrsTrue == (Runs /\ dir # "gone") => db.attr # "stale"
FileAttrsTrue ==
    (Runs /\ Served1) =>
        /\ db.file # "stale"
        /\ (db.file = "good" /\ Sighted) => db.count = Shown1

(* The row's count is never below the names that are left.                 *)
CountIsABound ==
    \A d \in {db, disk} : d.file = "retired" \/ d.count >= Count1

(* A row is deleted only when nobody can ask for it by a name any more,    *)
(* and dcfs has the file open for nobody but who opened it since, from the *)
(* descriptor of rule 1, and then it has a hidden name.                    *)
RetiredUnused ==
    db.file = "retired" => /\ ~Served1
                           /\ serving = Nowhere \/ ByHidden # {}
(* And then it is, unless its count is doubted, by a start or after a call *)
(* of which dcfs could not find out: gone_rows.tla has how that row goes.  *)
(* (One of such a call, once a sync point has cleared its mark, stays until*)
(* a start that recovers finds every listing complete, rule 3 there. It    *)
(* answers nobody.)                                                        *)
RowsGo ==
    (Idle /\ dir # "gone" /\ Shown1 = 0 /\ serving = Nowhere /\ Sighted
     /\ db.count # Doubted)
        => db.file = "retired"

(* What a crash or a power loss would make wrong is marked.                *)
LeftoverIsMarked ==
    mine # {} => db.dirty /\ disk.dirty

(* A name goes only if a program asked for that. (The two files, and what  *)
(* became a file like any other.)                                          *)
UsersFilesStay == \A e \in Entries \ off : Shows(name, e)

(* A listing recorded as complete names nothing that is not there, and     *)
(* everything that is, but for the hidden names and the client's.          *)
NoGhostName ==
    (Runs /\ dir # "gone" /\ db.list # Unknown)
        => db.list \subseteq Content(name)
NoMissingName ==
    (Runs /\ dir # "gone" /\ db.list # Unknown)
        => Content(name) \subseteq db.list

(* What the kernel serves from its own cache is as true, except while the  *)
(* request that changes it is under way.                                   *)
KernelTrue ==
    (Runs /\ ~InRequest) => /\ (dir # "gone" => kdir # "stale")
                            /\ (Served1 /\ Sighted) => kfile # "stale"

(* What a stat is told of the links is the names, and at the most those    *)
(* of the client's beside them.                                            *)
RepliesTrue == ~misled

(* The count after the cache was deleted: the limitation.                  *)
CountTrueAlways ==
    (Runs /\ Served1 /\ db.file = "good") => db.count = Shown1

(* A program that uses file 1 still has a file, and one that has it by an  *)
(* O_PATH descriptor can open it; but for a plain call that took its last  *)
(* name (the limitations full_disk and no_links).                          *)
UsedFileExists ==
    HasFile => \/ Exists1
               \/ plain /\ \A u \in Users : ust[u] \in {"none", "path"}
CanReopen ==
    (Idle /\ (\E u \in Users : ust[u] = "path") /\ ~plain)
        => Reopens # {}
NoPlainLoss == ~plain

(* rename(a, b) leaves "b" there at every moment, also after a crash or a  *)
(* power loss in the middle of it, as NFS does when no program holds the   *)
(* file it replaces.                                                       *)
ReplaceAtomic == (HasSource /\ excused = "no") => There
(* If dcfs has that file open by "b", it is there again before dcfs serves *)
(* another request.                                                        *)
ReplaceFinished ==
    (HasSource /\ excused \in {"hid", "ours"} /\ Ready)
        => There \/ (intent = "yes" /\ Refusals # {})
(* The file is not lost before another has taken its name.                 *)
KeptUntilReplaced ==
    (HasSource /\ excused \in {"hid", "ours"} /\ name[Source] = "a")
        => There \/ (intent = "yes" /\ name[Target] = "hidden")
(* A start brings back no name that a program has removed since.           *)
RestoresOwn == pc = "finish" => excused # "gone"
(* And at every moment, unless a program has the file by "b", where NFS    *)
(* has the gap too: two limitations. In the second it is the client that   *)
(* hides the file, and no start mends what a crash leaves.                 *)
ReplaceAtomicAlways == (HasSource /\ excused \in {"no", "ours"}) => There
ReplaceAtomicOther == (HasSource /\ excused = "other") => There

(* An rmdir fails only over names in D, or, as on NFS, while a program has *)
(* a file by a name that was removed from D. RmdirHonestAlways: also if    *)
(* the server refuses to move a hidden name to the parent (the limitation  *)
(* move_refused), and if a program that opened the file by another name    *)
(* has it mapped alone (mapped_other).                                     *)
RmdirHonest == lied # "yes"
RmdirHonestAlways == lied \notin {"yes", "refused"}
RmdirHonestMapped == lied # "mapped"

(* dcfs removes no hidden name on whose dentry something of this run has   *)
(* the file, and none of a file with another name while a program of a     *)
(* dead mount has it there: the client would keep it by a name of its own, *)
(* in D.                                                                   *)
HeldKept == lied # "torn"

(* D keeps the times that a program gave it until the next change that a   *)
(* program asks for, or, as on NFS, the end of a program that has a file   *)
(* by a name that was removed from D. (The client's own REMOVE of its own  *)
(* name, LateRemove, moves them at that end too, and is not looked at.)    *)
(* The others are of limitations: the times were set while an unlink had   *)
(* not returned (times_race); the program has the file by a name that was  *)
(* removed from another directory (other_times); D is the parent, to which *)
(* an rmdir moved the hidden name (parent_times); dcfs was killed, and a    *)
(* program of its mount lives on, which may have the removed file for all  *)
(* that the next run knows (killed_times).                                 *)
TimesStay == set # "moved"
TimesStayRace == set # "raced"
TimesStayOther == set # "other"
TimesStayParent == set # "parent"
TimesStayKilled == set # "killed"

(* D's modification time is that of the last change that a program made:   *)
(* rule 7. Until it is, the kernel has none of it, and dcfs does not stop. *)
(* (After a crash just then, or if the server does not answer, it is not:  *)
(* the limitation put_back_cut_off.) A REMOVE of the client's own moves it,*)
(* as on NFS.                                                              *)
MtimeStays ==
    mtime # "moved" /\
    (mtime = "owed" => Runs /\ "good" \notin {kdir, db.attr})
MtimeStaysCutOff == mtime # "cut"

(* A removed file that nobody has is gone, but for what a power loss left  *)
(* or a server refused, and what dcfs does not know any more without its   *)
(* key: rules 5 and 13.                                                    *)
RemovedIsGone ==
    (Ready /\ dir # "gone" /\ Refusals = {}) =>
        \A e \in Entries :
            /\ name[e] = "hidden" =>
                  \/ e \in aged \/ ending \/ (e \in prior /\ Connected)
                  \/ File(e) = 1 /\ (HasFile \/ serving # Nowhere \/ Served1)
            /\ name[e] = "left" => KeyLost

-----------------------------------------------------------------------------
(* Witnesses: each is violated by the state it is named for, so that the   *)
(* properties above are not kept by never getting there.                   *)

\* The server's count has a hidden name or a client's, and the row's not.
NoLowerCountReached ==
    ~(Idle /\ db.file = "good" /\ Served1 /\ db.count < AtServer)
\* A row is deleted while the file lives, for a program that has it by an
\* O_PATH descriptor.
NoRetiredAliveReached ==
    ~(db.file = "retired" /\ \E u \in Users : ust[u] = "path")
\* The client kept a name, the machine lost its power, and all is recorded
\* again with that name.
NoOldNameRecordedReached ==
    ~(Idle /\ suspect = {} /\ db.attr = "good" /\ <<1, "nfs">> \in db.list)
\* The client keeps a removed file for a program of a dead mount.
NoDeadKeptReached ==
    ~(\E u \in Users, e \in Entries1 :
          ust[u] = "dead" /\ uat[u] = e /\ name[e] = "client" /\ Idle)
\* A directory that was suspect is so no more, and what is recorded of it
\* is known.
NoSuspicionEndedReached ==
    ~(downs > 0 /\ Idle /\ DeadUser /\ suspect = {} /\ unsearched = {}
      /\ db.list # Unknown /\ db.attr = "good" /\ db.file = "good")
\* A leftover was found, and D is not removed: it waits.
NoLeftoverWaitsReached == ~(Idle /\ waits \cap HiddenInD # {})
\* One was left over, and the key was lost.
NoLeftReached == ~(Idle /\ \E e \in Entries1 : name[e] = "left")
\* An rmdir moved a hidden name, and D is gone while a program has the file.
NoMovedReached == ~(dir = "gone" /\ LiveUser /\ HiddenInD # {})
\* A hidden name waits for D's next change, and the file has another name.
NoLingersReached ==
    ~(Idle /\ ~HasFile /\ ~known /\ Served1 /\ mine \cap Entries1 # {})
\* A start brings back what a replacement had renamed away.
NoRestoredReached == pc # "finish"
=============================================================================
