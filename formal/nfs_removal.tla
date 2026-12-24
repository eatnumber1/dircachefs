\* SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
----------------------------- MODULE nfs_removal -----------------------------
(***************************************************************************)
(* Removing and replacing a file on an NFS backing (row F1628; question 4  *)
(* of docs/plan/notes/nfs-backing-recheck-2026-12-23.md). README.md ("The  *)
(* NFS removal model") explains it; this comment says what is in it.       *)
(*                                                                         *)
(* The kernel's NFS client changes a directory behind its caller. An       *)
(* unlink of a name whose dentry something else holds (a descriptor,       *)
(* O_PATH too, or a mapping) renames the file to .nfsXXXX in the same      *)
(* directory (Linux v6.18 fs/nfs/dir.c:nfs_unlink), a rename over such a   *)
(* name does the same to the file it replaces, in a request of its own    *)
(* before the rename's (nfs_rename), and when the last holder of the       *)
(* dentry goes the client sends a REMOVE of the .nfs name that nobody      *)
(* waits for (nfs_dentry_iput, fs/nfs/unlink.c:nfs_complete_unlink). A     *)
(* holder on ANOTHER dentry of the file, one an open by handle made with   *)
(* no name, does not count: the file is then really removed though it is   *)
(* open.                                                                   *)
(*                                                                         *)
(* One directory D that dcfs serves, with a file 1 at "b", perhaps a       *)
(* second name of it "c", and perhaps a file 2 at "a" that is renamed over *)
(* "b". An entry e is one name of a file at the server and the client's    *)
(* dentry of it: name[e] says where it is now.                             *)
(*                                                                         *)
(* Two schemes (Scheme):                                                   *)
(*  - "today": the code as it is on ext4, xfs and btrfs (RemoveChild,      *)
(*    Rename, HoldForRemoval): an O_PATH descriptor by handle around the   *)
(*    syscall, and the parent recorded right after it.                     *)
(*  - "close": the scheme to build. dcfs opens a backing file by one of    *)
(*    its names, so that it is on the dentry of that name; before a        *)
(*    removal or a replacement it closes each descriptor of the file that  *)
(*    serves no open; and from phase 1 the directory is marked as one that *)
(*    may hold a .nfs name (db.pend), until the client's count of its      *)
(*    silly renames shows that this syscall made none, or a listing shows  *)
(*    no .nfs name. While it is marked nothing of it is recorded.          *)
(*                                                                         *)
(* A handle that answers ESTALE proves nothing. On an export with          *)
(* subtree_check it names the directory it was read in, and a server that  *)
(* has dropped the file's dentry finds the file in no other                *)
(* (fs/exportfs/expfs.c:exportfs_decode_fh_raw); on any export the server  *)
(* says ESTALE too when it cannot read the inode                           *)
(* (fs/nfsd/nfsfh.c:nfsd_set_fh_dentry). `handle` is file 1's.             *)
(*                                                                         *)
(* Steps nobody waits for, each free to come at any moment or never: the   *)
(* client's REMOVE (LateRemove), a holder's end, a dead holder's end (a    *)
(* program of an earlier mount, or a file the kernel lets go of after the  *)
(* FORGET), a RELEASE's serving (but see ReleaseInOrder), a crash, a power *)
(* loss, the cache database's write-back (Flush). No step waits for a      *)
(* clock.                                                                  *)
(*                                                                         *)
(* Left out: a REMOVE of a client that has lost its power, carried out     *)
(* after the client is back (the note's M12); failures of the syscalls;    *)
(* an export that is changed by others; and what dcfs.tla has: requests    *)
(* that overlap, the fast path of phase 1, fills and their guards. dcfs    *)
(* serves one request at a time here, as it does.                          *)
(***************************************************************************)
EXTENDS Naturals, FiniteSets

CONSTANTS
    Scheme,        \* "today" or "close"
    Users,         \* programs that may use file 1
    HasSource,     \* file 2 is at "a", and may be renamed over "b"
    HasSecond,     \* file 1 has a second name, "c"
    MaxDowns,      \* bound on crashes and power losses
    PathUsers,     \* programs may hold file 1 by an O_PATH descriptor on
                   \* dcfs's mount, of which dcfs is not told
    Passthrough,   \* a program's open has a backing file of its own in the
                   \* kernel; FALSE: dcfs's descriptor is all it has
    ReleaseInOrder, \* a RELEASE is served before a request that began after
                   \* it. FALSE: it may be passed, as when more than
                   \* max_background requests are queued behind it
                   \* (fs/fuse/dev.c:flush_bg_queue)
    Preserves,     \* the server keeps an open file whose name is removed,
                   \* and says so in each OPEN: the client then removes the
                   \* name of a held file (NFS_INO_PRESERVE_UNLINKED;
                   \* knfsd never says so)
    Bugs           \* the rules left out: a subset of the names below

\* dcfs keeps the descriptors that serve no open.
BugKeepsOwn == "keeps_own" \in Bugs
\* dcfs closes the descriptor that serves an open too.
BugClosesServing == "closes_serving" \in Bugs
\* dcfs opens the backing file by handle.
BugOpenByHandle == "open_by_handle" \in Bugs
\* The mark goes in phase 3, whether the file is gone or not.
BugNoProof == "no_proof" \in Bugs
\* The mark goes in phase 3, and the file's row, if its handle answers
\* ESTALE.
BugStaleIsProof == "stale_is_proof" \in Bugs
\* The file's row goes if the count did not move, also while the file is
\* open.
BugCountRetires == "count_retires" \in Bugs
\* A count that could not be read is taken for one that did not move.
BugCountMissing == "count_missing" \in Bugs
\* The mark goes in phase 3 if dcfs has no descriptor left.
BugTrustsRelease == "trusts_release" \in Bugs
\* A start clears the mark.
BugMarkLost == "mark_lost" \in Bugs
\* The attributes of a marked directory go out with the usual timeout.
BugKernelCaches == "kernel_caches" \in Bugs
\* A listing records .nfs names.
BugRecordsSilly == "records_silly" \in Bugs

ASSUME /\ Scheme \in {"today", "close"}
       /\ MaxDowns \in Nat
       /\ {HasSource, HasSecond, PathUsers, Passthrough, ReleaseInOrder,
           Preserves} \subseteq BOOLEAN
       /\ Bugs \subseteq
            {"keeps_own", "closes_serving", "open_by_handle", "no_proof",
             "stale_is_proof", "count_retires", "count_missing",
             "trusts_release", "mark_lost", "kernel_caches", "records_silly"}

Close == Scheme = "close"

(* The entries: a name at the server, and the client's dentry of it.       *)
Target == 1    \* file 1 at "b"
Source == 2    \* file 2 at "a"
Second == 3    \* file 1 at "c"
Entries == {Target, Source, Second}
Entries1 == {Target, Second}      \* the entries of file 1

(* Where a holder of file 1 is: on an entry's dentry, on a dentry with no  *)
(* name (an open by handle with a cold dentry cache, fs/nfs/export.c:      *)
(* nfs_fh_to_dentry), or nowhere.                                          *)
Nameless == 4
Nowhere == 0
Places == Entries1 \cup {Nameless, Nowhere}

Names == {"a", "b", "c", "silly", "none"}
Unknown == {<<0, "unknown">>}   \* db.list: the listing is not known

VARIABLES
    (* The server and the kernel's NFS client.                             *)
    name,     \* name[e]: entry e's name; "silly": a .nfs name; "none":
              \* removed
    silly,    \* the dentries that the client will send a REMOVE for when
              \* their last holder goes (DCACHE_NFSFS_RENAMED)
    late,     \* the dentries whose REMOVE is on its way
    dir,      \* "there" or "gone" (rmdir)
    handle,   \* the handle that dcfs has of file 1: "home" (it was read in
              \* D), "moved" (read in another directory before the file was
              \* moved to D), "stale" (moved, and the server has forgotten
              \* the file's dentry)
    counted,  \* the client's count of silly renames has moved in the
              \* request being served (FALSE between requests)
    (* Holders of file 1.                                                  *)
    ust,      \* ust[u]: "none"; "path" (an O_PATH descriptor on dcfs's
              \* mount); "open"; "map" (a mapping whose descriptor is
              \* closed); "dead" (a file dcfs does not know of)
    uat,      \* uat[u]: the dentry u's backing file is on
    serving,  \* the dentry that dcfs's descriptor for the opens is on, with
              \* its registered backing id; until the last RELEASE is served
    held,     \* the dentries that dcfs's other descriptors are on
    kdir, kfile,  \* the attributes of D and of file 1 in the cache of the
              \* kernel above dcfs: "none", "good" or "stale"
    (* dcfs.                                                               *)
    pc,       \* the step of the request being served, "idle" or "down"
    cur,      \* the entry being removed or replaced
    marked,   \* D was marked when that request began
    db,       \* the cache database as of its last commit
    disk,     \* the commit of it that a power loss leaves
    (* The run's bound, and what the checks look at.                       *)
    downs,    \* crashes and power losses so far
    excused,  \* "b" may be missing: it was unlinked, or a program held the
              \* file that was replaced, where NFS itself has a gap
    lied      \* an rmdir failed over a file that only dcfs held

serverVars == <<name, silly, late, dir, handle, counted>>
holderVars == <<ust, uat, serving, held>>
kernelVars == <<kdir, kfile>>
dcfsVars == <<pc, cur, marked, db, disk>>
runVars == <<downs, excused, lied>>
vars == <<serverVars, holderVars, kernelVars, dcfsVars, runVars>>

Tri == {"unknown", "good", "stale"}
TriFile == Tri \cup {"retired"}    \* file 1's row is deleted
Live == {"path", "open", "map"}

Content(nm) == {<<e, nm[e]>> : e \in {x \in Entries : nm[x] # "none"}}
Silly == {e \in Entries : name[e] = "silly"}
Served1 == \E e \in Entries1 : name[e] \in {"b", "c"}
Named1 == \E e \in Entries1 : name[e] # "none"
LiveUser == \E u \in Users : ust[u] \in Live
OpenUser == \E u \in Users : ust[u] = "open"
(* File 1 is on the server: it has a name, or the server keeps it for an   *)
(* open one, this client's or a dead mount's.                              *)
Exists1 ==
    \/ Named1
    \/ Preserves /\ \/ serving # Nowhere
                    \/ \E u \in Users : ust[u] \in {"open", "map", "dead"}

TypeOK ==
    /\ name \in [Entries -> Names]
    /\ silly \subseteq Entries1 /\ late \subseteq Entries1
    /\ dir \in {"there", "gone"}
    /\ handle \in {"home", "moved", "stale"} /\ counted \in BOOLEAN
    /\ ust \in [Users -> {"none", "dead"} \cup Live]
    /\ uat \in [Users -> Places]
    /\ serving \in Places /\ held \subseteq Places \ {Nowhere}
    /\ {kdir, kfile} \subseteq {"none", "good", "stale"}
    /\ pc \in {"idle", "down", "u_hold", "u_syscall", "r_hold", "r_syscall",
               "r_syscall2", "record", "close"}
    /\ cur \in Entries1
    /\ {db.attr, disk.attr} \subseteq Tri
    /\ {db.file, disk.file} \subseteq TriFile
    /\ \A d \in {db, disk} : /\ d.list = Unknown
                                \/ d.list \subseteq Entries \X Names
                             /\ {d.pend, d.dirty} \subseteq BOOLEAN
    /\ downs \in 0..MaxDowns
    /\ {marked, excused, lied} \subseteq BOOLEAN

(* A row: D's attributes, file 1's, D's listing (the set of its entries,   *)
(* or Unknown), the mark that D may hold a .nfs name (pend), and whether a *)
(* power loss makes the row unknown (dirty; one bit for D and file 1,      *)
(* which every mutation here marks together).                              *)
Init ==
    /\ name = [e \in Entries |->
                 CASE e = Target -> "b"
                   [] e = Source /\ HasSource -> "a"
                   [] e = Second /\ HasSecond -> "c"
                   [] OTHER -> "none"]
    /\ silly = {} /\ late = {} /\ dir = "there"
    /\ handle \in {"home", "moved"} /\ counted = FALSE
    /\ ust = [u \in Users |-> "none"]
    /\ uat = [u \in Users |-> Nowhere]
    /\ serving = Nowhere /\ held = {}
    /\ kdir = "none" /\ kfile = "none"
    /\ pc = "idle" /\ cur = Target /\ marked = FALSE
    /\ db = [attr |-> "good", file |-> "good",
             list |-> Content(name), pend |-> FALSE, dirty |-> FALSE]
    /\ disk = db
    /\ downs = 0 /\ excused = FALSE /\ lied = FALSE

-----------------------------------------------------------------------------
(* The backing's changes and the cache.                                    *)

Aged(value, changed) ==
    IF changed /\ value = "good" THEN "stale" ELSE value

AgedDb(d, dirChanged, fileChanged) ==
    [d EXCEPT !.attr = Aged(@, dirChanged), !.file = Aged(@, fileChanged)]

(* The names become `nm`: whatever was read of D or of file 1 before is    *)
(* not true any more (D's times; the file's link count and change time).   *)
ServerNames(nm) ==
    LET dirChanged == nm # name
        fileChanged == \E e \in Entries1 : nm[e] # name[e]
    IN /\ name' = nm
       /\ db' = AgedDb(db, dirChanged, fileChanged)
       /\ disk' = AgedDb(disk, dirChanged, fileChanged)
       /\ kdir' = Aged(kdir, dirChanged)
       /\ kfile' = Aged(kfile, fileChanged)

Commit(new, durable) ==
    /\ db' = new
    /\ disk' = IF durable THEN new ELSE disk

Marked(d) == [d EXCEPT !.attr = "unknown", !.file = "unknown",
                       !.list = Unknown, !.dirty = TRUE]

(* What a read of file 1 by its handle says: the server's answer.          *)
SaysStale == handle = "stale" \/ ~Exists1

(* The dentries that something holds: a program's own file, an open's with *)
(* passthrough only, and dcfs's descriptors.                               *)
HeldBy(st, at, sv, h) ==
    {at[u] : u \in {x \in Users : \/ st[x] \in {"map", "dead"}
                                  \/ st[x] = "open" /\ Passthrough}}
        \cup {sv} \cup h
Busy(e) == e \in HeldBy(ust, uat, serving, held)
BusyByUser(e) == \E u \in Users : ust[u] # "none" /\ uat[u] = e

(* The holders become these: a silly-renamed dentry that has lost its last *)
(* one is gone, and its REMOVE is on its way.                              *)
Holders(st, at, sv, h) ==
    LET ended == silly \ HeldBy(st, at, sv, h)
    IN /\ ust' = st /\ uat' = at /\ serving' = sv /\ held' = h
       /\ silly' = silly \ ended
       /\ late' = late \cup ended

(* The dentries that an open by handle may find: one of the file's, or a   *)
(* new one with no name.                                                   *)
ByHandle == {e \in Entries1 \ late : name[e] # "none"} \cup {Nameless}
ByName == {e \in Entries1 : name[e] \in {"b", "c"}}

-----------------------------------------------------------------------------
(* Requests on D. A request's steps run with nothing else served.          *)

Idle == pc = "idle"
InRequest == pc \notin {"idle", "down"}

(* Every RELEASE of a program that has closed the file was served.         *)
Ordered == ReleaseInOrder => (serving = Nowhere \/ OpenUser)

Begin(e, step) ==
    /\ Commit([Marked(db) EXCEPT !.pend = @ \/ Close], TRUE)
    /\ pc' = step /\ cur' = e /\ marked' = db.pend
    /\ UNCHANGED <<serverVars, holderVars, kernelVars, downs, lied>>

BeginUnlink(e) ==
    /\ Idle /\ Ordered /\ dir = "there" /\ name[e] \in {"b", "c"}
    /\ Begin(e, "u_hold")
    /\ excused' = (excused \/ name[e] = "b")

(* rename(a, b).                                                           *)
BeginReplace ==
    /\ Idle /\ Ordered /\ dir = "there"
    /\ name[Source] = "a" /\ name[Target] = "b"
    /\ Begin(Target, "r_hold")
    /\ excused' = (excused \/ BusyByUser(Target))

(* Before the syscall: HoldForRemoval, by handle, today. "close": dcfs     *)
(* closes what serves no open, and knows the count of silly renames.       *)
Hold ==
    /\ pc \in {"u_hold", "r_hold"}
    /\ IF Close
       THEN Holders(ust, uat, IF BugClosesServing THEN Nowhere ELSE serving,
                    IF BugKeepsOwn THEN held ELSE {})
       ELSE \E d \in ByHandle : Holders(ust, uat, serving, held \cup {d})
    /\ pc' = IF pc = "u_hold" THEN "u_syscall" ELSE "r_syscall"
    /\ UNCHANGED <<name, dir, handle, counted, kernelVars, cur, marked, db,
                   disk, runVars>>

Moved == [name EXCEPT ![Source] = "b"]

(* unlinkat: a REMOVE, or a rename to a .nfs name if the dentry is held    *)
(* (fs/nfs/dir.c:nfs_unlink), which the client counts                      *)
(* (fs/nfs/unlink.c:nfs_sillyrename, NFSIOS_SILLYRENAME). A rename over a  *)
(* held file does not ask what the server preserves.                       *)
UnlinkSyscall(e) ==
    IF Busy(e) /\ ~(Preserves /\ pc = "u_syscall")
    THEN /\ ServerNames([name EXCEPT ![e] = "silly"])
         /\ silly' = silly \cup {e} /\ counted' = TRUE
    ELSE /\ ServerNames([name EXCEPT ![e] = "none"])
         /\ UNCHANGED <<silly, counted>>

(* fs/nfs/dir.c:nfs_rename: one RENAME; or, if the target's dentry has a   *)
(* holder, a silly rename of the target first and then the RENAME, so that *)
(* "b" is missing in between.                                              *)
Syscall ==
    /\ \/ /\ pc = "u_syscall"
          /\ UnlinkSyscall(cur)
          /\ pc' = "record"
       \/ /\ pc = "r_syscall" /\ Busy(cur)
          /\ UnlinkSyscall(cur)
          /\ pc' = "r_syscall2"
       \/ /\ pc = "r_syscall" /\ ~Busy(cur)
          /\ ServerNames([Moved EXCEPT ![cur] = "none"])
          /\ UNCHANGED <<silly, counted>>
          /\ pc' = "record"
    /\ UNCHANGED <<late, dir, handle, holderVars, cur, marked, runVars>>

Syscall2 ==
    /\ pc = "r_syscall2"
    /\ ServerNames(Moved)
    /\ pc' = "record"
    /\ UNCHANGED <<silly, late, dir, handle, counted, holderVars, cur, marked,
                   runVars>>

(* Phase 3 and the reply; the kernel drops what it had of D and the file   *)
(* (DropKernelAttrs). Today a removed name goes from the listing and the   *)
(* rest of it stays, so a .nfs name is not in it; a directory that was     *)
(* never listed as a whole stays so. "close": the count of silly renames,  *)
(* read after the syscall, says whether this one made a .nfs name. If it   *)
(* did not, or if it cannot be read (`readable`: any moment may be such a  *)
(* one), the mark stays. One that an earlier request left stays too: only  *)
(* a listing says that there is no other.                                  *)
NoSilly == {x \in Content(name) : x[2] # "silly"}
Proved(readable) ==
    \/ ~marked /\ readable /\ ~counted
    \/ BugCountMissing /\ ~marked /\ (~readable \/ ~counted)
    \/ BugStaleIsProof /\ ~marked /\ SaysStale
    \/ BugNoProof
    \/ BugTrustsRelease /\ serving = Nowhere

(* File 1's row in the end (ReadRemoval). Today it goes if the handle says *)
(* ESTALE. "close": it goes if no name of the file is left and dcfs has no *)
(* open of it. That is no proof that the file is gone, and none is needed: *)
(* a holder that dcfs does not know of never asks dcfs (README.md). With   *)
(* an open it stays, unknown.                                              *)
FileAfter ==
    IF Served1 THEN IF SaysStale THEN "unknown" ELSE "good"
    ELSE IF IF Close /\ ~BugStaleIsProof
            THEN serving = Nowhere \/ BugCountRetires
            ELSE SaysStale
    THEN "retired"
    ELSE "unknown"

Record ==
    /\ pc = "record"
    /\ \E readable \in BOOLEAN :
         IF Close /\ ~Proved(readable)
         THEN UNCHANGED <<db, disk>>
         ELSE \E list \in {NoSilly, Unknown} :
                  Commit([db EXCEPT !.attr = "good", !.list = list,
                                    !.pend = FALSE, !.file = FileAfter],
                         FALSE)
    /\ kdir' = "none" /\ kfile' = "none"
    /\ counted' = FALSE
    /\ pc' = IF Close THEN "idle" ELSE "close"
    /\ UNCHANGED <<name, silly, late, dir, handle, holderVars, cur, marked,
                   runVars>>

(* Today: the link count is still 1 or the statx says ESTALE, so the row   *)
(* is not retired (ReadRemoval), and the descriptor closes as the request  *)
(* ends.                                                                   *)
TodayClose ==
    /\ pc = "close"
    /\ Holders(ust, uat, serving, {})
    /\ pc' = "idle"
    /\ UNCHANGED <<name, dir, handle, counted, kernelVars, cur, marked, db,
                   disk, runVars>>

(* rmdir of D, once nothing in it is served (else ENOTEMPTY, rightly). The *)
(* client's rmdir waits for a REMOVE under way (rmdir_sem, fs/nfs/dir.c:   *)
(* nfs_rmdir).                                                             *)
Rmdir ==
    /\ Idle /\ Ordered /\ dir = "there"
    /\ \A e \in Entries : name[e] \in {"silly", "none"}
    /\ late \cap Silly = {}
    /\ IF Silly = {}
       THEN dir' = "gone" /\ UNCHANGED lied
       ELSE /\ UNCHANGED dir
            /\ lied' = (lied \/ (~LiveUser /\ \A e \in Silly :
                                   Busy(e) /\ ~BusyByUser(e)))
    /\ kdir' = "none"
    /\ UNCHANGED <<name, silly, late, handle, counted, holderVars, kfile,
                   dcfsVars, downs, excused>>

(* A GETATTR of D: from the row; else read, and recorded, with a timeout   *)
(* that never ends, unless D is marked.                                    *)
Unrecorded == Close /\ db.pend
GetattrDir ==
    /\ Idle /\ dir = "there"
    /\ IF db.attr # "unknown"
       THEN kdir' = db.attr /\ UNCHANGED <<db, disk>>
       ELSE IF Unrecorded
       THEN /\ kdir' = IF BugKernelCaches THEN "good" ELSE "none"
            /\ UNCHANGED <<db, disk>>
       ELSE kdir' = "good" /\ Commit([db EXCEPT !.attr = "good"], FALSE)
    /\ UNCHANGED <<serverVars, holderVars, kfile, pc, cur, marked, runVars>>

(* A GETATTR of file 1 by a name it still has. If the row is unknown and   *)
(* the handle says ESTALE, dcfs asks for the name (StaleOrUnreadable):     *)
(* the name gives the file, under a new handle, which is not modelled as a *)
(* new row (README.md).                                                    *)
GetattrFile ==
    /\ Idle /\ dir = "there" /\ Served1
    /\ IF db.file # "unknown"
       THEN kfile' = db.file /\ UNCHANGED <<db, disk>>
       ELSE IF Unrecorded
       THEN /\ kfile' = IF BugKernelCaches THEN "good" ELSE "none"
            /\ UNCHANGED <<db, disk>>
       ELSE kfile' = "good" /\ Commit([db EXCEPT !.file = "good"], FALSE)
    /\ UNCHANGED <<serverVars, holderVars, kdir, pc, cur, marked, runVars>>

(* A listing of D that is not known. "close": it shows a .nfs name, and    *)
(* records nothing then; one with none proves that D is settled, and that  *)
(* a file removed under the mark has no name left: its row goes too.       *)
List ==
    /\ Idle /\ dir = "there" /\ db.list = Unknown
    /\ IF Close /\ Silly # {} /\ ~BugRecordsSilly
       THEN Commit([Marked(db) EXCEPT !.pend = TRUE], FALSE)
       ELSE Commit([db EXCEPT
                      !.list = Content(name), !.pend = @ /\ Silly # {},
                      !.file = IF Close /\ db.pend /\ ~Served1
                                  /\ serving = Nowhere
                               THEN "retired" ELSE @], FALSE)
    /\ kdir' = "none" /\ kfile' = "none"
    /\ UNCHANGED <<serverVars, holderVars, pc, cur, marked, runVars>>

-----------------------------------------------------------------------------
(* The programs, and the descriptors dcfs has for them.                    *)

(* A program's file and dcfs's descriptor for the opens are on one dentry: *)
(* the kernel opens the backing file by the path of the registered one     *)
(* (fs/fuse/passthrough.c:fuse_passthrough_open), and one descriptor       *)
(* serves all opens of a file (BackingFile).                               *)
OpenOn(u, places) ==
    \E d \in (IF serving = Nowhere THEN places ELSE {serving}) :
        Holders([ust EXCEPT ![u] = "open"], [uat EXCEPT ![u] = d], d, held)

(* A program takes an O_PATH descriptor of file 1 or opens it by a name.   *)
(* dcfs opens the backing file by handle (OpenNode); "close": by one of    *)
(* its names, any.                                                         *)
Open(u) ==
    /\ Idle /\ dir = "there" /\ Served1 /\ ust[u] = "none"
    /\ \/ /\ PathUsers
          /\ Holders([ust EXCEPT ![u] = "path"], uat, serving, held)
       \/ OpenOn(u, IF Close /\ ~BugOpenByHandle THEN ByName ELSE ByHandle)
    /\ UNCHANGED <<name, dir, handle, counted, kernelVars, dcfsVars, runVars>>

(* It opens what its O_PATH descriptor is on, which may have no name left. *)
Reopen(u) ==
    /\ Idle /\ ust[u] = "path" /\ Exists1
    /\ OpenOn(u, ByHandle)
    /\ UNCHANGED <<name, dir, handle, counted, kernelVars, dcfsVars, runVars>>

(* A mapping of a passthrough file outlives the descriptor and its RELEASE *)
(* (fs/backing-file.c:backing_file_mmap gives the mapping the backing      *)
(* file). Without passthrough it keeps the file open.                      *)
CloseButMapped(u) ==
    /\ Passthrough /\ ust[u] = "open"
    /\ Holders([ust EXCEPT ![u] = "map"], uat, serving, held)
    /\ UNCHANGED <<name, dir, handle, counted, kernelVars, dcfsVars, runVars>>

(* The use ends; or the program's part of it does and the kernel lets the  *)
(* backing file go some time after it ("dead").                            *)
EndUse(u) ==
    /\ ust[u] # "none"
    /\ \/ Holders([ust EXCEPT ![u] = "none"], [uat EXCEPT ![u] = Nowhere],
                  serving, held)
       \/ /\ \/ ust[u] = "map"
             \/ ust[u] = "open" /\ Passthrough
          /\ Holders([ust EXCEPT ![u] = "dead"], uat, serving, held)
    /\ UNCHANGED <<name, dir, handle, counted, kernelVars, dcfsVars, runVars>>

(* The last RELEASE is served. A written file keeps a descriptor until its *)
(* FORGET (HoldUntilForget); "close": not one that was removed.            *)
Release ==
    /\ Idle /\ serving # Nowhere /\ ~OpenUser
    /\ \/ Holders(ust, uat, Nowhere, held)
       \/ /\ ~Close \/ BugKeepsOwn \/ serving \in ByName
          /\ Holders(ust, uat, Nowhere, held \cup {serving})
    /\ UNCHANGED <<name, dir, handle, counted, kernelVars, dcfsVars, runVars>>

(* The last FORGET.                                                        *)
Forget ==
    /\ Idle /\ held # {}
    /\ Holders(ust, uat, serving, {})
    /\ UNCHANGED <<name, dir, handle, counted, kernelVars, dcfsVars, runVars>>

(* The server drops what it has cached of file 1 (a restart, or memory     *)
(* pressure): a handle read in another directory finds the file no more.   *)
ServerForgets ==
    /\ handle = "moved" /\ handle' = "stale"
    /\ UNCHANGED <<name, silly, late, dir, counted, holderVars, kernelVars,
                   dcfsVars, runVars>>

(* The client's REMOVE of a .nfs name arrives.                             *)
LateRemove(e) ==
    /\ e \in late
    /\ late' = late \ {e}
    /\ ServerNames([name EXCEPT ![e] = "none"])
    /\ UNCHANGED <<silly, dir, handle, counted, holderVars, pc, cur, marked,
                   runVars>>

-----------------------------------------------------------------------------
(* Down and up.                                                            *)

Stopped ==
    /\ downs < MaxDowns /\ downs' = downs + 1
    /\ pc' = "down" /\ marked' = FALSE /\ counted' = FALSE
    /\ kdir' = "none" /\ kfile' = "none"
    /\ UNCHANGED <<cur, excused, lied>>

(* A stop or a crash of dcfs: its descriptors close; the passthrough files *)
(* and the mappings of its programs live on, on a mount that is dead.      *)
Crash ==
    /\ pc # "down"
    /\ Stopped
    /\ LET lives(u) == \/ ust[u] \in {"map", "dead"}
                       \/ ust[u] = "open" /\ Passthrough
       IN Holders([u \in Users |-> IF lives(u) THEN "dead" ELSE "none"],
                  [u \in Users |-> IF lives(u) THEN uat[u] ELSE Nowhere],
                  Nowhere, {})
    /\ UNCHANGED <<name, dir, handle, db, disk>>

Recovered(d) == IF d.dirty THEN Marked(d) ELSE d

(* The client machine loses its power: every holder and every REMOVE not   *)
(* yet carried out goes, and .nfs names stay for ever. The server has made *)
(* every change it answered durable (a `sync` export).                     *)
PowerLoss ==
    /\ Stopped
    /\ ust' = [u \in Users |-> "none"]
    /\ uat' = [u \in Users |-> Nowhere]
    /\ serving' = Nowhere /\ held' = {}
    /\ silly' = {} /\ late' = {}
    /\ db' = Recovered(disk) /\ disk' = Recovered(disk)
    /\ UNCHANGED <<name, dir, handle>>

(* The start has nothing to do for this scheme: the mark is in the row.    *)
Start ==
    /\ pc = "down" /\ pc' = "idle"
    /\ IF BugMarkLost THEN Commit([db EXCEPT !.pend = FALSE], FALSE)
       ELSE UNCHANGED <<db, disk>>
    /\ UNCHANGED <<serverVars, holderVars, kernelVars, cur, marked, runVars>>

(* The database's write-back: any commit may reach the disk at any time,   *)
(* and only the durable ones must.                                         *)
Flush ==
    /\ disk # db /\ disk' = db
    /\ UNCHANGED <<serverVars, holderVars, kernelVars, pc, cur, marked, db,
                   runVars>>

(* A sync point: the server holds every change, so nothing is dirty.       *)
SyncPoint ==
    /\ Idle /\ db.dirty
    /\ Commit([db EXCEPT !.dirty = FALSE], TRUE)
    /\ UNCHANGED <<serverVars, holderVars, kernelVars, pc, cur, marked,
                   runVars>>

(* D is gone: a step that changes nothing, so that TLC reports every other *)
(* state without a next one.                                               *)
Over ==
    /\ Idle /\ dir = "gone"
    /\ UNCHANGED vars

-----------------------------------------------------------------------------
Next ==
    \/ \E e \in Entries1 : BeginUnlink(e) \/ LateRemove(e)
    \/ BeginReplace \/ Hold \/ Syscall \/ Syscall2 \/ Record \/ TodayClose
    \/ Rmdir \/ GetattrDir \/ GetattrFile \/ List
    \/ \E u \in Users : Open(u) \/ Reopen(u) \/ CloseButMapped(u) \/ EndUse(u)
    \/ Release \/ Forget \/ ServerForgets
    \/ Crash \/ PowerLoss \/ Start
    \/ Flush \/ SyncPoint \/ Over

Spec == Init /\ [][Next]_vars

-----------------------------------------------------------------------------
(* Properties.                                                             *)

(* Attributes recorded as known are the backing's, at every moment.        *)
DirAttrsTrue == dir = "there" => db.attr # "stale"
FileAttrsTrue == Served1 => db.file # "stale"

(* A row is deleted only when nothing can ask for it any more: the file    *)
(* has no name, and dcfs has it open for nobody.                           *)
RetiredUnused == db.file = "retired" => ~Named1 /\ serving = Nowhere

(* A listing recorded as complete names nothing that is not there, and     *)
(* everything that is.                                                     *)
NoGhostName ==
    (dir = "there" /\ db.list # Unknown) => db.list \subseteq Content(name)
NoMissingName ==
    (dir = "there" /\ db.list # Unknown) => Content(name) \subseteq db.list

(* What the kernel serves from its own cache is the backing's, except      *)
(* while the request that changes it is under way.                         *)
KernelTrue ==
    ~InRequest => /\ (dir = "there" => kdir # "stale")
                  /\ (Served1 => kfile # "stale")

(* A program of this mount that uses file 1 still has a file.              *)
UsedFileExists == LiveUser => Exists1

(* rename(a, b) leaves "b" there at every moment, also after a crash or a  *)
(* power loss in the middle of it, as NFS does when no program holds the   *)
(* file it replaces.                                                       *)
ReplaceAtomic ==
    (HasSource /\ ~excused) => \E e \in Entries : name[e] = "b"

(* An rmdir fails only over names in D or files that programs hold.        *)
RmdirHonest == ~lied

-----------------------------------------------------------------------------
(* Witnesses: each is violated by the state it is named for, so that the   *)
(* properties above are not kept by never getting there.                   *)

\* A program holds a removed file, and the directory stays marked.
NoMarkKeptReached == ~(Idle /\ db.pend /\ Silly # {} /\ LiveUser)
\* A listing ended a mark that an earlier request had left.
NoMarkEndedReached == ~(Idle /\ ~db.pend /\ marked /\ db.list # Unknown)
\* The removal of a file whose handle is stale, with nobody using it, is
\* recorded with its reply.
NoStaleProvedReached ==
    ~(Idle /\ handle = "stale" /\ db.file = "retired" /\ db.attr = "good")
\* A row is deleted while the file lives, for a holder dcfs does not know of.
NoRetiredAliveReached == ~(db.file = "retired" /\ Exists1)
\* A program has file 1 open by one of its names; the other was removed
\* outright, and the one it was opened by became the .nfs name.
NoSecondNameReached ==
    ~(\E u \in Users : /\ ust[u] = "open" /\ uat[u] = Second
                       /\ name = [e \in Entries |-> IF e = Second
                                                    THEN "silly" ELSE "none"])
=============================================================================
