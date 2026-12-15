\* SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
--------------- MODULE cap_kept_present_over_truncate ----------------------
(***************************************************************************)
(* Not the code: phase 1 of a truncate (an fset) keeps F's                 *)
(* security.capability record when it is present, as it keeps an absent    *)
(* one (the rule of DirCacheFS's side-effect xattrs, that only an absent   *)
(* capability needs no forget, bypassed: the plan that relied on the       *)
(* kernel removing it through the mount first).                            *)
(*                                                                         *)
(* Put in by CapPhase1 <- CapKeptUnlessUnknown. Expected: CacheNeverWrong  *)
(* (CapOK) is violated: a getxattr fills the capability present, an nfsd   *)
(* truncate (a SETATTR of the size alone, no killpriv:                     *)
(* fs/nfsd/vfs.c:__nfsd_setattr, Linux v7.3-rc7) reaches dcfs, whose       *)
(* ftruncate of the backing file removes it there (fs/open.c:do_truncate), *)
(* and the row still says present.                                         *)
(***************************************************************************)
EXTENDS MC

CapKeptUnlessUnknown(c) == IF c = "present" THEN "present" ELSE CapPhase1Code(c)
=============================================================================
