\* SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
-------------------- MODULE ident_subvol_zero_uuid_hash ---------------------
(***************************************************************************)
(* A subvolume whose root item holds an all-zero uuid given the hash of    *)
(* that uuid as its generation, as every other subvolume is, not the low   *)
(* 32 bits of its otransid (ZeroUuid): every such subvolume gets one       *)
(* generation, so two of them on one tree id in turn are one handle for    *)
(* two objects.                                                            *)
(*                                                                         *)
(* Put in by "zero_uuid_hash" in SubvolBugs. Expected:                     *)
(* HandlesResolveToTheirObject is violated: look a up (s1, generation 11,  *)
(* the hash of the zeros); the client takes its handle; stop; behind       *)
(* dcfs's back, s1 deleted and s3 made at a on its tree id, with another   *)
(* otransid; start: the client's handle of s1 decodes to s3.               *)
(***************************************************************************)
EXTENDS MCident
=============================================================================
