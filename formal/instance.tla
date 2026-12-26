\* SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
------------------------------ MODULE instance ------------------------------
(***************************************************************************)
(* The end of one dcfs instance and the start of the next (step 12.30):    *)
(* the locks a daemon holds, each released by the kernel on its own and in *)
(* any order when the daemon is killed; the lock files in /run/dcfs; the   *)
(* umount helper, which waits for the flock of the lock file at its        *)
(* mount's device name (russ, 2026-12-12: "Change the main path to the     *)
(* simpler flock version"); and a daemon's start, which attaches its mount  *)
(* last, so that a failed start leaves nothing (russ, 2026-12-11, "Option  *)
(* 1"; row F1453): the mount is made detached, and the mount wrapper,      *)
(* which gets it from the daemon that serves it, attaches it.              *)
(*                                                                         *)
(* Daemons: "A", whose mount the helper unmounts, serving at the start or  *)
(* (AStarts) starting, the helper running at any moment once A's mount     *)
(* exists; "B", a daemon of the same database started by hand at another   *)
(* mount point (HandStart); "R", the start systemd makes once the helper   *)
(* has returned; "C", a daemon of a second database (SecondDatabase); "Z", *)
(* an earlier daemon of A's database, killed before the model begins,      *)
(* whose lock file on d1 is still there under AStarts. Two device numbers, *)
(* reused once their mount is unmounted.                                   *)
(*                                                                         *)
(* README.md, "The instance model", has the properties, the abstractions   *)
(* and the configurations.                                                 *)
(***************************************************************************)
EXTENDS FiniteSets, Naturals

CONSTANTS
    \* Not the code: the helper opens the lock file after the unmount
    \* instead of before it, when a daemon that shuts down may already have
    \* removed it.
    BugHelperOpensAfterUnmount,
    \* Not the code: a start puts its lock file at the device's name without
    \* waiting for the lock of the file there, an exiting daemon's of the
    \* same device number, which then removes the new daemon's file as it
    \* shuts down.
    BugNoLockFileGuard,
    HandStart,       \* B may start
    SecondDatabase,  \* C may start
    \* A starts, from nothing, with Z's lock file on d1; the helper may run
    \* once A's mount is attached.
    AStarts,
    \* A daemon may be killed or crash (SIGKILL, a fatal signal) at any
    \* step. FALSE: every exit is orderly, the daemon's own code running to
    \* its end (a shutdown, a failed start, a dead mount's exit).
    Kills,
    \* The code before row F1453: the mount is attached as it is made, so a
    \* start that fails after that leaves a dead mount.
    BugAttachFirst,
    \* Not the code: a start sends its mount to its wrapper, keeping no
    \* descriptor of it, before its lock file is at the device's name; the
    \* mount may then go, and its device number with it, while the start
    \* still puts its file there.
    BugSendsEarly,
    \* An earlier version of the code: a daemon whose session ended with its
    \* mount still there (a dead mount) removes its lock file before it lets
    \* go of the instance lock.
    BugDeadMountRemovesFiles,
    \* Not the code: a daemon closes its lock file's descriptor in its own
    \* code as it removes the file at shutdown, releasing its flock while it
    \* still runs (and before it lets go of its database).
    BugReleaseLockFileInUserCode,
    \* Not the code: a daemon's orderly exit leaves its instance lock to the
    \* kernel's teardown instead of letting go of it in its own code first.
    BugExitHoldingInstanceLock

Bools == {BugHelperOpensAfterUnmount, BugNoLockFileGuard, HandStart,
          SecondDatabase, AStarts, Kills, BugAttachFirst,
          BugSendsEarly, BugDeadMountRemovesFiles,
          BugReleaseLockFileInUserCode, BugExitHoldingInstanceLock}
ASSUME Bools \subseteq BOOLEAN

Daemons == {"A", "B", "R", "C", "Z"}
Db == [i \in Daemons |-> IF i = "C" THEN "b" ELSE "a"]
DBs == {"a", "b"}
Devices == {"d1", "d2"}
None == "none"

\* Descriptors the kernel lets go of on its own: "cache", the instance lock
\* (InstanceLock); "lockfile", the flock on the daemon's own lock file,
\* taken before the mount under its pending name (PrepareDaemonFiles);
\* "oldlock", the flock on the file a start found at its device's name,
\* held while it puts its own there (PublishDaemonFiles); "mount", the
\* detached mount. Not /dev/fuse: nothing here waits for it or reads it.
Resources == {"cache", "lockfile", "oldlock", "mount"}

\* A daemon's life. Before the mount: "locked" (its instance lock),
\* "prepared" (its pending lock file made and locked). With its mount made,
\* detached: "mounted", the publication of its lock file under the device's
\* name ("noold" .. "replacing"), "named" (its lock file is there). Then
\* "serving": it has answered FUSE_INIT and sent its mount to the wrapper.
\* "ended": its session ended with the mount attached, or the wrapper's to
\* attach (a signal): a dead mount. "stop_release": a shutdown that has
\* removed its lock file (or, a dead mount's, left it), about to close its
\* database and let go of the instance lock. "failing": a start that failed
\* once its mount was made, while its code still runs (it closes its
\* database and lets go of the instance lock); "failed": a start that failed
\* (it exits); "exiting": killed, crashed or shut down.
Pcs == {"none", "refused", "locked", "prepared", "mounted", "noold",
        "opened_old", "replacing", "named", "serving", "ended",
        "stop_release", "failed", "failing", "exiting"}

\* The steps of a start with its mount made, before its lock file is at the
\* device's name.
BeforeOwnLock == {"mounted", "noold", "opened_old", "replacing"}

VARIABLES
    pc,        \* each daemon's step
    held,      \* the Resources each daemon's process still holds
    dev,       \* each daemon's device number, once it has made its mount
    mounted,   \* each daemon's mount is attached
    sent,      \* each daemon's mount is its wrapper's, to attach
    told,      \* what each daemon's wrapper has said, as mount(8)'s exit
               \* status: "no" (nothing yet), "ok", "failed"; or "killed",
               \* before it said anything
    lfAt,      \* whose lock file is at each device's name <dev>.lock, or None
    pend,      \* each daemon still has a pending-TOKEN.lock file
    oldf,      \* whose lock file each start found at its device's name
    hpc,       \* the helper: "start", "opened", "waiting", "returned"
    hUnm,      \* it has unmounted A's mount
    hHolder,   \* the maker of the lock file it opened at A's device's name,
               \* whose flock it waits for, or None
    hBefore    \* the daemons that had begun starting when it opened (ghost)

vars == <<pc, held, dev, mounted, sent, told, lfAt, pend, oldf, hpc, hUnm,
          hHolder, hBefore>>
helperVars == <<hpc, hUnm, hHolder, hBefore>>
wrapperVars == <<sent, told>>
fileVars == <<lfAt, pend, oldf>>

TypeOK ==
    /\ pc \in [Daemons -> Pcs]
    /\ held \in [Daemons -> SUBSET Resources]
    /\ dev \in [Daemons -> Devices \cup {None}]
    /\ mounted \in [Daemons -> BOOLEAN]
    /\ sent \in [Daemons -> BOOLEAN]
    /\ told \in [Daemons -> {"no", "ok", "failed", "killed"}]
    /\ lfAt \in [Devices -> Daemons \cup {None}]
    /\ pend \in [Daemons -> BOOLEAN]
    /\ oldf \in [Daemons -> Daemons \cup {None}]
    /\ hpc \in {"start", "opened", "waiting", "returned"}
    /\ hUnm \in BOOLEAN
    /\ hHolder \in Daemons \cup {None}
    /\ hBefore \subseteq Daemons

\* The processes holding database d's instance lock.
Holders(d) == {i \in Daemons : Db[i] = d /\ "cache" \in held[i]}

\* The processes holding the flock of daemon f's lock file.
FileHolders(f) ==
    {i \in Daemons : \/ "lockfile" \in held[i] /\ i = f
                     \/ "oldlock" \in held[i] /\ oldf[i] = f}

Exiting == {"failed", "exiting"}

\* A process that has begun and has not begun to exit.
Live(i) == pc[i] \notin {"none", "refused"} \cup Exiting

\* A process whose own code may still run (and touch its database): begun,
\* and not yet torn down by the kernel.
RunsCode(i) == pc[i] \notin {"none", "refused"} \cup Exiting

\* Daemon i's mount exists, attached or not: its device number is taken.
MountExists(i) == mounted[i] \/ sent[i] \/ "mount" \in held[i]

\* The lock file at a device's name is daemon i's.
Named(i) == \E d \in Devices : lfAt[d] = i

\* What the helper is blocked by: the holders of the flock of the lock file
\* it opened.
Blockers == IF hHolder = None THEN {} ELSE FileHolders(hHolder)

\* What an orderly end of a daemon's code lets go of: the instance lock,
\* closed in its own code before the process exits (dcfs/main.cc:
\* InstanceLock::Release at a shutdown, the InstanceLock's destructor on a
\* failed start's return), but by BugExitHoldingInstanceLock.
LetGo(h) == IF BugExitHoldingInstanceLock THEN h ELSE h \ {"cache"}

-----------------------------------------------------------------------------
(* A daemon's start. *)

\* InstanceLock::TryAcquire (PrepareDaemon): A under AStarts, B and C at
\* any moment, R once the helper has returned (dcfs.tla's Restart when it
\* succeeds).
Start(i) ==
    /\ pc[i] = "none"
    /\ \/ i = "A" /\ AStarts
       \/ i = "B" /\ HandStart
       \/ i = "C" /\ SecondDatabase
       \/ i = "R" /\ hpc = "returned"
    /\ IF Holders(Db[i]) = {}
       THEN pc' = [pc EXCEPT ![i] = "locked"]
            /\ held' = [held EXCEPT ![i] = {"cache"}]
       ELSE pc' = [pc EXCEPT ![i] = "refused"] /\ UNCHANGED held
    /\ UNCHANGED <<dev, mounted>> /\ UNCHANGED fileVars
    /\ UNCHANGED helperVars /\ UNCHANGED wrapperVars

\* PrepareDaemonFiles: in the lock directory, pending-TOKEN.lock made with
\* O_EXCL and locked with LOCK_EX|LOCK_NB, under a name no other process
\* uses. Before the mount.
Prepare(i) ==
    /\ pc[i] = "locked"
    /\ pc' = [pc EXCEPT ![i] = "prepared"]
    /\ held' = [held EXCEPT ![i] = @ \cup {"lockfile"}]
    /\ pend' = [pend EXCEPT ![i] = TRUE]
    /\ UNCHANGED <<dev, mounted, lfAt, oldf>>
    /\ UNCHANGED helperVars /\ UNCHANGED wrapperVars

\* A step of the preparation fails (a read-only or full /run, a lock
\* refused): what it made is removed, its code lets go of the instance lock
\* as it returns, and the start fails. Not R: its end would be A's again.
PrepareFails(i) ==
    /\ i # "R"
    /\ pc[i] = "locked"
    /\ pc' = [pc EXCEPT ![i] = "failed"]
    /\ held' = [held EXCEPT ![i] = LetGo(@)]
    /\ pend' = [pend EXCEPT ![i] = FALSE]
    /\ UNCHANGED <<dev, mounted, lfAt, oldf>>
    /\ UNCHANGED helperVars /\ UNCHANGED wrapperVars

\* The mount is made (dcfs/main.cc, MountFuse), on a device number no mount
\* has: detached, but by BugAttachFirst. The daemon's descriptor of it
\* ("mount") keeps its device number from every other mount until SendMount.
Mount(i) ==
    /\ pc[i] = "prepared"
    /\ \E d \in Devices :
         /\ \A j \in Daemons : ~(MountExists(j) /\ dev[j] = d)
         /\ dev' = [dev EXCEPT ![i] = d]
    /\ mounted' = [mounted EXCEPT ![i] = BugAttachFirst]
    /\ held' = [held EXCEPT ![i] = @ \cup
                  IF BugAttachFirst \/ BugSendsEarly THEN {} ELSE {"mount"}]
    /\ sent' = [sent EXCEPT ![i] = BugSendsEarly]
    /\ pc' = [pc EXCEPT ![i] = "mounted"]
    /\ UNCHANGED told /\ UNCHANGED fileVars /\ UNCHANGED helperVars

\* The mount cannot be made; the pending file goes.
MountFails(i) ==
    /\ i # "R"
    /\ pc[i] = "prepared"
    /\ pc' = [pc EXCEPT ![i] = "failed"]
    /\ held' = [held EXCEPT ![i] = LetGo(@)]
    /\ pend' = [pend EXCEPT ![i] = FALSE]
    /\ UNCHANGED <<dev, mounted, lfAt, oldf>>
    /\ UNCHANGED helperVars /\ UNCHANGED wrapperVars

\* PublishDaemonFiles, after the mount, every call through a held
\* descriptor. It opens the file at <dev>.lock, if there is one.
OpenOld(i) ==
    /\ pc[i] = "mounted"
    /\ oldf' = [oldf EXCEPT ![i] = lfAt[dev[i]]]
    /\ pc' = [pc EXCEPT ![i] = IF lfAt[dev[i]] = None THEN "noold"
                                                     ELSE "opened_old"]
    /\ UNCHANGED <<held, dev, mounted, lfAt, pend>>
    /\ UNCHANGED helperVars /\ UNCHANGED wrapperVars

\* One there: its flock, which waits while a process holds it: an earlier
\* daemon of the device number that is still shutting down, and may yet
\* remove the file, by its name. No other start waits for it or puts a file
\* at the name: the device number is this one's while it holds its mount.
LockOld(i) ==
    /\ pc[i] = "opened_old"
    /\ BugNoLockFileGuard \/ FileHolders(oldf[i]) = {}
    /\ held' = [held EXCEPT ![i] = @ \cup {"oldlock"}]
    /\ pc' = [pc EXCEPT ![i] = "replacing"]
    /\ UNCHANGED <<dev, mounted>> /\ UNCHANGED fileVars
    /\ UNCHANGED helperVars /\ UNCHANGED wrapperVars

\* renameat(pending-TOKEN.lock, <dev>.lock), over the file there, if there
\* is one: its own lock file appears at the name already locked. Then it
\* closes the file it had found.
RenameOwn(i) ==
    /\ pc[i] \in {"noold", "replacing"}
    /\ lfAt' = [lfAt EXCEPT ![dev[i]] = i]
    /\ held' = [held EXCEPT ![i] = @ \ {"oldlock"}]
    /\ oldf' = [oldf EXCEPT ![i] = None]
    /\ pend' = [pend EXCEPT ![i] = FALSE]
    /\ pc' = [pc EXCEPT ![i] = "named"]
    /\ UNCHANGED <<dev, mounted>>
    /\ UNCHANGED helperVars /\ UNCHANGED wrapperVars

\* FUSE_INIT is answered, and the daemon sends its mount to the wrapper and
\* closes its own descriptor of it (StartupReporter::Ready): from here on it
\* serves. A wrapper that was killed gets nothing: the mount goes. A
\* foreground daemon attaches the mount itself: the same steps, with nobody
\* between them.
SendMount(i) ==
    /\ pc[i] = "named"
    /\ pc' = [pc EXCEPT ![i] = "serving"]
    /\ held' = [held EXCEPT ![i] = @ \ {"mount"}]
    /\ sent' = [sent EXCEPT ![i] =
                  IF BugAttachFirst THEN FALSE
                  ELSE IF BugSendsEarly THEN @ ELSE told[i] # "killed"]
    /\ told' = [told EXCEPT ![i] = IF BugAttachFirst THEN "ok" ELSE @]
    /\ UNCHANGED <<dev, mounted>> /\ UNCHANGED fileVars
    /\ UNCHANGED helperVars

\* What can fail once the mount is made, until it is sent: a tmpfs rename
\* (ENOMEM), a signal ending the wait for an earlier daemon or coming before
\* FUSE_INIT, the cache's record of the connection, a refused FUSE_INIT, the
\* send. The start removes its lock file, at the device's name if it is
\* there, else its pending one, and closes its mount, which goes; and its
\* code goes on to its end (FailedExits).
FailsWithMount(i) ==
    /\ i # "R"
    /\ pc[i] \in BeforeOwnLock \cup {"named"}
    \* The file found at the name is closed as PutLockFileInPlace returns
    \* (its lock goes then).
    /\ held' = [held EXCEPT ![i] = @ \ {"oldlock", "mount"}]
    /\ pend' = [pend EXCEPT ![i] = FALSE]
    /\ lfAt' = IF pc[i] = "named" THEN [lfAt EXCEPT ![dev[i]] = None]
                                   ELSE lfAt
    /\ pc' = [pc EXCEPT ![i] = "failing"]
    /\ UNCHANGED <<dev, mounted, oldf>>
    /\ UNCHANGED helperVars /\ UNCHANGED wrapperVars

\* The failed start's code ends: its database closed and its instance lock
\* let go of as RunDaemon returns (but by BugExitHoldingInstanceLock); from
\* here the kernel tears it down.
FailedExits(i) ==
    /\ pc[i] = "failing"
    /\ pc' = [pc EXCEPT ![i] = "failed"]
    /\ held' = [held EXCEPT ![i] = LetGo(@)]
    /\ UNCHANGED <<dev, mounted>> /\ UNCHANGED fileVars
    /\ UNCHANGED helperVars /\ UNCHANGED wrapperVars

StartUp(i) ==
    \/ Start(i) \/ Prepare(i) \/ Mount(i) \/ OpenOld(i) \/ LockOld(i)
    \/ RenameOwn(i) \/ SendMount(i)

StartFails(i) == PrepareFails(i) \/ MountFails(i) \/ FailsWithMount(i)

-----------------------------------------------------------------------------
(* The mount wrapper (mount.dcfs, whose exit status is mount(8)'s). It     *)
(* outlives nothing it has to undo: the mount it was sent goes with its    *)
(* descriptor.                                                             *)

\* move_mount: the attach, whatever has become of the daemon since it sent
\* the mount; mount(8) succeeds.
Attaches(i) ==
    /\ sent[i]
    /\ sent' = [sent EXCEPT ![i] = FALSE]
    /\ mounted' = [mounted EXCEPT ![i] = TRUE]
    /\ told' = [told EXCEPT ![i] = "ok"]
    /\ UNCHANGED <<pc, held, dev>> /\ UNCHANGED fileVars
    /\ UNCHANGED helperVars

\* move_mount fails (the mount point was removed): the mount goes, and the
\* daemon finds its device gone (StopUnlink).
AttachFails(i) ==
    /\ i # "R"
    /\ sent[i]
    /\ sent' = [sent EXCEPT ![i] = FALSE]
    /\ UNCHANGED <<pc, held, dev, mounted, told>> /\ UNCHANGED fileVars
    /\ UNCHANGED helperVars

\* mount(8) fails: the daemon has said why its start failed, after its code
\* let go of everything (DaemonMain), or it is gone (waitpid), also after an
\* attach that failed: the wrapper waits for it, so that the next mount(8)
\* finds the cache free.
ReportsFailure(i) ==
    /\ told[i] = "no" /\ ~sent[i]
    /\ pc[i] = "failed" \/ (pc[i] = "exiting" /\ held[i] = {})
    /\ i # "Z"
    /\ told' = [told EXCEPT ![i] = "failed"]
    /\ UNCHANGED <<pc, held, dev, mounted, sent>> /\ UNCHANGED fileVars
    /\ UNCHANGED helperVars

\* The wrapper is killed before it has said anything, at any step of the
\* start (while the daemon waits for an earlier one's lock, too), under
\* Kills: a mount it was sent goes with it. The daemon goes on, and finds
\* its device gone once it has sent its mount (SendMount, StopUnlink).
WrapperKilled(i) ==
    /\ Kills
    /\ i \notin {"R", "Z"}
    /\ told[i] = "no" /\ pc[i] \notin {"none", "refused"}
    /\ told' = [told EXCEPT ![i] = "killed"]
    /\ sent' = [sent EXCEPT ![i] = FALSE]
    /\ UNCHANGED <<pc, held, dev, mounted>> /\ UNCHANGED fileVars
    /\ UNCHANGED helperVars

Wrapper(i) == Attaches(i) \/ AttachFails(i) \/ ReportsFailure(i)

-----------------------------------------------------------------------------
(* A daemon's end. *)

\* A kill (systemd's SIGKILL after its stop timeout, or any other) or a
\* crash, at any step, under Kills: from here the kernel lets go of what is
\* left, the instance lock included, in any order; its files stay, pending
\* ones included. Not R (its end would be A's again), not Z (dead already).
Crash(i) ==
    /\ Kills
    /\ i \notin {"R", "Z"}
    /\ Live(i)
    /\ pc' = [pc EXCEPT ![i] = "exiting"]
    /\ UNCHANGED <<held, dev, mounted>> /\ UNCHANGED fileVars
    /\ UNCHANGED helperVars /\ UNCHANGED wrapperVars

\* The session ends with the mount attached or sent: a signal. dcfs never
\* unmounts itself: the mount stays, dead, until the administrator's umount.
SessionEnds(i) ==
    /\ i # "R"
    /\ pc[i] = "serving" /\ (mounted[i] \/ sent[i])
    /\ pc' = [pc EXCEPT ![i] = "ended"]
    /\ UNCHANGED <<held, dev, mounted>> /\ UNCHANGED fileVars
    /\ UNCHANGED helperVars /\ UNCHANGED wrapperVars

\* Removes the lock file at the daemon's device's name, by name
\* (RemoveDaemonFiles): its descriptor stays open, and its flock held, until
\* the exit; but by BugReleaseLockFileInUserCode, which closes it here.
UnlinkLockFile(i) ==
    /\ lfAt' = [lfAt EXCEPT ![dev[i]] = None]
    /\ held' = [held EXCEPT ![i] =
                  IF BugReleaseLockFileInUserCode
                  THEN @ \ {"lockfile"} ELSE @]

\* A shutdown, once the session has ended and the mount is gone (an unmount
\* from outside, an attach that failed): the lock file's unlink.
StopUnlink(i) ==
    /\ pc[i] \in {"serving", "ended"} /\ ~MountExists(i)
    /\ UnlinkLockFile(i)
    /\ pc' = [pc EXCEPT ![i] = "stop_release"]
    /\ UNCHANGED <<dev, mounted, pend, oldf>>
    /\ UNCHANGED helperVars /\ UNCHANGED wrapperVars

\* The session ended with the mount still there (SessionEnds), attached or
\* the wrapper's, which the mount table does not show: the daemon
\* leaves its lock file, as a killed daemon's, and goes on to let go of its
\* instance lock. A helper that unmounts the dead mount, at any moment of
\* this, finds the lock file and waits for its flock; removed first, the
\* helper would find none and return while the daemon still held its
\* database (OwnerReleased; the known bug instance_dead_mount_removes_files).
\* The next daemon of the device number replaces the file.
StopLeaveFiles(i) ==
    /\ pc[i] = "ended" /\ MountExists(i)
    /\ IF BugDeadMountRemovesFiles
       THEN UnlinkLockFile(i)
       ELSE UNCHANGED <<held, lfAt>>
    /\ pc' = [pc EXCEPT ![i] = "stop_release"]
    /\ UNCHANGED <<dev, mounted, pend, oldf>>
    /\ UNCHANGED helperVars /\ UNCHANGED wrapperVars

\* The database closed and the instance lock let go of in the daemon's own
\* code (db.Close, InstanceLock::Release), then the exit; but by
\* BugExitHoldingInstanceLock.
StopRelease(i) ==
    /\ pc[i] = "stop_release"
    /\ held' = [held EXCEPT ![i] = LetGo(@)]
    /\ pc' = [pc EXCEPT ![i] = "exiting"]
    /\ UNCHANGED <<dev, mounted>> /\ UNCHANGED fileVars
    /\ UNCHANGED helperVars /\ UNCHANGED wrapperVars

\* The exiting process's kernel lets go of one descriptor (the task work of
\* its fput), in any order, other processes running in between.
Release(i, r) ==
    /\ pc[i] \in Exiting /\ r \in held[i]
    /\ held' = [held EXCEPT ![i] = @ \ {r}]
    /\ UNCHANGED <<pc, dev, mounted>> /\ UNCHANGED fileVars
    /\ UNCHANGED helperVars /\ UNCHANGED wrapperVars

-----------------------------------------------------------------------------
(* The helper, for A's mount (UmountAndWait): it opens the lock file at    *)
(* A's device's name (LockFileToWaitFor) and unmounts, in that order       *)
(* unless BugHelperOpensAfterUnmount; after both, it waits for a shared    *)
(* flock of the file it opened (WaitWhileMakerRuns), or returns at once if *)
(* none was there.                                                         *)

\* After the open and the unmount: no file, it returns; else it waits.
Settle(f) == hpc' = IF f = None THEN "returned" ELSE "waiting"

\* LockFileToWaitFor, once A's mount exists (BugHelperOpensAfterUnmount:
\* once it has unmounted it).
HelperOpens ==
    /\ hpc = "start" /\ hUnm = BugHelperOpensAfterUnmount
    /\ hUnm \/ mounted["A"]
    /\ LET f == lfAt[dev["A"]]
       IN /\ hHolder' = f
          /\ IF hUnm THEN Settle(f) ELSE hpc' = "opened"
    /\ hBefore' = {i \in Daemons : pc[i] # "none"}
    /\ UNCHANGED <<pc, held, dev, mounted>> /\ UNCHANGED fileVars
    /\ UNCHANGED hUnm /\ UNCHANGED wrapperVars

\* umount -i (whether A is serving, starting, exiting or gone).
HelperUnmounts ==
    /\ ~hUnm
    /\ IF BugHelperOpensAfterUnmount
       THEN hpc = "start" /\ mounted["A"]
       ELSE hpc = "opened"
    /\ mounted' = [mounted EXCEPT !["A"] = FALSE]
    /\ hUnm' = TRUE
    /\ IF BugHelperOpensAfterUnmount THEN UNCHANGED hpc ELSE Settle(hHolder)
    /\ UNCHANGED <<pc, held, dev>> /\ UNCHANGED fileVars
    /\ UNCHANGED <<hHolder, hBefore>> /\ UNCHANGED wrapperVars

\* Its flock is granted once no process holds the file's lock; it lets go
\* at once and returns, and systemd counts the unit stopped. Its own shared
\* lock is gone before umount(8)'s parent sees it exit, so its wait and its
\* return are one step.
HelperReturns ==
    /\ hpc = "waiting" /\ Blockers = {} /\ hpc' = "returned"
    \* The ghost has done its work (WaitsOnlyOnOwn).
    /\ hBefore' = {}
    /\ UNCHANGED <<pc, held, dev, mounted>> /\ UNCHANGED fileVars
    /\ UNCHANGED <<hUnm, hHolder>> /\ UNCHANGED wrapperVars

-----------------------------------------------------------------------------

Init ==
    /\ pc = [i \in Daemons |->
               CASE i = "A" -> IF AStarts THEN "none" ELSE "serving"
                 [] i = "Z" -> "exiting"
                 [] OTHER -> "none"]
    /\ held = [i \in Daemons |->
                 IF i = "A" /\ ~AStarts THEN {"cache", "lockfile"}
                 ELSE {}]
    /\ dev = [i \in Daemons |-> IF i = "A" /\ ~AStarts THEN "d1" ELSE None]
    /\ mounted = [i \in Daemons |-> i = "A" /\ ~AStarts]
    /\ sent = [i \in Daemons |-> FALSE]
    /\ told = [i \in Daemons |-> IF i = "A" /\ ~AStarts THEN "ok" ELSE "no"]
    /\ lfAt = [d \in Devices |->
                 IF d = "d1" THEN IF AStarts THEN "Z" ELSE "A" ELSE None]
    /\ pend = [i \in Daemons |-> FALSE]
    /\ oldf = [i \in Daemons |-> None]
    /\ hpc = "start" /\ hUnm = FALSE /\ hHolder = None /\ hBefore = {}

Stop(i) ==
    \/ StopUnlink(i) \/ StopLeaveFiles(i) \/ StopRelease(i) \/ FailedExits(i)

Helper == HelperOpens \/ HelperUnmounts \/ HelperReturns

Next ==
    \/ \E i \in Daemons :
         \/ StartUp(i) \/ StartFails(i) \/ Crash(i) \/ SessionEnds(i)
         \/ Stop(i) \/ Wrapper(i) \/ WrapperKilled(i)
         \/ \E r \in Resources : Release(i, r)
    \/ Helper

Spec == Init /\ [][Next]_vars

\* Each process takes the steps it can; a crash, a failure or the end of a
\* session may never come, and A, B and C may never start. A start that
\* has begun goes on (a start of A's device number may hold the lock of the
\* file the helper waits for while it puts its own at the name).
GoesOn(i) ==
    \/ Prepare(i) \/ Mount(i) \/ OpenOld(i) \/ LockOld(i) \/ RenameOwn(i)
    \/ SendMount(i)

FairSpec ==
    /\ Spec
    /\ \A i \in Daemons : WF_vars(GoesOn(i))
    /\ \A i \in Daemons : WF_vars(Stop(i))
    /\ \A i \in Daemons : WF_vars(Wrapper(i))
    /\ \A i \in Daemons : WF_vars(\E r \in Resources : Release(i, r))
    /\ WF_vars(HelperOpens) /\ WF_vars(HelperUnmounts)
    /\ WF_vars(HelperReturns)
    /\ WF_vars(StartUp("R"))

-----------------------------------------------------------------------------
(* Properties (README.md, "The instance model"). *)

OneHolder == \A d \in DBs : Cardinality(Holders(d)) <= 1

\* (a) Always, kills included: the daemon whose lock file the helper opened
\* at the name runs no more code once the helper has returned, because a
\* daemon never closes that descriptor in its own code; so it never touches
\* its database again.
MakerStopped == hpc = "returned" /\ hHolder # None => ~RunsCode(hHolder)

\* (b) On an orderly exit (no kill): the helper returns only once A has let
\* go of its database, since A lets go of it in its own code before it
\* exits. (c) Under Kills the kernel may let go of the lock file's
\* flock first, and only MakerStopped holds.
OwnerReleased == hpc = "returned" => "cache" \notin held["A"]

\* The helper waits on A, or on a daemon that began after it opened the
\* lock file, or on a start of the device number that holds the lock of
\* the file it waits for while it puts its own at the name, once its maker
\* has let go (a flock is one queue): such a start waits on nothing while it
\* holds it, and lets go at its rename, its failure or its exit.
WaitsOnlyOnOwn ==
    hpc = "waiting" =>
      Blockers \subseteq {"A"} \cup (Daemons \ hBefore)
                         \cup {i \in Daemons : "oldlock" \in held[i]
                                              /\ oldf[i] = hHolder}

\* (b): once the helper has returned, and until R starts, database a's
\* instance lock is free, so `umount X && mount X` and a stop-then-start
\* succeed. Only on orderly exits, without B.
HelperReturnedMeansFree ==
    hpc = "returned" /\ pc["R"] = "none" => Holders("a") = {}

RestartSucceeds == pc["R"] # "refused"

\* A serving daemon whose mount is mounted has the device's lock file: its
\* helper would wait for the right process.
NamedToOwn ==
    \A i \in Daemons :
      pc[i] = "serving" /\ mounted[i] => lfAt[dev[i]] = i

\* A start that fails leaves nothing: once mount(8) has said so, no mount,
\* attached or not, and a free cache, so that the next mount(8) starts; and
\* no file of its own, pending or at a device's name, but by a kill or a
\* signal. Nor does a wrapper killed before its attach leave a mount.
FailedLeavesNothing ==
    \A i \in Daemons :
      /\ told[i] = "failed" => ~MountExists(i) /\ "cache" \notin held[i]
      /\ told[i] = "killed" => ~mounted[i] /\ ~sent[i]
      /\ pc[i] = "failed" => ~pend[i] /\ ~Named(i)

\* A live daemon's lock file at a device's name is locked by it: no other
\* start puts its own there while it lives.
LockHeldWhileNamed ==
    \A d \in Devices : \A i \in Daemons :
      Live(i) /\ lfAt[d] = i => "lockfile" \in held[i]

\* Under FairSpec, every behavior gets to an R that serves, so the helper
\* never returning cannot make the invariants hold.
RestartHappens == <>(pc["R"] = "serving" /\ mounted["R"])
=============================================================================
