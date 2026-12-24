\* SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
-------------------- MODULE ident_net_root_alone_proves ---------------------
(***************************************************************************)
(* Row F1628, the design of 2026-10-17: on a network backing the start     *)
(* takes the root row's check (inode number, handle) as proof that the     *)
(* cache is this backing's. knfsd gives the root of an export the handle   *)
(* of its fsid alone (fs/nfsd/nfsfh.c:_fh_update, FILEID_ROOT, Linux v6.12 *)
(* and v6.18), root inode numbers are constants, and an NFS client has no  *)
(* generation and, before 6.17, no birth time: two servers whose exports   *)
(* both say fsid=0 have equal roots.                                       *)
(*                                                                         *)
(* Put in by SubvolBugs' "root_alone_proves", with                         *)
(* MC_ident_net_same_root.cfg's backing. Expected:                         *)
(* HandlesResolveToTheirObject is violated: look a up (o1, row 1); the     *)
(* client takes its handle; stop; the backing is swapped (o4 at a, with    *)
(* o1's handle bytes); start; the client's handle is accepted and decodes  *)
(* to o4.                                                                  *)
(***************************************************************************)
EXTENDS MCident
=============================================================================
