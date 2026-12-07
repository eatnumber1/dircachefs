---
id: rule-step-review
kind: local
mechanized: none
audience: [orchestrator]
strength: rule
section: step-review
order: 10
layout: block
title: Step review
index: process
index_order: 80
index_with: dispatch-prompt
---

5. **Review** (the `dcfs-style-reviewer` subagent plus the orchestrator,
   in the lane; and a deciding `dcfs-reviewer` round on every step, by
   Opus or a model that meets `one-review-bar.md`; [one quality
   bar](/docs/rules/process/one-quality-bar.md)): before a step merges,
   its full diff is reviewed by `dcfs-style-reviewer` (russ, 2026-10-16:
   the per-step review he asked
   for on 2026-10-12; `dcfs-code-reviewer` existed only in the temporary
   orchestrator's harness), which enforces `AGENTS.md`, `docs/style.md` (including section 1.9's
   Comments & Documentation Standards), Abseil Tips of the Week, and the
   project invariants before the tooling derives a MERGE from its
   findings. The orchestrator runs the step's tests and the tier russ
   expects for the phase (see "Running tests").
   Each round's verdict is recorded by tree with `review_verdict.py record`,
   and land and merge_lane refuse a branch whose final tree has none that
   passes or no `dcfs-style-reviewer` verdict, whatever the size of the
   change (`tools/agents/README.md`, "review_verdict").
   Check:
   - the rules in `/AGENTS.md` (test first, fakes not mocks, test code
     out of production files, warnings, names as bytes, `third_party/`)
     and `/docs/style.md` (StatusBuilder helpers, flat namespaces,
     `syscalls::` call form, manpage-named wrappers only in `syscalls.h`,
     `enum class`, message wording, and the new Comments & Documentation
     Standards: Self-Explanatory Code First, Document Timeless Invariants /
     Deliberate Omissions / Subtle Caveats, and Ban Redundant
     Method-Name-Echoing Docstrings);
   - behaves like the backing, only faster (russ, 2026-10-17;
     `docs/design.md`, "Behave like the backing, only faster"): for each
     operation the diff touches ask "With dcfs not in the loop, what does
     the backing do for this operation, over time? Where does dcfs block,
     snapshot, retry or decide by its own rule where the backing would
     not? Does any buffer grow with directory or file size?"; a claim about what the backing, the kernel or POSIX promises
     cites its source (POSIX text, a man page, or the kernel code path)
     where it is written, and a native differential test backs it where it
     can be measured; a design decision with a real alternative is in the
     step's As built notes, and has a question row for russ ([every
     question to russ has a
     row](/docs/rules/process/russ-questions-ledger.md)) if it changes
     user-visible behavior or a guarantee;
   - the dcfs invariants: every cache/backing function takes `Context&`;
     no paths after startup (objects are reached by fd or handle; Phase 13
     opens names relative to a parent fd, which is still not a path); no
     database transaction spans a backing syscall; every syscall that can
     reach the backing filesystem (a backing fd, handle or name) is made
     in `backing.cc` (process-local syscalls may use `syscalls::` anywhere;
     russ, 2026-10-07); no globals or `thread_local`; every record that
     mirrors the backing filesystem follows the present/absent/unknown
     rule (from 26.2 these are also checked at run time by the checking
     build the small and medium tiers boot; the precise forms are in
     `docs/design.md` "Runtime invariant checks": the dirty set is NOT
     "equal to the unknown rows", and a held fd may coexist with a later
     writable open);
   - coverage of the new code (from Phase 7) and the TLA+ model updated if
     the protocol changed (from Phase 12);
   - docs updated (`docs/design.md`, `README.md`) and no drift from the
     plan; if the plan was wrong, the phase file is corrected in the same
     merge;
   - a change to start-up or shutdown is tested in `main.cc`'s order
     (the harness fixture's order hid 12.4b's probe running before the
     mount fds existed; one shared `backing::Startup()` for both);
   - for a new tool or check, the brief and plan entry name the mechanism
     and why the more authoritative options do not fit; a sign of
     re-deriving the model sends the step back to design
     ([`rule-survey-and-name-mechanism`](/docs/rules/process/survey-and-name-mechanism.md));
   - for a refactor slice (consolidation, extraction), that each name
     moved to a new home or a wider audience still fits it
     ([`rule-moved-names-redecided`](/docs/rules/process/moved-names-redecided.md));
   - every gate the step adds (a test or check whose job is to reject
     something) has a committed self-check with a known-bad fixture
     (Phase 26.1; `test/qemu/README.md` "Gates and their self-checks");
     a gate without one is a review finding.
