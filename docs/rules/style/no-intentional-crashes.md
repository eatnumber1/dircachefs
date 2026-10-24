---
id: rule-no-intentional-crashes
kind: local
mechanized: [//tools:banned_symbols_test, style_matcher:check_in_production]
audience: [author, style-review, correctness]
strength: rule
section: 1.6b
order: 10
layout: block
title: No intentional crashes
index: code
index_order: 210
index_text: No intentional crashes: no `CHECK`, `LOG(FATAL)` or `abort()` in production (russ, 2026-10-09).
---

russ, 2026-10-09: "no intentional crashes. E.g. no use of `LOG(FATAL)` or
`CHECK` (`RET_CHECK` is ok because it doesn't crash). I understand the
necessity sometimes, but try hard to avoid it (for instance, another
style rule that's in an Abseil TOTW somewhere: don't call methods that
can fail inside constructors, instead add a static Create method). If
you _really_ feel you need a crash, bring it to me for review and I'll
consider on a case-by-case basis." (The rule lived only in plan step 25.9
until 2026-10-10; this section is it.)

- **Production code** (`dcfs/`, `bench/`, the shipped `tools/*.c`) has no
  `LOG(FATAL)`/`LOG(QFATAL)`, `CHECK*`, `QCHECK*`, `DCHECK*`, `abort()`,
  `assert()`, `std::terminate`, or an `exit()` standing in for an error
  return. A failure is a `Status`; an invariant is a `RET_CHECK`, which
  returns `kInternal`. Fallible construction is a static `Create`
  returning `StatusOr` (TotW #42, and the Google style guide's "Doing Work
  in Constructors").
- **Every remaining crash site is one russ approved**, listed in the
  allowlist of the check that finds it with his approval date and the
  reason; nothing else. No crash site of ours remains (25.9, 25.9b):
  `fuse_ops.cc`'s null checks were deleted (1.10a), `RestoreRoot` poisons
  the backing door (below), `FuseRequest::ReplyNone` refuses and logs a
  second reply, and `ForkSplit`'s parent returns the exit status that
  `ForkSplit` `_exit`s with. The third-party `abort` and `exit` paths in
  the shipped binary (Abseil's raw logging, symbolizer, fatal log message
  and flag parsing; libfuse's high-level API, signal, io_uring and mount
  helpers; libnuma) are `allow` lines in `tools/banned_symbols.txt`, each
  naming the object, why dcfs does not reach it, and russ's approval
  (2026-10-17).
