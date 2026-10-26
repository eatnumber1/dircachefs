\* SPDX-License-Identifier: MIT
------------------------------- MODULE MCgate -------------------------------
(***************************************************************************)
(* The gate model's configurations (MC_gate*.cfg) name the weights of the  *)
(* gates by one of these: TLC's configuration language has no tuples.      *)
(***************************************************************************)
EXTENDS gate

W22 == <<2, 2>>
W221 == <<2, 2, 1>>
W211 == <<2, 1, 1>>
W20 == <<2, 0>>
W2211 == <<2, 2, 1, 1>>

\* No gate starts another, and gates 3 and 4 are started by 1 and 2.
Z2 == <<0, 0>>
Z3 == <<0, 0, 0>>
Z4 == <<0, 0, 0, 0>>
N2211 == <<0, 0, 1, 2>>
=============================================================================
