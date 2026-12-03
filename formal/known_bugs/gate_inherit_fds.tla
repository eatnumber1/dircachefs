\* SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
-------------------------- MODULE gate_inherit_fds --------------------------
(***************************************************************************)
(* Known bug, not the code: the gate's first design. The Bazel client      *)
(* started with the lock descriptors (exec, or Popen without close_fds),   *)
(* and a server it started kept them after the client and the gate had     *)
(* gone (BugInheritFds). Bazel's ExecuteDaemon does not close descriptors  *)
(* it inherited (README, tools/agents, bazel_gate). Expected: NoLeakedUnit *)
(* is violated: the gate returns, the server holds the unit, and a gate    *)
(* that needs it never ends (EveryGateEnds).                               *)
(***************************************************************************)
EXTENDS MCgate
=============================================================================
