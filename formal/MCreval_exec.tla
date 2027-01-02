\* SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
---------------------------- MODULE MCreval_exec ----------------------------
(***************************************************************************)
(* The root module for model checking reval_exec.tla. README.md, "An exec *)
(* beside a writer", says what each configuration checks.                  *)
(***************************************************************************)
EXTENDS reval_exec, TLC

\* The handles of writers are interchangeable. (Safety only.)
WriterSymmetry == Permutations(Handles \ {Exec})
=============================================================================
