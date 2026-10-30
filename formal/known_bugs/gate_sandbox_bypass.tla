\* SPDX-License-Identifier: MIT
------------------------ MODULE gate_sandbox_bypass -------------------------
(***************************************************************************)
(* Known bug, not the code: a Bazel client in a lane's sandbox (bwrap,     *)
(* /tmp a tmpfs of its own) sees its own slots directory, not the host's.  *)
(* Two gates of weight 2 on the host's directory take its four units; the  *)
(* sandbox's gate (domain 2) takes two units of a budget of its own: 6     *)
(* units of work on 4. The fix is to bind /tmp/opencode/dcfs- bazel-slots  *)
(* into the lane (MC_gate_sandbox_bound.cfg). Expected: NoOverloadTimeout  *)
(* is violated.                                                            *)
(***************************************************************************)
EXTENDS MCgate
=============================================================================
