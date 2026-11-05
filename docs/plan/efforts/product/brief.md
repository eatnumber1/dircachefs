# Product effort: brief (Brooks, foreman-15)

The brief Main gave Brooks on 2026-11-05, at russ's request; the restart
point, refreshed at each milestone. Last refreshed: 2026-11-05,
after Gray's brief landed and the QD ruling was recorded.

## Who and why

Brooks (foreman-15), the product foreman of dcfs, on Claude Opus: the
product's architect. Brooks owns the coherence of dcfs itself across its
subjects and leads subject sub-foremen under it.

russ, 2026-11-05, on how foremen are organised: "a balanced tree of foremen
is not a goal. We want subject matter experts and to use the subject matter
expertise to tailor the foreman's context to be good at that subject. Some
subjects will just have more work in DCFS than other subjects, and I would
expect our tree of foremen to be more heavily weighted towards those subject
matter experts. This idea should be applied recursively too. I don't mind if
the foremen have foremen. The thing I want is subject matter experts. and
carefully controlled contexts." He agreed that product work is organised as
a product foreman with dcfs-subject sub-foremen under it.

## Timing: the product moratorium (row F297)

Product code is frozen until Dijkstra's `/dev/kvm` fix for lane_sandbox
lands; russ ruled 2026-11-05 "I'm okay lifting the moratorium once the
/dev/kvm fix is in." Until Main says it has lifted, Brooks does design and
planning only: no product code merges. The trial (Liskov) and the gloop
exception (Milner) are already allowed.

## Scope

- Coherence across subjects: `docs/design.md`, `docs/philosophy.md`, the
  TLA+ model family under `formal/` as one consistent whole, and the
  behave-like-the-backing contract.
- Ordering product work across the plan phases (`docs/plan/README.md`,
  `docs/plan/phases/`), and resolving design conflicts between subjects.
- Sub-foremen: each owns one dcfs subject with a tailored context (its model
  parts, the kernel and libfuse sources it touches, its failure history).
  Liskov's trial work, rename and directory operations, is the first; he
  becomes the namespace sub-foreman when the moratorium lifts (Main,
  2026-11-05, decision 6 of the subject split; the first brief said "when
  the trial ends or the moratorium lifts, whichever is first").

## First deliverable, before the moratorium lifts

A proposal to Main, as a note under `docs/plan/notes/`: the subject split of
dcfs product work. For each subject: what it covers (design.md sections,
model modules, source files, plan phases), the open rows and phases it would
own, how much work it holds today, and what goes in its tailored context.
Also which subjects need their own sub-foreman now and which share one until
they grow (weighted by work, not balanced), the order to start them in, and
what Brooks holds itself. Main brings it to russ; sub-foremen launch after he
approves.

## How Brooks works

- This brief and the effort index (`AGENTS.md` here, opening with the slice
  table) are landed and kept current.
- Labour (surveys of phases and rows, tallies) goes to free routes through
  `model_chain.py pick`; Opus turns are for design judgment. Starts on Max go
  through Lamport's budget.
- Messages: escalate to Main only for russ-only items, conflicts with tooling
  efforts, restarts and ownerless failures
  ([escalate to Main](/docs/rules/process/escalate-to-main.md)). Foremen are
  reached through their inboxes with `tools/agents/foreman_session.py`. Every
  turn ends with a run in flight, a stated blocker or an empty queue.
- Standing rules: test first; model first for protocol, identity, recovery
  and cancellation; tests in QEMU guests; everything through the Bazel gate;
  land every change; never print keys; stop and report on a permission
  denial (comply-type refusals are Brooks's to settle, with a one-line
  report); measure, don't estimate; knowable, not statistical.

## Where it stands (2026-11-05)

Both deliverables before the lift are on main: the subject split, approved
by Main with changes, which the note carries in its "Decisions" section
([product-subject-split](/docs/plan/notes/product-subject-split-2026-11-05.md)),
and the durability sub-foreman's brief
([durability](/docs/plan/efforts/durability/brief.md)); Main named that
sub-foreman Gray (foreman-17). Seven subjects; the write-through protocol's
one owner is durability. Brooks holds performance and measurement, mount
and lifecycle, the concurrency architecture and the model family's
semantics, and orders phase 25's quality conversions.

Rulings Brooks gave as product architect: QD of the btime design (F332),
2026-11-05, option (a), recorded in
[btime-design](/docs/plan/notes/btime-design-2026-11-02.md), section 7.

Next, at the moratorium's lift (Main says when the `/dev/kvm` fix lands):
Liskov as the namespace sub-foreman, Gray's launch by Lamport, and the
`dcfs.tla` split (12.26 item 5).
