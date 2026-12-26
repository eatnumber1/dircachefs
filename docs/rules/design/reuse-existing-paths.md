---
id: rule-reuse-existing-paths
kind: local
mechanized: none
audience: [author, style-review]
strength: rule
waits_for: [F171]
section: general-design
order: 10
layout: block
title: Reuse the paths you have; don't restate another component's rules
index: code
index_order: 305
index_text: Reuse the paths you have; don't restate another component's rules (russ, 2026-10-25).
---

When an existing code path handles a situation, code must not add a branch for
the situation. Code must not copy a limit or a policy of another component.

<!-- background -->

When a new situation can be handled by a code path that already exists
and is tested, route it there instead of adding a branch that detects the
situation. When another component (a library, the kernel, a service) owns
a limit or a policy, don't copy that limit into your own code to predict
its answer. Give it the true input and handle its response through the
path you already have for that response. The owner stays the single
source of truth, there's one less path to test, and when the owner's
rules change, your code follows without an edit. A cache remembers the
owner's answers; it does not copy the owner's deciders: a cached fact the
owner reported is the owner's answer, a copied limit or permission rule
predicts an answer the owner never gave. Asking must not have a side
effect that a refusal would not undo; where it would, decide first.

Why: russ, 2026-10-25, on dcfs's FUSE stack depth (follow-up F169 in
docs/plan/followups/): "I would set the real stack depth and let our
'passthrough rejected' path trigger instead." Then, on the same
question: "Stylistically, I'm thinking of two things: 1) reusing our
existing code paths for this new use case, and 2) forwards compatibility
is a very low priority, but is nice-to-have." He called it "our new style
rule" (2026-10-25) and answered "I agree" when asked whether it was the
right guidance. The conditions below are the author's reading of the
rule: the existing path must actually receive the case (the response
reaches it and is handled correctly there) and asking must not cost
meaningfully more than predicting would (if it does, remember the owner's
first answer rather than copy its rule).

The two sentences on caches and side effects above are the author's
reasoning. dcfs exists to answer without asking the backing, so
"ask the owner" read literally would contradict caching; the line is facts
versus policy. The audit's immutable-flag check in `DirCacheFS::OpenInode`
applied copied policy to facts (a writable open now asks the backing, F3096),
and a FIFO or device is not opened to
learn whether truncate fails (`ApplySize`, dcfs/backing.cc).

Weighing it against the I/O and syscall budgets (the author's reasoning, not
recorded as russ's agreement): an extra call that lands only on the refusal
path, and that the caller's own request would have made on the bare
backing, is the backing's own cost and acceptable. An extra call on the
success path is a meaningful cost the budgets exist to stop, and the answer
is to remember the owner's first answer, not to copy its rule. The effect
classes of backing calls that would make this checkable are follow-up F177
(docs/plan/followups/); the checks that would mechanize the rule are F170
and F171.

Worked example: dcfs declares its backing's real stack depth to libfuse
(max_backing_stack_depth) rather than checking it against the kernel's
FILESYSTEM_MAX_STACK_DEPTH; a declaration the kernel will not accept
leaves passthrough off (fs/fuse/inode.c:1434-1441, Linux v6.18) and
backing opens fail with EPERM (fs/fuse/backing.c:92-94), which the existing
passthrough-rejected path handles like ELOOP.
