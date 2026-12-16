\* SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
-------------------- MODULE ident_decode_own_subvolume ---------------------
(***************************************************************************)
(* The decode without its refusal of a root on SOURCE's own st_dev (the    *)
(* plan's slice S5b, as its review found it missing from the model): when  *)
(* SOURCE is a subvolume's root, a handle a client builds for that tree id *)
(* opens SOURCE through the clone, and its ".." is SOURCE itself           *)
(* (fs/namei.c:follow_dotdot, in_root, Linux v6.18), on SOURCE's st_dev,   *)
(* so the one step of ".." takes it for below SOURCE; dcfs would serve the *)
(* root directory at a second nodeid.                                      *)
(*                                                                         *)
(* Put in by "no_own_check" in SubvolBugs. Expected: OnlySourceDecoded is  *)
(* violated: the client presents its built handle of s3, SOURCE's own;     *)
(* LOOKUP(nodeid, ".") answers with s3.                                    *)
(***************************************************************************)
EXTENDS MCident
=============================================================================
