\* SPDX-License-Identifier: MIT
------------------------------ MODULE instance ------------------------------
(***************************************************************************)
(* The end of one dcfs instance and the start of the next (step 12.30):    *)
(* the locks a daemon holds, each released by the kernel on its own and in *)
(* any order when the daemon is killed; the files in /run/dcfs; and the    *)
(* umount helper, which must wait until the next start can take the cache  *)
(* database's instance lock, and for nothing else.                         *)
(*                                                                         *)
(* Daemons: "A", serving at the start, whose mount the helper unmounts;    *)
(* "B", a daemon of the same database started by hand at another mount     *)
(* point (HandStart); "R", the start systemd makes once the helper has     *)
(* returned; "C", a daemon of a second database (SecondDatabase). Two      *)
(* device numbers, reused once their mount is unmounted.                   *)
(*                                                                         *)
(* README.md, "The instance model", has the properties, the abstractions   *)
(* and the configurations. Names marked "planned" are step 26.46's design  *)
(* (queued), not yet in the tree.                                          *)
(***************************************************************************)
EXTENDS FiniteSets, Naturals

CONSTANTS
    \* Before step 26.46: the helper waits on the flock of A's lock file in
    \* /run/dcfs (/run/dcfs/<major>_<minor>.lock), taken after the instance
    \* lock, instead of on the instance lock.
    BugHelperWaitsOnLockFile,
    \* Not the code: the helper opens the database through the link after
    \* the unmount instead of before it, when a daemon that shuts down may
    \* already have removed the link.
    BugHelperOpensAfterUnmount,
    \* Not the code: a start makes its link without waiting for the lock file
    \* of an exiting daemon of the same device number (HoldDaemonLock's
    \* flock), which then removes the new link as it shuts down.
    BugNoLockFileGuard,
    \* A candidate design, not the code (the 26.46 review's): while the
    \* instance lock is held, the helper takes its holder's pid and waits on
    \* a pidfd for that process's exit.
    CandidateHolderPid,
    HandStart,       \* B may start
    SecondDatabase   \* C may start

ASSUME \A c \in {BugHelperWaitsOnLockFile, BugHelperOpensAfterUnmount,
                 BugNoLockFileGuard, CandidateHolderPid, HandStart,
                 SecondDatabase} : c \in BOOLEAN

Daemons == {"A", "B", "R", "C"}
Db == [i \in Daemons |-> IF i = "C" THEN "b" ELSE "a"]
DBs == {"a", "b"}
Devices == {"d1", "d2"}
None == "none"

\* Descriptors the kernel lets go of on its own: "cache", the instance lock
\* (26.46's InstanceLock, planned; today the flock in RunDaemon);
\* "lockfile", the flock on the device's lock file (HoldDaemonLock);
\* "fuse", /dev/fuse.
Resources == {"cache", "lockfile", "fuse"}

\* A daemon's life. "stop_lockfile" and "stop_release": a clean shutdown
\* after it removed its link, and after it removed its lock file.
Pcs == {"none", "refused", "locked", "mounted", "serving",
        "stop_lockfile", "stop_release", "exiting"}

VARIABLES
    pc,        \* each daemon's step
    held,      \* the Resources each daemon's process still holds
    lfLinked,  \* each daemon's lock file is still at its path
    dev,       \* each daemon's device number, once it has mounted
    mounted,   \* each daemon's mount is still mounted
    link,      \* the database each device's .cache link names, or None
    hpc,       \* the helper: "idle", "opened", "unmounted", "waiting",
               \* "returned"
    hdb,       \* the database it opened through the link, or None
    hHolder,   \* CandidateHolderPid: the process it waits on, or None
    hBefore    \* the daemons that had begun starting when it opened (ghost)

vars == <<pc, held, lfLinked, dev, mounted, link, hpc, hdb, hHolder, hBefore>>

TypeOK ==
    /\ pc \in [Daemons -> Pcs]
    /\ held \in [Daemons -> SUBSET Resources]
    /\ lfLinked \in [Daemons -> BOOLEAN]
    /\ dev \in [Daemons -> Devices \cup {None}]
    /\ mounted \in [Daemons -> BOOLEAN]
    /\ link \in [Devices -> DBs \cup {None}]
    /\ hpc \in {"idle", "opened", "unmounted", "waiting", "returned"}
    /\ hdb \in DBs \cup {None}
    /\ hHolder \in Daemons \cup {None}
    /\ hBefore \subseteq Daemons

\* The processes holding database d's instance lock.
Holders(d) == {i \in Daemons : Db[i] = d /\ "cache" \in held[i]}

\* A process that has exited: a pidfd of it is readable.
Exited(i) == pc[i] = "exiting" /\ held[i] = {}

\* What the helper is blocked by.
Blockers ==
    IF BugHelperWaitsOnLockFile
    THEN {i \in {"A"} : "lockfile" \in held[i]}
    ELSE IF CandidateHolderPid
    THEN {i \in Daemons : i = hHolder /\ ~Exited(i)}
    ELSE IF hdb = None THEN {} ELSE Holders(hdb)

-----------------------------------------------------------------------------
(* A daemon. *)

\* RunDaemon's TryAcquire of the instance lock (26.46's
\* InstanceLock::TryAcquire, planned): B and C at any moment, R once the
\* helper has returned (dcfs.tla's Restart when it succeeds).
Start(i) ==
    /\ pc[i] = "none"
    /\ \/ i = "B" /\ HandStart
       \/ i = "C" /\ SecondDatabase
       \/ i = "R" /\ hpc = "returned"
    /\ IF Holders(Db[i]) = {}
       THEN pc' = [pc EXCEPT ![i] = "locked"]
            /\ held' = [held EXCEPT ![i] = {"cache"}]
       ELSE pc' = [pc EXCEPT ![i] = "refused"] /\ UNCHANGED held
    /\ UNCHANGED <<lfLinked, dev, mounted, link, hpc, hdb, hHolder, hBefore>>

\* fuse_session_mount, on a device number no mounted mount has.
Mount(i) ==
    /\ pc[i] = "locked"
    /\ \E d \in Devices :
         /\ \A j \in Daemons : ~(mounted[j] /\ dev[j] = d)
         /\ dev' = [dev EXCEPT ![i] = d]
    /\ mounted' = [mounted EXCEPT ![i] = TRUE]
    /\ held' = [held EXCEPT ![i] = @ \cup {"fuse"}]
    /\ pc' = [pc EXCEPT ![i] = "mounted"]
    /\ UNCHANGED <<lfLinked, link, hpc, hdb, hHolder, hBefore>>

\* HoldDaemonLock: the device's lock file, once no daemon of the device
\* number holds the one at the path (it waits; one whose file was removed
\* binds no one), and under it the link (26.46's, planned), replacing one a
\* killed daemon left.
MakeLink(i) ==
    /\ pc[i] = "mounted"
    /\ BugNoLockFileGuard \/
       \A j \in Daemons \ {i} :
         ~(dev[j] = dev[i] /\ "lockfile" \in held[j] /\ lfLinked[j])
    /\ held' = [held EXCEPT ![i] = @ \cup {"lockfile"}]
    /\ lfLinked' = [lfLinked EXCEPT ![i] = TRUE]
    /\ link' = [link EXCEPT ![dev[i]] = Db[i]]
    /\ pc' = [pc EXCEPT ![i] = "serving"]
    /\ UNCHANGED <<dev, mounted, hpc, hdb, hHolder, hBefore>>

\* A kill (systemd's SIGKILL after its stop timeout, or any other) or a
\* crash, also during a clean shutdown: from here the kernel lets go of what
\* is left. Not R: its end would be A's again.
Crash(i) ==
    /\ i # "R"
    /\ pc[i] \in {"locked", "mounted", "serving", "stop_lockfile",
                  "stop_release"}
    /\ pc' = [pc EXCEPT ![i] = "exiting"]
    /\ UNCHANGED <<held, lfLinked, dev, mounted, link, hpc, hdb, hHolder,
                   hBefore>>

\* A clean shutdown, once the unmount has ended the session, in three
\* system calls: the link's unlink, the lock file's, and the instance lock's
\* release (26.46's RemoveDaemonFiles and InstanceLock::Release, planned).
\* Before them fuse_session_unmount and fuse_session_destroy closed
\* /dev/fuse (folded into the first step: "fuse" affects nothing here).
\* The lock file's flock stays until the exit.
StopUnlinkLink(i) ==
    /\ pc[i] = "serving" /\ ~mounted[i]
    /\ link' = [link EXCEPT ![dev[i]] = None]
    /\ held' = [held EXCEPT ![i] = @ \ {"fuse"}]
    /\ pc' = [pc EXCEPT ![i] = "stop_lockfile"]
    /\ UNCHANGED <<lfLinked, dev, mounted, hpc, hdb, hHolder, hBefore>>

StopUnlinkLockFile(i) ==
    /\ pc[i] = "stop_lockfile"
    /\ lfLinked' = [lfLinked EXCEPT ![i] = FALSE]
    /\ pc' = [pc EXCEPT ![i] = "stop_release"]
    /\ UNCHANGED <<held, dev, mounted, link, hpc, hdb, hHolder, hBefore>>

StopRelease(i) ==
    /\ pc[i] = "stop_release"
    /\ held' = [held EXCEPT ![i] = @ \ {"cache"}]
    /\ pc' = [pc EXCEPT ![i] = "exiting"]
    /\ UNCHANGED <<lfLinked, dev, mounted, link, hpc, hdb, hHolder, hBefore>>

\* The exiting process's kernel lets go of one descriptor (the task work of
\* its fput), in any order, other processes running in between.
Release(i, r) ==
    /\ pc[i] = "exiting" /\ r \in held[i]
    /\ held' = [held EXCEPT ![i] = @ \ {r}]
    /\ UNCHANGED <<pc, lfLinked, dev, mounted, link, hpc, hdb, hHolder,
                   hBefore>>

-----------------------------------------------------------------------------
(* The helper, for A's mount (UmountAndWait): it opens the database        *)
(* through the link of A's device number (26.46's OpenDaemonCache,         *)
(* planned) and unmounts, in that order unless BugHelperOpensAfterUnmount; *)
(* the second of the two decides whether it waits.                         *)

\* Whether it waits, having opened db: no link, no wait. CandidateHolderPid:
\* only if a process holds the lock, and then on that process. (db = None
\* only under BugHelperOpensAfterUnmount: opened before the unmount, A's
\* link is there, since A removes it only once unmounted and no other
\* daemon can take A's device number while A's mount is mounted.)
Settle(db) ==
    IF BugHelperWaitsOnLockFile
    THEN hpc' = "waiting" /\ hHolder' = None
    ELSE IF db = None
    THEN hpc' = "returned" /\ hHolder' = None
    ELSE IF CandidateHolderPid
    THEN IF Holders(db) = {}
         THEN hpc' = "returned" /\ hHolder' = None
         ELSE \E h \in Holders(db) : hpc' = "waiting" /\ hHolder' = h
    ELSE hpc' = "waiting" /\ hHolder' = None

HelperOpens ==
    /\ hpc = IF BugHelperOpensAfterUnmount THEN "unmounted" ELSE "idle"
    /\ hdb' = link[dev["A"]]
    /\ hBefore' = {i \in Daemons : pc[i] # "none"}
    /\ IF BugHelperOpensAfterUnmount
       THEN Settle(link[dev["A"]])
       ELSE hpc' = "opened" /\ UNCHANGED hHolder
    /\ UNCHANGED <<pc, held, lfLinked, dev, mounted, link>>

\* umount -i (whether A is serving, exiting or gone).
HelperUnmounts ==
    /\ hpc = IF BugHelperOpensAfterUnmount THEN "idle" ELSE "opened"
    /\ mounted' = [mounted EXCEPT !["A"] = FALSE]
    /\ IF BugHelperOpensAfterUnmount
       THEN hpc' = "unmounted" /\ UNCHANGED hHolder
       ELSE Settle(hdb)
    /\ UNCHANGED <<pc, held, lfLinked, dev, link, hdb, hBefore>>

\* Its flock (or pidfd) wait ends once nothing blocks it; it returns, and
\* systemd counts the unit stopped.
HelperReturns ==
    /\ hpc = "waiting" /\ Blockers = {} /\ hpc' = "returned"
    /\ UNCHANGED <<pc, held, lfLinked, dev, mounted, link, hdb, hHolder,
                   hBefore>>

-----------------------------------------------------------------------------

Init ==
    /\ pc = [i \in Daemons |-> IF i = "A" THEN "serving" ELSE "none"]
    /\ held = [i \in Daemons |-> IF i = "A" THEN Resources ELSE {}]
    /\ lfLinked = [i \in Daemons |-> i = "A"]
    /\ dev = [i \in Daemons |-> IF i = "A" THEN "d1" ELSE None]
    /\ mounted = [i \in Daemons |-> i = "A"]
    /\ link = [d \in Devices |-> IF d = "d1" THEN "a" ELSE None]
    /\ hpc = "idle" /\ hdb = None /\ hHolder = None /\ hBefore = {}

Stop(i) == StopUnlinkLink(i) \/ StopUnlinkLockFile(i) \/ StopRelease(i)

Next ==
    \/ \E i \in Daemons :
         \/ Start(i) \/ Mount(i) \/ MakeLink(i) \/ Crash(i) \/ Stop(i)
         \/ \E r \in Resources : Release(i, r)
    \/ HelperOpens \/ HelperUnmounts \/ HelperReturns

Spec == Init /\ [][Next]_vars

\* Each process takes the steps it can; a crash may never come, and B and
\* C may never start.
FairSpec ==
    /\ Spec
    /\ \A i \in Daemons : WF_vars(Stop(i))
    /\ \A i \in Daemons : WF_vars(\E r \in Resources : Release(i, r))
    /\ WF_vars(HelperOpens) /\ WF_vars(HelperUnmounts)
    /\ WF_vars(HelperReturns)
    /\ WF_vars(Start("R")) /\ WF_vars(Mount("R")) /\ WF_vars(MakeLink("R"))

-----------------------------------------------------------------------------
(* Properties (README.md, "The instance model"). *)

OneHolder == \A d \in DBs : Cardinality(Holders(d)) <= 1

OwnerReleased == hpc = "returned" => "cache" \notin held["A"]

WaitsOnlyOnOwn ==
    hpc = "waiting" => Blockers \subseteq {"A"} \cup (Daemons \ hBefore)

HelperReturnedMeansFree ==
    hpc = "returned" /\ pc["R"] = "none" => Holders("a") = {}

RestartSucceeds == pc["R"] # "refused"

LinkedToOwn ==
    \A i \in Daemons : pc[i] = "serving" /\ mounted[i] => link[dev[i]] = Db[i]

\* Under FairSpec, every behavior gets to an R that serves, so the helper
\* never returning cannot make the invariants hold.
RestartHappens == <>(pc["R"] = "serving")
=============================================================================
