\* SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
----------------------------- MODULE subvol_pins -----------------------------
(***************************************************************************)
(* The attributes of the btrfs subvolumes below SOURCE, which dcfs serves  *)
(* as stub directories (the clone-of-SOURCE plan's slices S5a and S5d;     *)
(* russ, 2026-12-15, its Q3 refined: "Yes. Option 2."). README.md ("The    *)
(* pinned subvolume roots model") explains it; this comment says what is  *)
(* in it.                                                                  *)
(*                                                                         *)
(* A probe of a name that holds a subvolume (a listing, or a lookup of an  *)
(* unknown name) caches the name as refused, with a `subvolumes` row: the  *)
(* subvolume's identity and its root's attributes as the probe read them  *)
(* (SetRefused). Writes inside a subvolume never pass through dcfs *)
(* (it refuses them; the administrator's bind of the subvolume carries    *)
(* them), so the row's attributes go stale. dcfs therefore pins the root  *)
(* of each stub it hands out (DirCacheFS::PinnedRootStat): an O_PATH      *)
(* descriptor opened by the row's name and checked against the row's      *)
(* identity (PinBoundary) at the first entry or attribute reply, *)
(* kept from then until dcfs stops (DESTROY or a crash), through the      *)
(* kernel's FORGETs of the nodeid, and dropped sooner only when a request *)
(* finds the subvolume deleted, or finds it with no row (a listing found  *)
(* it gone). The pin is the same inode the writes reach, and, held, the   *)
(* host cannot evict it (drop_caches, memory pressure): so every reply's  *)
(* attributes are an fstat of it, and none reads the disk after the first *)
(* (russ, 2026-12-16: "Pin for dcfs's lifetime"; F1549).                  *)
(*                                                                         *)
(* Invariants (the PROPERTIES section): every reply carries the current   *)
(* attributes of the subvolume its nodeid stands for (AttrsLive); a pin   *)
(* is kept until dcfs stops or a request finds its subvolume dead or      *)
(* unlisted (PinsKept); no                                                 *)
(* reply answers for a subvolume whose row a listing dropped              *)
(* (UnlistedNotServed); no reply carries a deleted subvolume's           *)
(* attributes (DeadNotServed).                                            *)
(*                                                                         *)
(* Abstractions:                                                           *)
(*  - A subvolume is its own nodeid: its tree id is not handed out again  *)
(*    while dcfs's clone keeps the superblock mounted (lifetime.tla's     *)
(*    NodeidStable), and its generation is ident.tla's.                   *)
(*  - A root's attributes are a version, which a write inside it advances *)
(*    (Write, running or not). A deleted subvolume's root is not written  *)
(*    to again, and a descriptor held on it still fstats                  *)
(*    (kernel_facts_btrfs_subvol_test's B7).                              *)
(*  - A probe may come at any time (Probe): when a listing runs is        *)
(*    dcfs.tla's business, and more probes only add behaviours.           *)
(*  - Each request is one step; dcfs serves one at a time. The kernel's   *)
(*    lookups are counted exactly (lifetime.tla's LookupsExact).          *)
(*  - A pin's open that finds the name gone or holding another object is  *)
(*    ESTALE, and the code then marks the name unknown so that the        *)
(*    kernel's retry probes it: here that probe is a Probe step.          *)
(*  - The residue russ accepted (2026-12-15, widened 2026-12-16): a pin of *)
(*    a deleted subvolume that no request touches stays until the next    *)
(*    sweep or dcfs stops, its space allocated until then, as for any     *)
(*    process holding that                                                *)
(*    directory open (fs/btrfs/inode.c:btrfs_del_inode_from_root frees a  *)
(*    deleted root only when its last inode is gone). A request on its    *)
(*    name finds it dead and drops it (StaleCheck); a sync point's sweep  *)
(*    does too once its row is gone (Sweep). Each pin is one descriptor   *)
(*    of a subvolume dcfs has handed out: no more than those.             *)
(*  - A snapshot's placeholder is not pinned: btrfs makes it anew at each *)
(*    lookup that finds no dentry of it, from its parent and the time     *)
(*    then, and dcfs makes it the same way at each LOOKUP of its name,    *)
(*    keeping it in memory until the kernel forgets the nodeid            *)
(*    (DirCacheFS::PlaceholderAttr; russ, 2026-12-16). A bounded          *)
(*    simplification, not modelled: a walk of a name the kernel holds     *)
(*    makes a new one where btrfs finds the held one, and a descriptor    *)
(*    held on it then follows the newest lookup's instance.               *)
(*  - A subvolume renamed or replaced behind dcfs's back while its pin is *)
(*    held is not detected, as a plain directory renamed behind dcfs is   *)
(*    not (russ: only subvolumes may be modified behind it): a LOOKUP of *)
(*    its old name reuses the pin. A deleted one is (PinLive). Moved      *)
(*    subvolumes, a snapshot's placeholder and nested subvolumes are not  *)
(*    modelled.                                                            *)
(*                                                                         *)
(* A mountpoint (dcfs.mountpoints: a name of SOURCE's root that a mount  *)
(* is expected to cover; README "Binding a raw directory over its name")  *)
(* is never pinned: its LOOKUP and GETATTR are answered with an empty      *)
(* directory of dcfs's own (DirCacheFS::MountpointEntry), whose fixed      *)
(* attributes are not the subvolume's, so no reply here carries any; its  *)
(* contents are never listed. A deleted subvolume there is then never     *)
(* held (MountpointsNeverPinned), and no reply carries its attributes     *)
(* unpinned (AttrsLive). Names below a mountpoint (BelowMountpoint: the   *)
(* snapshots SnapRAID keeps in a plain `.snapraid`) are never probed or   *)
(* looked up: dcfs answers the mountpoint's listing and its lookups       *)
(* empty, never from the backing (DirCacheFS::ServeMountpoint), so none   *)
(* is pinned (NothingBelowPinned). A cache built before the option holds *)
(* their rows (Init, with dcfs stopped); the start with the option        *)
(* forgets them (Start; NoteMountpoint, ForgetBelow), so that an NFS      *)
(* handle of one (DecodeBelow) finds none.                                *)
(*                                                                         *)
(* The Bug* constants put back the code before slice S5d, or a change the *)
(* properties must catch; every real configuration sets them FALSE.       *)
(***************************************************************************)
EXTENDS Naturals, FiniteSets

CONSTANTS
    SubNames,      \* the names subvolumes may be at, 1..k: name m holds a
                   \* subvolume of its own at the start
    Subvols,       \* the subvolumes that may be made (each its own uuid)
    MaxWrites,     \* bound on the writes inside each subvolume
    MaxLookups,    \* bound on the kernel's lookup count of a nodeid
    MaxStops,      \* bound on DESTROYs and crashes
    Mountpoints,   \* the names dcfs.mountpoints names, a subset of SubNames
    BelowMountpoint, \* the names below a mountpoint's directory
    BugAttrsFromRow,       \* replies carry the row's attributes (no pin)
    BugPinDroppedAtForget, \* the last FORGET drops the pin (the code
                           \* before F1549)
    BugPinWithoutRow,      \* a pin answers after its row is gone
    BugNoSweep,            \* nothing drops the pin of a deleted subvolume
                           \* whose row is gone (no request names it: the
                           \* kernel forgot it)
    BugNoLivenessCheck,    \* a pin answers with no check that its root
                           \* lives (the code before russ's "Check on
                           \* each stat", 2026-12-15)
    BugMountpointPinned,   \* a mountpoint's LOOKUP pins its root, as any
                           \* stub's does
    BugMountpointServed,   \* a GETATTR of a mountpoint's nodeid is answered
                           \* with the subvolume's attributes from its row
                           \* (no pin), not dcfs's empty directory
    BugListsBelow,         \* a mountpoint's listing and lookups are read
                           \* from the backing, as any directory's
    BugNoForgetBelow       \* the start keeps the rows cached below a
                           \* mountpoint (no ForgetBelow)

None == "none"

ASSUME /\ SubNames = 1..Cardinality(SubNames)
       /\ Mountpoints \subseteq SubNames
       /\ BelowMountpoint \subseteq SubNames
       /\ Mountpoints \cap BelowMountpoint = {}
       /\ Cardinality(SubNames) <= Cardinality(Subvols)

\* The subvolumes at the start, one per name.
InitAt == CHOOSE f \in [SubNames -> Subvols] :
              \A m, n \in SubNames : f[m] = f[n] => m = n

\* A name's `subvolumes` row: the subvolume and the attributes its probe
\* read; NoRow while the name is not cached as refused.
NoRow == [s |-> None, a |-> 0]

VARIABLES
    at,       \* at[m]: the subvolume at name m on the backing, or None
    life,     \* life[s]: "unborn", "alive" or "dead" (deleted)
    attrs,    \* attrs[s]: the current attributes of s's root (a version)
    row,      \* row[m]: name m's subvolumes row (the database), or NoRow
    k,        \* k[s]: the kernel's lookups of s's nodeid
    pin,      \* pin[s]: dcfs holds a pin on s's root (DirCacheFS::pins_)
    opened,   \* opened[s]: dcfs pinned s's root in this run and has not
              \* found it dead or unlisted since (history)
    run,      \* "up" or "down" (after a DESTROY or a crash)
    stops,    \* DESTROYs and crashes so far (for the bound)
    stale,    \* a reply carried attributes that were not current (history)
    unlisted, \* a reply answered for a subvolume with no row (history)
    dead      \* a reply carried a deleted subvolume's attributes (history)

vars == <<at, life, attrs, row, k, pin, opened, run, stops, stale, unlisted,
          dead>>

TypeOK ==
    /\ at \in [SubNames -> Subvols \cup {None}]
    /\ life \in [Subvols -> {"unborn", "alive", "dead"}]
    /\ attrs \in [Subvols -> 0..MaxWrites]
    /\ row \in [SubNames -> [s : Subvols \cup {None}, a : 0..MaxWrites]]
    /\ k \in [Subvols -> 0..MaxLookups]
    /\ pin \in [Subvols -> BOOLEAN]
    /\ opened \in [Subvols -> BOOLEAN]
    /\ run \in {"up", "down"}
    /\ stops \in 0..MaxStops
    /\ stale \in BOOLEAN /\ unlisted \in BOOLEAN /\ dead \in BOOLEAN

Init ==
    /\ at = InitAt
    /\ life = [s \in Subvols |->
                 IF \E m \in SubNames : InitAt[m] = s THEN "alive"
                 ELSE "unborn"]
    /\ attrs = [s \in Subvols |-> 0]
    \* Below a mountpoint: the rows a cache built before the option holds
    \* (a listing of the directory then); dcfs is stopped, so that its
    \* start with the option comes first.
    /\ row = [m \in SubNames |->
                IF m \in BelowMountpoint THEN [s |-> InitAt[m], a |-> 0]
                ELSE NoRow]
    /\ k = [s \in Subvols |-> 0]
    /\ pin = [s \in Subvols |-> FALSE]
    /\ opened = [s \in Subvols |-> FALSE]
    /\ run = IF BelowMountpoint = {} THEN "up" ELSE "down"
    /\ stops = 0
    /\ stale = FALSE /\ unlisted = FALSE /\ dead = FALSE

Up == run = "up"

\* Subvolume s has a row (GetSubvolume finds one for its nodeid).
Listed(s) == \E m \in SubNames : row[m].s = s

-----------------------------------------------------------------------------
(* Replies.                                                                *)

\* A reply for s's nodeid carries attributes v (the history variables).
Served(s, v) ==
    /\ stale' = (stale \/ v # attrs[s])
    /\ unlisted' = (unlisted \/ ~Listed(s))
    /\ dead' = (dead \/ life[s] = "dead")

\* A pinned root is checked live before it answers (russ, 2026-12-15,
\* "Check on each stat, accept residue"): its handle reopens, from memory,
\* while the subvolume lives (CheckPinLive; kernel_facts_btrfs_
\* subvol_reads_test's
\* DecodingAPinnedRootsHandleReadsNothingAndSeesItsEnd).
PinLive(s) == life[s] = "alive" \/ BugNoLivenessCheck

\* The attributes of a reply for s, whose row is at m, and its pin after
\* it (DirCacheFS::StubEntry, PinnedRootStat): an fstat of the pin, once
\* it is checked live; with none, the root opened by m's name, checked
\* against the row's identity and pinned. A dead pin (StaleCheck) or a
\* name that holds another object or none is ESTALE: no reply (FALSE).
\* BugAttrsFromRow: the row's attributes, nothing pinned.
StubReply(s, m) ==
    IF BugAttrsFromRow
    THEN Served(s, row[m].a) /\ UNCHANGED <<pin, opened>>
    ELSE IF pin[s]
    THEN PinLive(s) /\ Served(s, attrs[s]) /\ UNCHANGED <<pin, opened>>
    ELSE /\ at[m] = s
         /\ pin' = [pin EXCEPT ![s] = TRUE]
         /\ opened' = [opened EXCEPT ![s] = TRUE]
         /\ Served(s, attrs[s])

\* A probe of name m (PopulateDirectory, ResolveName: SetRefused):
\* its row records what is there now; a name that holds no subvolume any
\* more loses it (schema.sql's dentries_unrefused, dentries_refused_deleted).
\* Never below a mountpoint (BugListsBelow: as anywhere).
Reached(m) == m \notin BelowMountpoint \/ BugListsBelow

Probe(m) ==
    /\ Up /\ Reached(m)
    /\ row' = [row EXCEPT ![m] = IF at[m] = None THEN NoRow
                                  ELSE [s |-> at[m], a |-> attrs[at[m]]]]
    /\ UNCHANGED <<at, life, attrs, k, pin, opened, run, stops, stale, unlisted,
                   dead>>

\* LOOKUP of name m cached as refused, or its READDIRPLUS entry: the stub
\* of its row's subvolume, handed out (ReplyEntry, Readdirplus). A
\* mountpoint's is dcfs's empty directory, which carries none of the
\* subvolume's attributes, and nothing is pinned
\* (DirCacheFS::MountpointEntry). BugMountpointPinned: as any stub's.
Lookup(m) ==
    /\ Up /\ Reached(m) /\ row[m].s # None /\ k[row[m].s] < MaxLookups
    /\ IF m \in Mountpoints /\ ~BugMountpointPinned
       THEN UNCHANGED <<pin, opened, stale, unlisted, dead>>
       ELSE StubReply(row[m].s, m)
    /\ k' = [k EXCEPT ![row[m].s] = @ + 1]
    /\ UNCHANGED <<at, life, attrs, row, run, stops>>

\* An NFS client's handle of the stub at name m below a mountpoint, which
\* the kernel decodes by its nodeid (LOOKUP of "." in it: SubvolumeEntry),
\* not through the mountpoint's listing: answered from the stub's row, as
\* any stub's LOOKUP. Elsewhere Lookup covers it.
DecodeBelow(m) ==
    /\ Up /\ m \in BelowMountpoint
    /\ row[m].s # None /\ k[row[m].s] < MaxLookups
    /\ StubReply(row[m].s, m)
    /\ k' = [k EXCEPT ![row[m].s] = @ + 1]
    /\ UNCHANGED <<at, life, attrs, row, run, stops>>

\* GETATTR of a stub the kernel holds (Getattr, EntryFor): ESTALE once no
\* row names it, and its pin goes. BugPinWithoutRow answers from the pin.
\* A mountpoint's: dcfs's empty directory, none of the subvolume's
\* attributes (DirCacheFS::ServeMountpoint); BugMountpointServed answers
\* the subvolume's from the row, as a stub without its pin would.
Getattr(s) ==
    /\ Up /\ k[s] > 0
    /\ IF \E m \in Mountpoints : row[m].s = s
       THEN IF BugMountpointServed
            THEN /\ \E m \in Mountpoints : row[m].s = s /\ Served(s, row[m].a)
                 /\ UNCHANGED <<pin, opened>>
            ELSE UNCHANGED <<pin, opened, stale, unlisted, dead>>
       ELSE IF Listed(s)
       THEN \E m \in SubNames : row[m].s = s /\ StubReply(s, m)
       ELSE IF BugPinWithoutRow /\ pin[s]
       THEN Served(s, attrs[s]) /\ UNCHANGED <<pin, opened>>
       ELSE /\ pin' = [pin EXCEPT ![s] = FALSE]
            /\ opened' = [opened EXCEPT ![s] = FALSE]
            /\ UNCHANGED <<stale, unlisted, dead>>
    /\ UNCHANGED <<at, life, attrs, row, k, run, stops>>

\* A request on a stub (a LOOKUP, a READDIRPLUS entry, a GETATTR) whose
\* pinned root's check finds it dead: the pin goes, the name is marked
\* unknown, and the reply is ESTALE (a READDIRPLUS lists the name plainly),
\* as the backing answers for a name that holds nothing now.
\* Accepted residue (russ, 2026-12-15, 2026-12-16): a pin of a deleted
\* subvolume that no request touches stays until a sweep or dcfs stops, and
\* keeps its space allocated until then, as any process holding the directory open
\* would.
StaleCheck(s) ==
    /\ Up /\ pin[s] /\ ~PinLive(s) /\ (k[s] > 0 \/ Listed(s))
    /\ pin' = [pin EXCEPT ![s] = FALSE]
    /\ opened' = [opened EXCEPT ![s] = FALSE]
    /\ UNCHANGED <<at, life, attrs, row, k, run, stops, stale, unlisted, dead>>

\* FORGET of n lookups (Forget, ForgetMulti): the pin stays, whichever
\* lookup was the last. BugPinDroppedAtForget: the last drops it.
Forget(s, n) ==
    /\ Up /\ 1 <= n /\ n <= k[s]
    /\ k' = [k EXCEPT ![s] = @ - n]
    /\ pin' = [pin EXCEPT ![s] = @ /\ (n < k[s] \/ ~BugPinDroppedAtForget)]
    /\ UNCHANGED <<at, life, attrs, row, opened, run, stops, stale, unlisted,
                   dead>>

\* The sweep of a sync point (DirCacheFS::SweepPins): a pin whose row is
\* gone, because a relisting or the cascade of its parent's inode row
\* dropped it after the kernel forgot the nodeid, so that no request names
\* it any more, is checked live, and goes if its subvolume is deleted. A
\* live subvolume's pin stays: a row made again derives the same nodeid.
Sweep(s) ==
    /\ ~BugNoSweep
    /\ Up /\ pin[s] /\ ~Listed(s) /\ ~PinLive(s)
    /\ pin' = [pin EXCEPT ![s] = FALSE]
    /\ opened' = [opened EXCEPT ![s] = FALSE]
    /\ UNCHANGED <<at, life, attrs, row, k, run, stops, stale, unlisted, dead>>

\* DESTROY, or a crash: the kernel lets go of every nodeid, and dcfs's
\* memory goes with its pins (Destroy clears pins_); the rows stay.
Stop ==
    /\ Up /\ stops < MaxStops
    /\ run' = "down" /\ stops' = stops + 1
    /\ k' = [s \in Subvols |-> 0]
    /\ pin' = [s \in Subvols |-> FALSE]
    /\ opened' = [s \in Subvols |-> FALSE]
    /\ UNCHANGED <<at, life, attrs, row, stale, unlisted, dead>>

\* The start forgets the rows below each mountpoint before it serves
\* (NoteMountpoint, ForgetBelow); BugNoForgetBelow keeps them.
Start ==
    /\ run = "down" /\ run' = "up"
    /\ row' = [m \in SubNames |->
                 IF m \in BelowMountpoint /\ ~BugNoForgetBelow THEN NoRow
                 ELSE row[m]]
    /\ UNCHANGED <<at, life, attrs, k, pin, opened, stops, stale,
                   unlisted, dead>>

-----------------------------------------------------------------------------
(* The host, running or not.                                               *)

\* A write inside a live subvolume (through the administrator's bind, or
\* the host's own path) changes its root's attributes.
Write(s) ==
    /\ life[s] = "alive" /\ attrs[s] < MaxWrites
    /\ attrs' = [attrs EXCEPT ![s] = @ + 1]
    /\ UNCHANGED <<at, life, row, k, pin, opened, run, stops, stale, unlisted,
                   dead>>

\* btrfs subvolume delete of the subvolume at m.
Delete(m) ==
    /\ at[m] # None
    /\ at' = [at EXCEPT ![m] = None]
    /\ life' = [life EXCEPT ![at[m]] = "dead"]
    /\ UNCHANGED <<attrs, row, k, pin, opened, run, stops, stale, unlisted,
                   dead>>

\* btrfs subvolume create at a free name m: a new subvolume.
Make(m) ==
    /\ at[m] = None /\ \E s \in Subvols : life[s] = "unborn"
    /\ LET s == CHOOSE s \in Subvols : life[s] = "unborn" IN
       /\ at' = [at EXCEPT ![m] = s]
       /\ life' = [life EXCEPT ![s] = "alive"]
    /\ UNCHANGED <<attrs, row, k, pin, opened, run, stops, stale, unlisted,
                   dead>>

-----------------------------------------------------------------------------

Next ==
    \/ \E m \in SubNames : Probe(m) \/ Lookup(m) \/ Delete(m) \/ Make(m)
                           \/ DecodeBelow(m)
    \/ \E s \in Subvols : Getattr(s) \/ StaleCheck(s) \/ Sweep(s)
                          \/ Write(s)
    \/ \E s \in Subvols, n \in 1..MaxLookups : Forget(s, n)
    \/ Stop \/ Start

\* The sweep is fair: a sync point follows a request (RunDueSyncPoint, the
\* first after each sync interval), so the fairness assumes requests keep
\* arriving; an idle dcfs holds the pin until the next request.
Spec == Init /\ [][Next]_vars /\ \A s \in Subvols : WF_vars(Sweep(s))

-----------------------------------------------------------------------------
(* Properties.                                                             *)

\* Every reply carries the current attributes of the subvolume its nodeid
\* stands for: a write inside it is seen at the next reply.
AttrsLive == ~stale

\* A pin, once taken, is kept until dcfs stops or a request finds its
\* subvolume dead or unlisted: the kernel's FORGETs do not drop it, so a
\* stat after the host evicted the inode reads no disk. At most one pin
\* per subvolume dcfs has pinned (a function of the subvolume).
PinsKept == \A s \in Subvols : opened[s] => pin[s]

\* A mountpoint's subvolume is never pinned, so deleting it frees it at
\* once, whatever dcfs was asked while its mount was missing.
MountpointsNeverPinned ==
    \A m \in Mountpoints : \A s \in Subvols : at[m] = s => ~pin[s]

\* Nothing below a mountpoint is pinned: a snapshot SnapRAID deletes there
\* is freed at once.
NothingBelowPinned ==
    \A m \in BelowMountpoint : \A s \in Subvols : at[m] = s => ~pin[s]

\* Once a listing found a subvolume gone (its row dropped), no reply
\* answers for it: the kernel's references to it get ESTALE.
UnlistedNotServed == ~unlisted

\* No reply carries the attributes of a deleted subvolume: once deleted,
\* the next request on its stub is answered as the backing answers.
DeadNotServed == ~dead

\* A deleted subvolume's pin that no row lists is dropped, though no request
\* names it (the kernel forgot the nodeid, and a relisting dropped the row):
\* its space is freed (btrfs_del_inode_from_root) and the descriptors do not
\* grow without bound. Needs the sweep's fairness: sync points come with
\* requests, so it holds while requests keep arriving, and an idle dcfs holds
\* the pin until the next request. A stop drops it too.
DeadUnlistedPinDropped ==
    \A s \in Subvols :
        [](pin[s] /\ life[s] = "dead" /\ ~Listed(s) => <>(~pin[s]))

=============================================================================
