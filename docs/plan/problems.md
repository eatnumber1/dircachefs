# Open work, grouped by problem

Status: Approved by russ 2026-10-30: active P1 (with P4's escape
recording carried inside it), P2, P3; next when capacity frees: P5,
P7; the rest waiting.
2026-10-30: russ approved deleting process (docs/philosophy.md, "Verify the
product, keep the process small"); P1-P3 restated as the moratorium-exit
conditions; P6 starts when they hold.


Main, 2026-10-30. All 211 open rows of docs/plan/followups.tsv at e8aa60e6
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
Rows: F101 F114 F133 F139 F141 F144 F163 F167 F181 F186 F214 F218 F219 F220
F221 F223 F225 F229 F230 F231 F233 F234 F237 F238 F241 F246 F247 F250 F253
F264 F270 F271 F273 F275 F277 F281 F282 F283 F291 F298 F299 F303 F224 F251.
Test speed and sizing (the regime's slice 6): F88 F173 F174 F175 F179 F180
F188 F191 F192 F217 F254 F304.

Fired triggers (2026-10-30), candidates to activate: F144 F181 F214 F218 F224
F303 F304

**P2. Foremen don't step on each other.**
Intent: a foreman writes its own checkout and no other; main and other lanes
are read-only to it; it has a private /tmp and its own PID namespace; the gate
slots are shared and metered. This is the second moratorium-exit condition
(russ, 2026-10-30).
Rows: F207 F289 F68 F87 F111 F118 F142 F190 F202 F222 F232 F269 F272 F274
F276 F278 F288 F290 (and F293, allocated but not yet in the file).

Fired triggers (2026-10-30), candidates to activate: F87

**P3. Each foreman merges its own work; Main sets priorities and brings
russ the decisions.**
Intent: a foreman merges its branches with merge_lane, and no other session
relays the merge. Main does not adjudicate refusals: a refusal belongs to the
branch's owner, and only rule changes come to russ. This is the third
moratorium-exit condition (russ, 2026-10-30).
Rows: F108 F187 F206 F302 F2 F3 F27 F28 F32 F33 F37 F38 F45 F55 F56 F66 F86
F102 F105 F130 F143 F153 F159 F162 F164 F165 F166 F200 F203 F205 F209 F210
F227 F235 F239 F240 F243 F244 F245 F248 F260 F261 F262 F268 F120 F121.

Fired triggers (2026-10-30), candidates to activate: F56 F130 F205 F302

**P4. We know which models write and which reviews let defects through.**
Intent: every post-merge defect is logged with its author run and the reviews
that passed it.
Rows: F5 F6 F24 F42 F107 F157 F158 F211 F215 F216.

Fired triggers (2026-10-30), candidates to activate: F107

**P5. Rules are code: checked where possible, condensed for agents, and each
failure cites its rule.**
Intent: an agent needs only short direction plus links, every mechanized
rule's check names its rule file, and the rule count stays within a budget.
Rows: F300 F301 F71 F79 F80 F82 F109 F112 F146 F155 F156 F161 F193 F199 F212
F213 F228.

Fired triggers (2026-10-30), candidates to activate: F300 F301

**P6. dcfs behaves exactly like its backing, through errors, crashes and full
disks.**
The product. It starts when P1, P2 and P3 hold (the moratorium exit, russ,
2026-10-30). Its first step is dcfs's own rename tests, then F226.
Rows: F226 F39 F9 F70 F134 F137 F147 F148 F149 F150 F151 F152 F160 F169 F176
F189 F196 F279; F297 closes when the three conditions above hold.

Fired triggers (2026-10-30), candidates to activate: F148 F160 F226 F297

## Waiting (owned, visible, not started)

**P7. The models are the spec, checked against the real code.**
Intent: models of dcfs, and of the process mechanisms we keep that are
concurrent (bazel_gate, merge_lane's core, the lane launcher), checked against
traces (russ, 10-29).
Rows: F170 F177 F182 F183 F184 F185 F265 F292.

Fired triggers (2026-10-30), candidates to activate: none

**P8. dcfs's code has no duplication, no dead code and no untested branch,
enforced by tools.**
Rows: F7 F15 F16 F23 F30 F57 F83 F84 F85 F100 F117 F132 F171 F172 F280 F284
F285 F286 F287 F168.

Fired triggers (2026-10-30), candidates to activate: F7 F117 F168

**P9. Every pool's capacity is used for the work it fits, at a known cost,
without Main hand-balancing.**
Rows: F12 F48 F51 F73 F75 F76 F90 F103 F116 F119 F131 F145 F154 F201 F252.

Fired triggers (2026-10-30), candidates to activate: F73 F75 F103

**P10. The plan and its queue say truthfully what's being done and why.**
Intent: a cap on active problems, rows attached to problems, and open versus
closed visible. This is today's row growth. Small, and partly delivered by
this grouping. Could fold into P3, since F244 generates queues from rows.
Rows: F106 F26, plus this grouping's own upkeep.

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
