\* SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
----------------------- MODULE names_below_untold_data ----------------------
(***************************************************************************)
(* A native program, below a name of dcfs.mountpoints, writes to a file,   *)
(* and the write fails later. The kernel tells the program, and says no    *)
(* more of it to a sync point's fsync (errseq_t), which clears the mark    *)
(* that says data changed (2). If the link below then goes and the file's  *)
(* link outside is recorded, a power loss leaves the file as the disk has  *)
(* it, and the cache with the size it had.                                 *)
(*                                                                         *)
(* Not so with Hears (MC_names_below_hears.cfg), or where the mark is the  *)
(* highest (MC_names_below_untold.cfg): there no sync point clears it.     *)
(* Expected: ServedIsTrue is violated.                                     *)
(***************************************************************************)
EXTENDS names_below
=============================================================================
