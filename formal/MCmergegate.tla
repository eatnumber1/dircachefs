\* SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
----------------------------- MODULE MCmergegate -----------------------------
(***************************************************************************)
(* The merge gate model's configurations (MC_mergegate*.cfg) name its      *)
(* constants by these: TLC's configuration language has no functions.      *)
(*                                                                         *)
(* Five steps and two targets: `fix` fixes t1 and affects both; `own`     *)
(* fixes t2 and affects t2; `aff` fixes nothing and affects t1; `glob`    *)
(* changes a global input and affects nothing; `doc` is docs-only and      *)
(* affects t1.                                                             *)
(***************************************************************************)
EXTENDS mergegate

MSteps == {"fix", "own", "aff", "glob", "doc"}
MTargets == {"t1", "t2"}
MAffects == [s \in MSteps |->
    CASE s = "fix" -> {"t1", "t2"}
      [] s = "own" -> {"t2"}
      [] s = "aff" -> {"t1"}
      [] s = "glob" -> {}
      [] s = "doc" -> {"t1"}]
MGlobal == [s \in MSteps |-> s = "glob"]
MDocs == [s \in MSteps |-> s = "doc"]
MFixes == [s \in MSteps |->
    CASE s = "fix" -> {"t1"}
      [] s = "own" -> {"t2"}
      [] OTHER -> {}]
=============================================================================
