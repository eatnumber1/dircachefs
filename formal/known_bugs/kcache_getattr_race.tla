\* SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
------------------------ MODULE kcache_getattr_race -------------------------
(***************************************************************************)
(* The code before kcache-drops: a change through dcfs replies without    *)
(* dropping the kernel's cached attributes of the inodes it touched       *)
(* ("drop_after_change" off). A GETATTR in flight across it is answered   *)
(* with the old fields; fuse_dir_changed and fuse_update_ctime mark       *)
(* fields stale without moving attr_version, so the late install is       *)
(* accepted, clears the marks and sets the full timeout. (12.20a review,  *)
(* case 2.)                                                               *)
(*                                                                        *)
(* Put in by Fixes without "drop_after_change" (every other fix on), with *)
(* Gaps = {"getattr_race"}. Expected: KernelServesCurrent is violated:    *)
(* lookup, GETATTR of D sent (old fields), create (D's modify fields      *)
(* marked), the install.                                                  *)
(***************************************************************************)
EXTENDS kcache
=============================================================================
