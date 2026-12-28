# Open work, grouped by problem

**History (2026-12-28).** The grouping of 2026-10-30. About 47 of the 149
rows it names are still open; P2, P3, P4 and P9 are about the foremen, whose
tooling was deleted on 2026-12-10. The rows themselves (`followups/`) are what
is kept up.

Status: Approved by russ 2026-10-30: active P1 (with P4's escape
recording carried inside it), P2, P3; next when capacity frees: P5,
P7; the rest waiting.
2026-10-30: russ approved deleting process (docs/philosophy.md, "Verify the
product, keep the process small"); P1-P3 restated as the moratorium-exit
conditions; P6 starts when they hold.


Main, 2026-10-30. All 211 open rows of docs/plan/followups/ at e8aa60e6
are grouped under 10 problems. Each problem is stated from intent, as an
outcome, not a mechanism. No row is left over (russ: a misfit means a missing
or misstated problem). A row that serves two problems is listed under its
main one. Proposed active: P1-P5. The rest stay visible and owned, and start
when an active problem finishes or russ swaps one in.

## Active (proposed)

**P1. Presubmit on the exact tree gates every merge; the large tier runs on
every push in CI and locally when idle; a failure gets an owner on the red
list and is fixed first.**
Intent: a merge is checked against the tree it lands on, and main's full tier
runs continuously. The large tier stops gating merges once foreman-5's D1
lands. The regime note (docs/plan/notes/test-regime-2026-10-29.md) is
superseded where it gates merges; its content fingerprints remain a possible
speed-up for the idle-time large tier. This is the first moratorium-exit
condition (russ, 2026-10-30).
Rows: F101 F114 F133 F139 F141 F163 F167 F186 F214 F218 F219 F220 F221 F223
F225 F229 F230 F231 F233 F234 F237 F238 F241 F246 F247 F250 F253 F264 F270
F271 F273 F275 F291 F298 F299 F224 F251.
Test speed and sizing (the regime's slice 6): F88 F173 F174 F175 F179 F180
F188 F191 F192 F217 F254 F304.

Fired triggers (2026-10-30), candidates to activate: F214 F218 F224 F304

**P2. Foremen don't step on each other.**
Intent: lanes are persistent, each with a warm Bazel cache; no per-step
worktrees. A foreman writes its own checkout and no other; main and other lanes
are read-only to it; it has a private /tmp and its own PID namespace; the gate
slots are shared and metered. This is the second moratorium-exit condition
(russ, 2026-10-30).
Rows: F87 F111 F118 F190 F202 F232 F269 F276 (and F293, allocated but not yet
in the file).
Deployment pending: the launcher is merged (bb686df1), but no agent runs
inside it yet. Workers and foreman sessions run inside lane_sandbox, with
main writes only through a host-side runner (russ, 2026-10-31: "I'd prefer
mechanization in this part to keep main clean and healthy"). Owner: foreman-7.

Fired triggers (2026-10-30), candidates to activate: F87

**P3. Each foreman merges its own work; Main sets priorities and brings
russ the decisions.**
Intent: a foreman merges its branches with merge_lane, and no other session
relays the merge. Main does not adjudicate refusals: a refusal belongs to the
branch's owner, and only rule changes come to russ. This is the third
moratorium-exit condition (russ, 2026-10-30).
The foreman moves from Python to C++, so dcfs's bar (test-first, QEMU tests,
coverage, warnings as errors, review) applies to it too; the port carries only
what survives the 2026-10-30 deletions.
Rows: F108 F245 F27 F66 F86 F130 F142 F166 F181 F203 F205 F243 F272 F274 F206
F105 F153 F159 F164 F165 F200 F210 F244 F248 F260 F261 F262 F268.

The port keeps the behavior of: F27 F66 F86 F130 F142 F166 F181 F203 F205 F243.

Fired triggers (2026-10-30), candidates to activate: none

**P4. We know which models write and which reviews let defects through.**
Intent: every post-merge defect is logged with its author run and the reviews
that passed it.
Rows: F107 F215.

Fired triggers (2026-10-30), candidates to activate: F107

**P5. Rules are code: checked where possible, condensed for agents, and each
failure cites its rule.**
Intent: an agent needs only short direction plus links, every mechanized
rule's check names its rule file, and the rule count stays within a budget.
Rows: F80 F193 F212 F213.

Fired triggers (2026-10-30), candidates to activate: none

**P6. dcfs behaves exactly like its backing, through errors, crashes and full
disks.**
The product. Active: the trial (russ, 2026-10-31), run by foreman-7: dcfs's
own rename tests first, then F226; russ decides on widening.
Rows: F317 F226 F39 F70 F134 F147 F148 F150 F151 F152 F160 F169 F176 F189
F279; F297 closes when russ widens or ends the trial.

Fired triggers (2026-10-30), candidates to activate: F148 F160 F226 F297

## Waiting (owned, visible, not started)

**P7. The models are the spec, checked against the real code.**
Intent: models of dcfs, and of the process mechanisms we keep that are
concurrent (bazel_gate, merge_lane's core, the lane launcher), checked against
traces (russ, 10-29).
Rows: F137 F149 F196 F289 F177 F182 F183 F184 F185 F265 F292.

Fired triggers (2026-10-30), candidates to activate: none

**P8. dcfs's code has no duplication, no dead code and no untested branch,
enforced by tools.**
Rows: F2 F61 F71 F79 F82 F112 F143 F146 F155 F187 F199 F228 F7 F15 F16 F23 F30
F57 F83 F84 F85 F100 F117 F132 F171 F172 F280 F287 F168.

Fired triggers (2026-10-30), candidates to activate: F7

**P9. Every pool's capacity is used for the work it fits, at a known cost,
without Main hand-balancing.**
Rows: F201.

Fired triggers (2026-10-30), candidates to activate: none

**P10. The plan and its queue say truthfully what's being done and why.**
Intent: a cap on active problems, rows attached to problems, and open versus
closed visible. This is today's row growth. Small, and partly delivered by
this grouping. Could fold into P3, since F244 generates queues from rows.
Rows: plus this grouping's own upkeep.

Fired triggers (2026-10-30), candidates to activate: none

## Notes
- Some rows are likely done or superseded and should be closed with
  evidence, not left open. For example, F272 is merged (73fde892..658a829e),
  and F289's row text was updated. A clerk pass checks each row against
  main's history. I haven't closed any.
- Today's new findings attach as evidence, with no new rows:
  - the notification-lock deadlock goes to P3;
  - the agy model-id failure and the "undecodable event" logging go to P3;
  - the empty CI listing goes to P1, under F299.
