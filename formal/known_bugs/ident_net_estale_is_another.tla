\* SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
-------------------- MODULE ident_net_estale_is_another ---------------------
(***************************************************************************)
(* Row F1628: the start takes a row whose handle does not open for one of  *)
(* another backing. The errno does not say so: open_by_handle_at answers   *)
(* ESTALE for every failure of the filesystem's decode but ENOMEM          *)
(* (fs/fhandle.c:do_handle_to_path, Linux v6.12 and v6.18), and an NFS     *)
(* client's is a GETATTR (fs/nfs/export.c:nfs_fh_to_dentry), so a server   *)
(* that is starting again looks like another one.                          *)
(*                                                                         *)
(* Put in by SubvolBugs' "estale_is_another", with                         *)
(* MC_ident_net_same_root.cfg's constants. Expected:                       *)
(* RightSourceNotCalledAnother is violated: look a up (o1, row 1), a sync  *)
(* point, a power loss, after which the root is not current and SOURCE is  *)
(* mounted again; the server goes out; a start would try row 1, get        *)
(* ESTALE, and say that the cache is another server's.                     *)
(***************************************************************************)
EXTENDS MCident
=============================================================================
