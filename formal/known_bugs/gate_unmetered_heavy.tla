\* SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
------------------------ MODULE gate_unmetered_heavy ------------------------
(***************************************************************************)
(* Known bug, not the code: an invocation the gate does not price that is  *)
(* heavy (an UNMETERED command, weight 0, that costs 2 units of work: a    *)
(* `cquery` of //..., or a nested `bazel test` that no gate sees). It runs *)
(* beside a gate of weight 2 on three units: 4 units of work on 3, so the  *)
(* client may time out from load, and the timeout is read as a red.        *)
(* Expected: NoOverloadTimeout is violated (a false red).                  *)
(***************************************************************************)
EXTENDS MCgate
=============================================================================
