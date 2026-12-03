\* SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
------------------------ MODULE gate_sandbox_bypass -------------------------
(***************************************************************************)
(* Known bug, not the code: a Bazel client in a lane's sandbox (bwrap,     *)
(* /tmp a tmpfs of its own) sees its own slots directory, not the host's.  *)
(* A gate of weight 2 holds two of the host's three units; the sandbox's   *)
(* gate (domain 2) takes two units of a budget of its own: 4 units of work *)
(* on 3, and the same with the code's four units and more gates. The fix   *)
(* is to bind /tmp/opencode/dcfs-bazel-slots into the lane                 *)
(* (MC_gate_sandbox_bound.cfg). Expected: NoOverloadTimeout is violated.   *)
(***************************************************************************)
EXTENDS MCgate
=============================================================================
