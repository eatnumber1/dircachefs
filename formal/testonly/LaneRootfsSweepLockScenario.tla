\* SPDX-License-Identifier: MIT
------------------- MODULE LaneRootfsSweepLockScenario -------------------
(***************************************************************************)
(* Selected executable schedules, NOT exhaustive proofs. The negative only *)
(* drops global admission: both current SH and all per-key EX remain valid. *)
(* The positive executes path reuse after a completed first sweep, then    *)
(* observes a busy global try in the otherwise dangerous stale-sweep gap.  *)
(***************************************************************************)
EXTENDS MClaneRootfs

ScenarioTrees == [a \in Actors |->
    CASE a = "l1" -> {1, 5} [] a = "l2" -> {2}
      [] a = "s1" -> {3} [] OTHER -> {4}]
Acquire(a, k) == << <<"sh", a, k>>, <<"ensure", a>> >>
Extract(a, t) == << <<"mkdir", a, t>>, <<"ensure", a>>, <<"ensure", a>>,
                   <<"ensure", a>>, <<"ensure", a>> >>
Begin(a, c) == << <<"global", a>>, <<"old_done", a>>,
                 <<"mkdtemp", a, c>> >>
RetireEnd(a) == << <<"retire_done", a>>, <<"unlock_key", a>> >>
FinishEmpty(a) == << <<"key", a, "b">>, <<"pass_done", a>>,
    <<"own", a>>, <<"rmdir", a>>, <<"own_done", a>>,
    <<"unlock_global", a>> >>

Prefix == Acquire("s1", "b") \o Extract("s1", 3)
    \o << <<"ensure", "s1">> >> \o Begin("s1", 1)
    \o Acquire("s2", "b") \o << <<"ensure", "s2">> >>
Builders == Acquire("l1", "a") \o Acquire("l2", "a")
    \o Extract("l1", 1) \o Extract("l2", 2)
    \o << <<"ensure", "l2">>, <<"ensure", "l2">>, <<"ensure", "l2">>,
          <<"ensure", "l1">>, <<"ensure", "l2">>,
          <<"release", "l1">>, <<"release", "l2">>,
          <<"key", "s2", "a">>, <<"retire", "s2", "a">> >>
    \o RetireEnd("s2")
    \o Acquire("l1", "a") \o Extract("l1", 5)
    \o << <<"ensure", "l1">>, <<"release", "l1">> >>

Calls == IF BugNoGlobal
    THEN Prefix
        \o << <<"global", "s2">>, <<"old", "s2">>, <<"rmdir", "s2">>,
              <<"old_done", "s2">>, <<"mkdtemp", "s2", 2>> >>
        \o Builders
        \o << <<"key", "s1", "a">>, <<"retire", "s1", "a">> >>
    ELSE Prefix
        \o << <<"key", "s1", "a">>, <<"retire", "s1", "a">> >>
        \o RetireEnd("s1") \o FinishEmpty("s1")
        \o Begin("s2", 2) \o Builders \o << <<"global", "s1">> >>

VARIABLE call
scenarioVars == <<sweepVars, call>>
ScenarioInit == SweepLockInit /\ call = 1
Dispatch(d) ==
    CASE d[1] = "sh" -> AcquireSH(d[2], d[3])
      [] d[1] = "ensure" -> EnsureStep(d[2])
      [] d[1] = "mkdir" ->
          TmpMkdir(d[2], d[3]) /\ UNCHANGED <<sweep, starts>>
      [] d[1] = "global" -> TryGlobal(d[2])
      [] d[1] = "old" -> OpenOld(d[2], "trash.P")
      [] d[1] = "old_done" -> OldDone(d[2])
      [] d[1] = "mkdtemp" -> CreateTrash(d[2], "trash.P", d[3])
      [] d[1] = "key" -> TryKey(d[2], d[3])
      [] d[1] = "retire" -> RetireEntry(d[2], d[3])
      [] d[1] = "retire_done" -> FinishRetire(d[2])
      [] d[1] = "unlock_key" -> UnlockKey(d[2])
      [] d[1] = "pass_done" -> PassDone(d[2])
      [] d[1] = "own" -> OpenOwn(d[2])
      [] d[1] = "rmdir" -> RemoveTrashParent(d[2])
      [] d[1] = "own_done" -> OwnDone(d[2])
      [] d[1] = "unlock_global" -> UnlockGlobal(d[2])
      [] d[1] = "release" -> ReleaseDependency(d[2])
      [] OTHER -> FALSE
ScenarioNext ==
    /\ call <= Len(Calls) /\ Dispatch(Calls[call]) /\ SweepLockNext
    /\ call' = call + 1
ScenarioSpec == ScenarioInit /\ [][ScenarioNext]_scenarioVars
                /\ WF_scenarioVars(ScenarioNext)
Completes == <> (call = Len(Calls) + 1)
=============================================================================
