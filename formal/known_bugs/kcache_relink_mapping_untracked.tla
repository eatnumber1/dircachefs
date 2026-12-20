\* SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
------------------- MODULE kcache_relink_mapping_untracked ------------------
(***************************************************************************)
(* Not the code: a half fix of kcache_relink_writer_untracked. The relink  *)
(* puts the object back in written_ (and records it unknown) only if a     *)
(* writer is open at the link, or it is still in written_ (a LINK of an    *)
(* O_TMPFILE file whose open is still open).                               *)
(*                                                                         *)
(* Put in by RelinkWritten <- WriterOnly. Expected: KernelServesCurrent is *)
(* violated: the O_TMPFILE file is mapped, closed (the mapping survives;   *)
(* the retirement takes its written_ entry) and linked with nothing open   *)
(* for writing; dcfs records its fields current with the full timeout,     *)
(* and a store through the mapping changes them unseen. So a relinked      *)
(* object must be a written file also when the writes were made before    *)
(* its removal by a writer that released before it: always, since every   *)
(* relinkable object was born with a writable open.                        *)
(***************************************************************************)
EXTENDS kcache

WriterOnly(o) == written[o] \/ wOpen[o]
=============================================================================
