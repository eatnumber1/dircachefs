---
id: rule-failure-handled
kind: local
mechanized: [//tools:style_checks_test, //tools:style_matchers_test, style_matcher:failure_dropped]
audience: [author, style-review]
strength: rule
section: 1.6
order: 75
layout: block
title: A failure that can happen is handled
index: style
index_order: 395
index_with: status-messages
---

Code must handle each failure of a call. Code must not drop a failure with
`IgnoreError()`, a `void` cast or `.value_or()`.

<!-- background -->

Logged is `bedrock::LogIfFailed(call, "what is lost")`; decided on means compared
or branched on by its code. `IgnoreError()`, a cast to void, `std::ignore =`
and `.value_or(X)` of a `StatusOr`, and the result of a libc or syscall
function of `tools/raw_syscalls_names.txt` that is a statement of its own or
cast to void, drop it, and the matcher failure_dropped refuses them; a
`.value_or(X)` of a variable that a statement of the same block, or of one
around it, gives to `LogIfFailed` is logged, and passes. What the check cannot
see, and review must: a status stored and never asked, a log that stands after
the `.value_or(X)`, an `ok()` whose false branch returns another value, and an
error looked at for one errno with the others dropped. A scan for statuses
whose error nobody reads found 45 hits outside tests in `dcfs/`, about 4 of
them real, so there is no matcher for it.

One exception is russ's (below): a call that cannot fail. No form for it
exists yet. It comes with the first call that needs it, together with the
check of F4066 that the labels and tests it names exist and run; until then
no call is excused.

**A failure that can happen is handled** (russ, to Product, 2026-12-25: "I'd
like a rule, with a mechanical check, that if a function's type signature
allows failure, then failure is handled"). The occasion was `coarse_realtime`
in `bedrock/syscalls.cc`: first `clock_gettime(...).value_or(timespec{})`,
which dropped a status, then a bare `::clock_gettime(...)`, which drops an
int; both answer 1970 without a word.

The one exception (russ, the same day): "Actually, there's one case that I'll
allow zero error handling. If you can prove (e.g. with crux or exhaustively)
that the call can never fail, under any configuration of our code, and if a
dcfs binary running against a newer kernel than we're using will also not
cause it to start failing (e.g. by relying on a promise from the kernel
developers or similar)." And: "... oh also you'll need to pin that fact with a
kernel facts test."

What the check reads: `LogIfFailed` takes a non-empty string literal. The
exception, when its form comes, asks for all three grounds, each checked: a
proof that the call cannot fail under any configuration of our code (the
label of a target that runs before a submission or every night), a promise that
a newer kernel keeps it so (a man page and section, or a kernel file with its
version and no line), and the kernel-facts test that pins it on every kernel
we claim. A call of our own function needs the proof alone.

Clang's own checks cover part: a bare drop of a `Status` is a compile error
(`[[nodiscard]]`), and the configuration of `bugprone-unused-return-value`
(`CheckedReturnTypes`: clang's defaults, kept, with the absl types and the two
of `<charconv>`; no cast to void) and of
`bugprone-unused-local-non-trivial-variable` (a `Status` that is stored and
never mentioned) is held by fixtures in tools/style_matchers/tidy_bad.cc, so
a clang that changes its mind turns the test red. `std::optional` is no failure
by itself.
