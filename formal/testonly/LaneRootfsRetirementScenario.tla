\* SPDX-License-Identifier: MIT
------------------ MODULE LaneRootfsRetirementScenario ------------------
(***************************************************************************)
(* Selected executable retirement controls, not exhaustive graphs. Bounds  *)
(* fund one builder and one sweeper, two trees and one trash container.     *)
(* Completion requires actual retirement/cleanup or a busy-key skip followed *)
(* by successful publication; a disabled selected prefix cannot pass.       *)
(***************************************************************************)
EXTENDS LaneRootfsRetirementMutants

CONSTANT Scenario
ASSUME Scenario \in {"inplace", "tmp"}

Acquire(a, k) == << <<"sh", a, k>>, <<"ensure", a>> >>
Extract(a, t) == << <<"mkdir", a, t>>, <<"ensure", a>>, <<"ensure", a>>,
                   <<"ensure", a>>, <<"ensure", a>>, <<"ensure", a>> >>
RetirementPrefix == Acquire("l1", "a") \o
    IF Scenario = "inplace"
    THEN Extract("l1", 1) \o << <<"release", "l1">> >>
    ELSE << <<"mkdir", "l1", 1>>, <<"ensure", "l1">> >>
Calls == RetirementPrefix \o Acquire("s1", "b") \o Extract("s1", 3)
    \o << <<"global", "s1">>, <<"old_done", "s1">>,
          <<"mkdtemp", "s1", 1>>, <<"key", "s1", "a">> >>
    \o (IF Mutation = "tmp"
        THEN << <<"retire", "s1", Tmp("l1", "a")>> >> ELSE << >>)
    \o (IF Scenario = "inplace"
        THEN << <<"retire", "s1", "a">>, <<"retire_done", "s1">>,
                <<"unlock_key", "s1">> >> ELSE << >>)
    \o << <<"key", "s1", "b">>, <<"pass_done", "s1">>, <<"own", "s1">> >>
    \o (IF Scenario = "inplace"
        THEN << <<"remove", "s1", "a">>, <<"remove", "s1", "a">>,
                <<"remove", "s1", "a">> >> ELSE << >>)
    \o << <<"rmdir", "s1">>, <<"own_done", "s1">>,
          <<"unlock_global", "s1">> >>
    \o (IF Scenario = "tmp"
        THEN << <<"ensure", "l1">>, <<"ensure", "l1">>,
                <<"ensure", "l1">>, <<"ensure", "l1">> >> ELSE << >>)

VARIABLE call
scenarioVars == <<sweepVars, call>>
ScenarioInit == SweepLockInit /\ call = 1
Dispatch(d) ==
    CASE d[1] = "sh" -> AcquireSH(d[2], d[3])
      [] d[1] = "ensure" -> EnsureStep(d[2])
      [] d[1] = "mkdir" ->
          TmpMkdir(d[2], d[3]) /\ UNCHANGED <<sweep, starts>>
      [] d[1] = "release" -> ReleaseDependency(d[2])
      [] d[1] = "global" -> TryGlobal(d[2])
      [] d[1] = "old_done" -> OldDone(d[2])
      [] d[1] = "mkdtemp" -> CreateTrash(d[2], "trash.P", d[3])
      [] d[1] = "key" -> RetirementTryKey(d[2], d[3])
      [] d[1] = "retire" -> RetirementEntry(d[2], d[3])
      [] d[1] = "retire_done" -> FinishRetire(d[2])
      [] d[1] = "unlock_key" -> UnlockKey(d[2])
      [] d[1] = "pass_done" -> PassDone(d[2])
      [] d[1] = "own" -> OpenOwn(d[2])
      [] d[1] = "remove" -> RemoveTrashPart(d[2], d[3])
      [] d[1] = "rmdir" -> RemoveTrashParent(d[2])
      [] d[1] = "own_done" -> OwnDone(d[2])
      [] d[1] = "unlock_global" -> UnlockGlobal(d[2])
      [] OTHER -> FALSE
ScenarioNext ==
    /\ call <= Len(Calls) /\ Dispatch(Calls[call]) /\ RetirementNext
    /\ call' = call + 1
ScenarioSpec == ScenarioInit /\ [][ScenarioNext]_scenarioVars
                /\ WF_scenarioVars(ScenarioNext)
Completes == <> (call = Len(Calls) + 1 /\
    IF Scenario = "inplace"
    THEN disk.root["a"] = None /\ disk.body[1] = "gone"
    ELSE disk.root["a"] = 1 /\ disk.body[1] = "frozen" /\
         actor["l1"].sh = Locks["a"])
=============================================================================
