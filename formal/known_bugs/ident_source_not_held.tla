\* SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
------------------------ MODULE ident_source_not_held -----------------------
(***************************************************************************)
(* A start that takes only its private clone of SOURCE's mount and no      *)
(* descriptor on SOURCE's own mount (TakeHold leaves srcHeld FALSE): the   *)
(* clone is another mount, so nothing keeps                                *)
(* SOURCE's busy and the host can unmount it while dcfs serves, against    *)
(* README.md's guard and systemd's unmount order. russ ruled on 2026-12-10 *)
(* "Keep it. Hold a descriptor on the original mount." (row F1346 step     *)
(* (d)); row F1346 step (b)(i) pins the kernel's side.                     *)
(*                                                                         *)
(* Put in by "no_source_hold" in SubvolBugs. Expected:                     *)
(* SourceBusyWhileServing is violated: behind dcfs's back, the host        *)
(* unmounts r1 at a, then SOURCE's mount, while dcfs runs.                 *)
(***************************************************************************)
EXTENDS MCident
=============================================================================
