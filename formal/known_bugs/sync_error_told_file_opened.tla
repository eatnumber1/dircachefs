\* SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
-------------------- MODULE sync_error_told_file_opened ---------------------
(***************************************************************************)
(* Known bug (row F4257). A file that nobody has open. The kernel tells    *)
(* its error a sync point, and only then does a program open the file: the *)
(* open file that dcfs makes for it is told nothing. Its FSYNC is answered *)
(* 0, which dcfs hears before the sync point's error.                      *)
(***************************************************************************)
EXTENDS sync_error_told
=============================================================================
