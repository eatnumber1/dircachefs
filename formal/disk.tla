\* SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
-------------------------------- MODULE disk --------------------------------
(***************************************************************************)
(* The backing disk's spindle, for the models that count its spin-ups      *)
(* (spinup.tla, writeback.tla): spun or idle, any I/O while it is idle a   *)
(* spin-up, with its cause. When it may go idle is each model's (DiskIdles *)
(* is the step alone).                                                     *)
(***************************************************************************)
EXTENDS Naturals

VARIABLES
    dev,        \* "spun" or "idle"
    spinups,    \* ghost: spin-ups so far (at most SatMax)
    causes      \* ghost: what spun it up

SatMax == 4
Sat(n) == IF n >= SatMax THEN SatMax ELSE n

\* A step that does I/O if `io`, for `cause`.
DiskIO(io, cause) ==
    /\ dev' = IF io THEN "spun" ELSE dev
    /\ IF io /\ dev = "idle"
       THEN /\ spinups' = Sat(spinups + 1)
            /\ causes' = causes \cup {cause}
       ELSE UNCHANGED <<spinups, causes>>

\* The disk's idle timer runs out.
DiskIdles == dev = "spun" /\ dev' = "idle" /\ UNCHANGED <<spinups, causes>>
=============================================================================
