---
id: rule-error-handling-one-page
kind: local
mechanized: none
audience: [author, style-review]
strength: rule
section: 1.6
order: 10
layout: block
title: Error handling on one page
index: style
index_order: 340
index_text: Errors are `absl::Status`/`StatusOr` only, built with `StatusBuilder` and propagated with the short macros.
---

When a second call fails, code must return the first failure. Code must build
an errno of the backing filesystem with `ErrnoToStatus`. Code must build an
errno of dcfs with `ProducedErrnoToStatus`. A test must cover each error path.

<!-- background -->

**Error handling on one page** (distilled 2026-10-11 from the week's rulings;
each line points at the rule that carries it):
1. A `Status` is a message to the caller, who may inspect it and decide; that
   is its purpose. So anything the caller must not be able to override is
   not conveyed as a `Status`: a thread that now runs as the wrong user
   exits at once, the one crash dcfs has (1.6b); every other fatal end is a
   chain of failed `Status` returned up to `main()`. Status for the
   recoverable; never another crash.
2. A failure is handled where it is found, and its message is written
   there; the next thing starts after a blank line (1.6a). Undo is an
   `absl::Cleanup` beside the thing it undoes, cancelled at the commit point.
3. Two failures are never joined: return the first; the second is reported
   only when the first succeeded (1.6a, ruling 4).
4. No code handles a failure that cannot happen (1.10a). A failure that a
   configuration we may adopt makes possible is handled once, by the wrapper
   that owns the knowledge, which then returns a `Status` (1.5: `setfsuid`).
5. The errno a client sees is the backing's contract (1.12): dcfs forwards
   what the backing answered (`ErrnoToStatus`, logged at no level) and marks
   what it decided itself (`ProducedErrnoToStatus`, logged at ERROR); it
   never invents an errno for its own convenience, and atomicity promised by
   the syscall is kept however many internal retries that costs.
6. Every error path is tested as a happy path is (`AGENTS.md`, coverage;
   the `-Wl,--wrap` fakes), and a test asserts only what is under test:
   infrastructure failures in a test crash it (`CHECK_OK`), they are not
   test failures (1.6b). `CHECK_OK` for setup is a rule of thumb, not a
   firm ruling (russ, 2026-10-17: "I'll agree with the reviewer that it's a
   matter of taste. My rule about CHECK_OK for infrastructure was meant to
   be a rule-of-thumb rather than a firm ruling."): `ASSERT_THAT(...,
   IsOk())` on a setup line is also fine, reviewers flag neither, and
   nothing is converted for it.
7. The wrapper's signature says whether a call can fail (1.5): a `Status`
   return that the compiler will not let anyone drop, or no `Status` at all.
