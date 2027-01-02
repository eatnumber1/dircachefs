\* SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
------------------------ MODULE sync_error_told_file ------------------------
(***************************************************************************)
(* Known bug (row F4257). The RELEASE of a file's last writer takes the    *)
(* error from the open file that all opens share. An FSYNC of a program    *)
(* that has the file open still is answered 0, which dcfs hears first.     *)
(***************************************************************************)
EXTENDS sync_error_told
=============================================================================
