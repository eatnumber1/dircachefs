\* SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
----------------------- MODULE ident_nameless_estale -----------------------
(***************************************************************************)
(* Row F1628, a reader's finding (2026-12-24): a row forgotten on an       *)
(* ESTALE because the cache has no name of its object, so that nobody can  *)
(* be asked whether it is gone (StaleOrUnreadable since step 11.3b: "with  *)
(* no name at all the ESTALE is believed"). A live object loses its cached *)
(* name routinely: a crash's recovery drops the names in a dirty           *)
(* directory, and the one cached link of a file can go while another was   *)
(* never listed. The backing answers ESTALE for a live object that it      *)
(* cannot read (xfs, btrfs) or whose export is not loaded (NFS): the model *)
(* has the second, an outage.                                              *)
(*                                                                         *)
(* "nameless_estale_believed" in SubvolBugs. Expected: ServedWhileLive is  *)
(* violated: look a up (o1, row 1); the client takes its handle; the       *)
(* server goes out answering ESTALE; a request on row 1, whose name is not *)
(* cached, forgets the row; the server comes back: the client's handle of  *)
(* the live o1 is ESTALE.                                                  *)
(***************************************************************************)
EXTENDS MCident
=============================================================================
