\* SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
------------------- MODULE ident_subvol_otransid_rollback -------------------
(***************************************************************************)
(* Row F1416's control for MC_ident_subvol_rollback.cfg: the generation of *)
(* every subvolume the low 32 bits of its otransid (row F1346's design of  *)
(* 2026-12-02, before russ chose the uuid's hash on 2026-12-04). A power   *)
(* loss takes back the create and the transaction with it, so a subvolume  *)
(* made next on the same tree id can get the same otransid, hence the same *)
(* nodeid and generation (fs/btrfs/ioctl.c:create_subvol, Linux v6.18,     *)
(* does not commit).                                                       *)
(*                                                                         *)
(* Put in by "otransid_generation" in SubvolBugs. Expected:                *)
(* HandlesResolveToTheirObject is violated: s1 made at a while dcfs runs;  *)
(* look a up; the client takes its handle; a power loss takes s1 back;     *)
(* start; s3 made on s1's tree id with s1's otransid: the client's handle  *)
(* of s1 is accepted and reaches s3.                                       *)
(***************************************************************************)
EXTENDS MCident
=============================================================================
