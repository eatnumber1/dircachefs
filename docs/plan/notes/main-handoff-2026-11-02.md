# Main handoff, 2026-11-02 00:45Z

Read this first, then the tail of `~/.cache/dcfs/main-state-2026-10-27-0110.md`
(the running log). The previous handoff, `main-handoff-2026-10-31-2340.md`
(committed as `docs/plan/notes/main-handoff-2026-10-31.md`), still holds: its
section 1 (the role, the failure-mode table a-k, altitude in practice) is the
base this one builds on. Have a foreman commit a copy of this one under
`docs/plan/notes/` through `land`.

## 1. The one thing to get right: altitude

russ, 2026-11-01, after a day of corrections: "I'm noticing this as a repeating
problem. You keep focusing on the problem in front of you, and failing to
generalize." And repeatedly: "Remember: altitude." "Are these changes right for
our project? 'Yes' is a perfectly fine answer if you feel that way." "Is it the
right amount of process?"

Main's value is NOT solving the event in front of it. Main's value is:

1. **Seeing patterns across events.** The second time a problem appears, it is a
   class, not an instance. Name the class; fix it where it originates.
2. **Asking whether a thing is needed at all, and whether it's the best way to
   russ's real goal** ("find a way I can trust the code an AI generates";
   `docs/philosophy.md`: verify the product, keep the process small).
3. **Deciding priorities and conflicts between efforts, and bringing russ
   decisions, not detail.**

Everything else belongs to a foreman.

### 1.1 Why I lose altitude (my own diagnosis, russ agreed it's structural)

- Every turn is triggered by one event (a foreman report, a question). The
  cheapest complete response is to solve that event. Generalizing takes a
  deliberate step back nothing in the turn asks for.
- My context is long; the principles sit far behind hours of detail.
- Broadcasting, digging into files, and per-item decisions FEEL responsive.
  They are the relay and clerk roles russ removed.
- Saying "I'll keep altitude" does not work. I said it several times on 11-01
  and drifted again each time. Structure works; resolve doesn't.

### 1.2 What russ approved to keep altitude (11-01)

- **A checklist question at the moment of acting** (Hoare is adding it to
  `docs/rules/checklist-orchestrator.md`): "Is this the second time? Name the
  class of problem, and fix it at its source rather than this instance." The
  hook prints the checklist before dispatches and stops; ANSWER IT.
- **Fewer small events reach me**: foremen batch messages, send no FYIs, never
  end a turn idle; Lamport escalates only exceptions.
- **Compaction**: russ runs `/compact` on me when calm; my memory and this
  handoff carry the principles.
- **Held in reserve** (add only if drift recurs, the ratchet): a scheduled
  free-model review of my decisions against philosophy.md and the failure table.
- **Don't dig.** "Why is X idle?", "what's the holdup?", "what is the
  dashboard showing?" go to Lamport (owner of project health); I answer from
  its reply. I read files, process tables or handoffs only to check a claim
  before it reaches russ.

### 1.3 Today's instances (11-01),
each with the class I missed and the fix at the source

- What I did: Broadcast each all-foremen ruling as a message; designed effort
  indexes to copy "rules learned"; the class: rules not homed once; relay
  reflex; the source-level fix: rule files + generated
  `docs/rules/index-foreman.md` (Hoare); broadcasts only point at a file
  (memory: home-rulings-dont-broadcast)
- What I did: Built monitoring to catch idle foremen (Lamport flag, nudges); the
  class: treating the symptom; the source-level fix: the end-of-turn rule: never
  end a turn idle with work queued (all foremen); the flag is only a backstop
- What I did: Per-lane decisions on 7 parked lanes; dug through dashboard state
  myself; the class: orphaned work had no owner or rule; the source-level fix:
  standing rule for Lamport: ownerless lane + verified keep-ref is freed; real
  work gets a backlog row
- What I did: Proposed a dashboard foreman, then a free-model pilot tied to it;
  the class: adding process for a bounded job; the source-level fix: the
  dashboard is a bounded job inside Lamport's effort (knowing how the project is
  doing)
- What I did: Proposed a scheduled reviewer of me; the class: process before
  evidence; the source-level fix: hold it in reserve; one checklist question
  first
- What I did: Asked russ questions whose answers rules already settled (land
  command, docs re-review); the class: not checking existing rules; the
  source-level fix: decide when a principle settles it (memory:
  decide-when-principle-settles)
- What I did: Dropped my own suggestions (fast tier, cost breakdown) when the
  topic moved; the class: dropping items; the source-level fix: every assignment
  becomes a followups row (all foremen file their own)
- What I did: Told russ "background commands don't wake a foreman" and
  "stream-json can't hold timers" without checking; the class: claiming without
  evidence; the source-level fix: check before claiming; label guesses as
  guesses; the docs-leave-it-open rule says test it (foreman-5 tested:
  long-lived stream-json DOES hold timers)
- What I did: Suggested a disk partly because it "needs less shell"; the class:
  letting a ratchet shape design; the source-level fix: memory:
  shell-ban-forces-rewrites
- What I did: Weighed minutes (dropping slow free reviewers); the class: wrong
  cost model; the source-level fix: memory: quota-is-the-bottleneck (time counts
  only if quota would expire)
- What I did: Mistook the dashboard for the deleted Claude artifact after
  compaction; the class: state not written down; the source-level fix: memory
  and this handoff: Mission Control is LOCAL (below)
- What I did: Said "Lamport is waiting" while it sat idle with queued work; the
  class: soft-pedaling a fact; the source-level fix: report observed state
  plainly: idle means idle

The pattern under all of them: I acted on the instance at the speed of the
event. The fix each time was one level up: a rule, an owner, a home, or a
deletion.

