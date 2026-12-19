# How dcfs is built

This page says what the project is trying to do and the stance every decision
is judged by. The rules (`docs/rules/`) are instances of it; when a rule is
silent, this page decides. Quotes are russ's.

## The goal

"Find a way I can trust the code an AI generates" (2026-10-24). dcfs is built
mostly by agents, so trust comes from verification that doesn't depend on
anyone's word, an agent's included.

## Real computer science, from first principles

"We're here to build software using real computer science. Not cargo cult onto
what other people do" (2026-10-30). A technique is adopted or ruled out by its
complexity, decidability, soundness and completeness, or by a measured cost.
What others do is at most evidence that something is feasible, never the
argument. When a trade-off is unknown, measure it instead of guessing. "Of
course, the agent can always propose a rule change. But pros, cons will help
judge if that's the right recommendation" (2026-11-05).

## Closure, not sampling

Ask for the closure: everything a test or check can detect, and everything it
can't. A finite number of runs never establishes what a nondeterministic test
can detect; an exhaustive argument (bounded, or inductive) does. Knowable beats
statistical: read the source instead of trusting N matching runs, and prefer
slow deterministic tests to fast nondeterministic ones.

The closure covers all the software dcfs's behavior depends on: "the syscall
boundary with the kernel is real, but also arbitrary. On the other side of that
boundary is more software. I want us reasoning in terms of the closure over all
software involved in dcfs. That includes sqlite, the kernel, etc." (2026-10-30).

## Simplifications are explicit

"If we need to make simplifications to fit within the time or space bounds of
reasonable computers, that's _fine_, but just saying 'it's the kernel so we
can't do that' is not a good reason" (2026-10-30). Every bound and abstraction
is stated as a bound, with what it costs in closure.

## Design is code, and documents are code

"Documents are code ... it's making design like code. This is also why I keep
pressing on using the formal model, because it is code for designs"
(2026-10-29). For a stateful or concurrent mechanism, the formal model is the
first draft of the design: its properties include the intent's liveness, its
environment includes every failure from incident history, and it is
cross-checked against the code it models by traces. A pure decision gets an
exhaustive account of its degenerate inputs. Rules and docs are code for
agents: precise, checked, and deleted when dead.

## Verify the product, keep the process small

Trust comes from verifying dcfs's code: tests, models checked against traces,
coverage, mutation testing and review. Prefer a check that makes a defect
impossible, or loud, over a reviewer's attention. Every defect that escapes
becomes a test or a model case.

The process that produces the code stays as small as it can be. "The foremen
are themselves relatively smart and relatively trustworthy" (2026-10-30), so
they use judgment where a mechanism would only stand in for it. When the
process fails, the first question is what to delete. A merge gate checks only
the change being merged, or a condition the session that merges can always
satisfy at once; anything else is a report, not a gate.

## A strong product before more product

"The philosophy here is that we need a strong product before we add more
product. Hence testing, modeling, and tooling before features" (2026-11-07).
Tests, models and tools come first because they are how the product is
verified, and "Tooling and tests saves us from maintenance headaches later"
(2026-10-19).

## The intent before the mechanism

State what a thing is for, and the costs that matter, before designing it. A
second occurrence of a problem class is a design trigger, not a patch.

## Know why a fence stands

"a reminder to apply chesterton's fence" (2026-11-18). Before proposing to
remove, widen or change a restriction, find out why it is there:
[Chesterton's fence](/docs/rules/process/chesterton-fence.md).

## Anyone can pick up the work

"We need to approach this project with the intent that someone else can check
out the repo and pick up work" (2026-10-30). Project knowledge lives in the
repository: plans, rulings, rules, notes and this page. Agents' private memory
holds only pointers into the repository, and facts about a person or a
machine.
