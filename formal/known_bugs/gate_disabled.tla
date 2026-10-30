\* SPDX-License-Identifier: MIT
--------------------------- MODULE gate_disabled ----------------------------
(***************************************************************************)
(* Known bug, not the code: DCFS_BAZEL_GATE is not set (gating_enabled),   *)
(* so `os.execvp` starts each client with no claim and no cap. Two         *)
(* invocations that would weigh 2 each run together on three units: 4      *)
(* units of work on 3. This is the model's case for deleting the switch    *)
(* (F214). Expected: NoOverloadTimeout is violated.                        *)
(***************************************************************************)
EXTENDS MCgate
=============================================================================