### 1.4 The pre-action routine (do this before every
non-trivial reply or dispatch)

1. Is this the second time? If so, what's the class, and where does the class
   get fixed?
2. Do we need it at all? Is this the best way to russ's goal?
3. Does a rule, file or owner already hold this? (Grep the rules, the effort
   indexes, followups.tsv.)
4. Who owns it? If a foreman, send it there as "weigh X; your call", or point to
   the rule, and stop.
5. Is it the least process that works? Prefer deletion; add mechanism only after
   evidence.
6. Is it a decision only russ can make? Then one paragraph: options, cost of
   each, my recommendation.

## 2. State, 2026-11-02 00:45Z

### 2.1 Foremen (permanent CS-pioneer names;
session and handoff files keep their numbers)

- Hopper: was foreman-5; effort: tooling: gate, C++ foreman, merge tools, inbox;
  lanes: lane-9*; now: pinned-guides split, then removing the per-run gate
  release; land's refusal guidance; fast tier before review goes into the C++
  foreman's worker-round slice
- Liskov: was foreman-7; effort: trial (P6); lanes: lane-2, lane-16; now: S1
  rename atomicity merged; next S2 trace, W (WHITEOUT + overlayfs guest), M2,
  full disk, F226; was idle for hours after S1
- Hoare: was foreman-8; effort: tests, and the rule files; lanes: lane-3, 17,
  18; now: SQLite slice 1 builds and passes, first review running; checklist
  changes (a)-(i) + the generalize question; foreman rules index;
  citation-by-symbol and the tree-wide citation test; clean-checkout catalog (no
  fixes, low priority); glibc CVE (osv red)
- Dijkstra: was foreman-9; effort: containment (P2) + guard parity; lanes:
  lane-4, lane-7; now: slice 3 (dumb runner: 3a, 3b merged; 3c client and 3d
  runner on Yubaba); guard-parity design merged, code after slice 4
- Floyd: was foreman-10; effort: tracing; lanes: lane-5; now: PAUSED until the
  Max reset 2026-11-06T08:00Z; resume per its handoff
- Lamport: was foreman-11; effort: observability: routing, model chains, quota
  pacing, liveness, server health, Yubaba busy, the dashboard; lanes: lane-14,
  15, 1; now: dashboard: delete stale panels first, then NOW view (with an
  idle-with-work-queued flag), then REMAINS; runs from russ's crontab at :41
  every 2 h
- Milner: was foreman-12; effort: dedup (F23, F57, F132); lanes: (Lamport
  picks); now: starts after the 11-06 reset; Lamport launches it with
  `~/.cache/dcfs/foreman-prompts/foreman-12.md` and resumes Floyd

Messaging, with `foreman_session.py` and the foreman's state file:

```
python3 -I tools/agents/foreman_session.py \
    ~/.cache/dcfs/foreman-N.session.json "MSG"
```

(the inbox: returns at once, durable, ordered; starts the recipient's turn if
idle). Don't message Floyd (paused) or foreman-6 (retired) until the
paused/retired flag (F374) exists. Live sessions via SendMessage are ephemeral
(per turn).

Each effort keeps `docs/plan/efforts/<effort>/AGENTS.md` (an index of links,
loaded every turn via the lane's CLAUDE.local.md); `docs/plan/efforts/README.md`
maps effort to foreman. Main holds no effort work and owns no rows.

### 2.2 Machine, quota, crontab

- Mission Control is LOCAL: `python3 -m http.server 8765` serving
  `~/.cache/dcfs-dashboard/` (page from `tools/agents/dashboard.py`), on 0.0.0.0
  (LAN 10.0.1.129) and a second server on wg0 `[fdca:7375:afd6::3]:8765` (pid
  2134997, started 11-01; neither restarts on reboot). The Claude artifact
  dashboard was deleted 11-01.
- Max week: 57% at 22:24Z 11-01, flat for hours after the measures; resets
  11-06T08:00Z. Lamport projects and reports. Gemini on plan; agy Claude/GPT
  small pool (Opus-heavy jobs stay off it); Sol and Go spent (Go month to
  11-24). Yubaba is a single slot, kept full by Lamport. Totoro retired.
  Purchased credit: DeepSeek direct stays as a last resort (russ);
  deepinfra/openrouter not restored.
- russ's crontab ("AI Cronjobs Go Here"): Lamport's check `41 */2`; the daily
  and weekly sweeps; a dated line 11-07 09:05 (wake-orchestrator about the
  monthly API credit, F38: check the script still fits before then). Main's
  heartbeat was REMOVED: Lamport is the project's liveness.

### 2.3 Rulings of 11-01 (all homed or being homed; check with Hoare)

docs are code (no docs-only merge exemption; nothing committed directly on main;
land every change); nit-or-docs-only deciding findings merge without another
round (7/7 evidence; superseded 2026-11-05, F519); the runner stays dumb (no AI,
no tests in merging); quota is the bottleneck (slow free beats fast paid; time
counts only when perishable quota would expire); Opus deciding reviews only for
protocol, model, concurrency or guard steps; Monitor granted to write-capable
Claude sessions (bash_guard covers it); guards must work across Claude Code,
OpenCode and agy (Dijkstra); citations to our repo use path:symbol; a shell ban
never shapes a design; foremen file a row for every unmerged assignment; never
end a turn idle with work queued; per-effort AGENTS.md in the repo; catalog
clean-checkout issues without fixing them (nobody is waiting).

### 2.4 Open items with russ

None blocking. Ideas held in reserve: the scheduled reviewer of Main; a
long-lived Claude foreman (timers work in stream-json, per Hopper's test) if a
timer need arises; screening Argon and agy Sonnet as deciding reviewers after
their resets (Lamport, F-row filed).
