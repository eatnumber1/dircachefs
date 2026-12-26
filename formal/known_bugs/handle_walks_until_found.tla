\* SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
---------------------- MODULE handle_walks_until_found ----------------------
(***************************************************************************)
(* Known bug: the first lookup ends the note, and the kernel, which has a  *)
(* dentry of the name, sends two.                                          *)
(***************************************************************************)
EXTENDS handle_walks
=============================================================================
