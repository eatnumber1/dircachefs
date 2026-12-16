\* SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
------------------------------ MODULE MCident ------------------------------
(***************************************************************************)
(* The model-checking root module of the identity model (ident.tla):      *)
(* MC_ident*.cfg, known_bugs/ident_*.cfg and limitations/ident_*.cfg      *)
(* check this module. README.md, "The identity model", says what each     *)
(* checks.                                                                 *)
(***************************************************************************)
EXTENDS ident, TLC

CONSTANTS o1, o2, o3, o4, s1, s2, s3, s4, s5, p1, p2, r1, a, b

\* The directory at the start: a and b name o1 and o2; o3 is not created
\* yet, and gets o1's inode number (a recycling) once o1 is freed.
MCInitBName == (a :> o1) @@ (b :> o2)
\* o4 is on another backing (step 14.10's Swap): at a, with o1's inode
\* number and generation, so its handle is byte-identical to o1's (two
\* filesystems exported under one fsid number, or a replica). The only
\* file generation that is not unique, and only across backings; the
\* subvolumes' generations below may collide.
MCInoOf == (o1 :> 1) @@ (o2 :> 2) @@ (o3 :> 1) @@ (o4 :> 1) @@ (s1 :> 0)
           @@ (s2 :> 0) @@ (s3 :> 0) @@ (s4 :> 0) @@ (s5 :> 0)
           @@ (p1 :> 0) @@ (p2 :> 0)
MCGenOf == (o1 :> 1) @@ (o2 :> 2) @@ (o3 :> 3) @@ (o4 :> 1) @@ (s1 :> 4)
           @@ (s2 :> 4) @@ (s3 :> 5) @@ (s4 :> 6) @@ (s5 :> 7)
           @@ (p1 :> 0) @@ (p2 :> 0)
\* No other backing; the other backing (o4 at a).
MCNoSwap == (a :> None) @@ (b :> None)
MCSwapBName == (a :> o4) @@ (b :> None)

\* Every kind of evidence ext4, xfs and btrfs give for a regular file or a
\* directory.
AllEvidence == {"handle_gen", "getversion", "btime"}
\* What an NFS client gives (step 14.10, nfs_backing_test): the server's
\* generation inside the handle, enforced by the server's decode; no
\* FS_IOC_GETVERSION; the birth time only where the server's filesystem has
\* one, so not assumed.
NfsEvidence == {"handle_gen"}

\* Subvolumes (row F1346), with SubBase = 8 standing for 2^63: s1 and s2
\* have one generation on two tree ids (a hash collision of their uuids,
\* or one's hash equal to the other's otransid bits); s3 has s1's tree id,
\* handed out again after a remount, and another generation; s4 is a
\* third tree id and generation; s5's tree id is at or above SubBase
\* (refused; without the limit its nodeid wraps to 1).
MCTreeOf == (s1 :> 1) @@ (s2 :> 2) @@ (s3 :> 1) @@ (s4 :> 3) @@ (s5 :> 9)
\* s3 with s1's generation too: a collision of 32 bits of the hashes of
\* their uuids (a chance of 2^-32 per tree id reused), or two all-zero
\* uuids whose otransids agree in their low 32 bits.
MCGenOfCollide == [MCGenOf EXCEPT ![s3] = 4]
MCInitBNameSubvols == (a :> s1) @@ (b :> s2)
MCInitBNameShared == (a :> s1) @@ (b :> s4)
MCInitBNameWrap == (a :> o1) @@ (b :> s5)
MCInitBNameOneSubvol == (a :> s1) @@ (b :> None)
\* Files and subvolumes together (row F1416): o1 at a, s1 at b.
MCInitBNameFilesSubvols == (a :> o1) @@ (b :> s1)
\* Nothing at either name yet (row F1416: a subvolume made while dcfs runs).
MCInitBNameEmpty == (a :> None) @@ (b :> None)
\* Every subvolume in the directory (on SOURCE's filesystem); or, for the
\* decode's below-SOURCE check (the plan's slice S3, gap (ii)), s1 at a,
\* s2 beside SOURCE (outside it), s4 nested in s1.
MCSrcParent == [s \in Subvols |-> "src"]
MCDecodeParent == (s1 :> "src") @@ (s2 :> "out") @@ (s4 :> s1)
\* SOURCE's own subvolume (slice S5b's review): s1 at a, s3 the subvolume
\* SOURCE is the root of, s5 one SOURCE is a directory inside, on tree ids
\* 4 and 5 (servable with PlaceBase 16).
MCOwnParent == (s1 :> "src") @@ (s3 :> "self") @@ (s5 :> "above")
MCTreeOfOwn == [MCTreeOf EXCEPT ![s3] = 4, ![s5] = 5]
\* Two snapshot placeholders of nested subvolumes (the plan's B9), p1 at a
\* and p2 at b: no tree id or uuid; GenOf 0 is unused (their generation is
\* their row's).
MCInitBNamePlaceholders == (a :> p1) @@ (b :> p2)
\* p1 at a, and at b s1 on a tree id from PlaceBase - SubBase (4, with
\* PlaceBase 12) up but below SubBase: refused, or its nodeid 13 would be a
\* placeholder's.
MCInitBNamePlaceSubvol == (a :> p1) @@ (b :> s1)
MCTreeOfHigh == [MCTreeOf EXCEPT ![s1] = 5]
\* The host's mounts: none, or r1 on the directory at a.
MCNoMounts == (a :> None) @@ (b :> None)
MCMountAtA == (a :> r1) @@ (b :> None)
=============================================================================
