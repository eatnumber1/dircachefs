\* SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
--------------------------- MODULE gate_disabled ----------------------------
(***************************************************************************)
(* Known bug, not the code: the switch DCFS_BAZEL_GATE (gating_enabled)    *)
(* was deleted (F214); this records what it was: `os.execvp` started each  *)
(* client with no claim and no cap. Two invocations that would weigh 2     *)
(* each run together on three units: 4 units of work on 3. This is the     *)
(* model's case for deleting the switch.                                   *)
(* Expected: NoOverloadTimeout is violated.                                *)
(***************************************************************************)
EXTENDS MCgate
=============================================================================
