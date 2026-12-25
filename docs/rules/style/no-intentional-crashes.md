---
id: rule-no-intentional-crashes
kind: local
mechanized: [//tools:banned_symbols_test, style_matcher:check_in_production, style_matcher:exit_after_failed_restore]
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

No `CHECK`, `LOG(FATAL)`, `assert`, `abort` or `exit` in production code: return
a `Status`, `RET_CHECK` an invariant, build fallibly in a static `Create`; a
crash needs russ's review.

<!-- background -->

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
- **There is one crash site, and russ approved it**
  (2026-12-17, row F1568). A restore of root's filesystem credentials that
  fails (`setfsuid`, `setgroups` or `setfsgid` after a backing call)
  leaves the calling thread running as the wrong user. russ: "Maybe we
  should just _Exit in case the call to change
  user fails?", then "I agree, and I permit this to be the only place in
  dcfs with an intentional crash. Keep in mind too that future dcfs changes
  may add other code during shutdown. Running as the wrong user is a huge
  risk in that case since we won't remember."; and on why: "It's that the
  calling thread itself is now poison because it's running as the wrong
  user, and must not touch the backing again." So the process ends at once
  and runs no destructor, `atexit` function or shutdown code, present or
  added later. The site is `ExitAfterFailedCredentialRestore` in
  `dcfs/as_caller.cc` (`[[noreturn, gnu::noinline]]`: it logs, calls
  `absl::FlushLogSinks` and `syscalls::_Exit(kMountExitFailure)`). The
  mechanism is `tools/banned_symbols.txt`: `_Exit` and the `syscalls::_Exit`
  wrapper are banned, with an `allow` for the wrapper's own object and one
  for that function in `as_caller`'s objects, so no other function of dcfs
  can call it; and `tools/style_matchers/exit_after_failed_restore.query`
  fails the build if that function does anything but log, flush the log
  sinks and `_Exit` (code added there would run as the wrong user). Every
  other site is banned: the null checks of dcfs's libfuse callbacks
  (`fuse_ops.cc`, deleted with them) were removed (1.10a),
  `FuseRequest::ReplyNone` refuses and logs a second reply,
  and `ForkSplit`'s parent returns the exit status that `ForkSplit`
  `_exit`s with. Any other fatal end of the daemon is a chain of failed
  `Status` returned up to and from `main()`, with no `exit` call (built
  by step 25.28d: a failed fsync of the cache's WAL ends the session loop
  with that failure, `SessionLoop::SetEndCheck`, and `RunDaemon` returns
  it after renaming the cache aside; russ, 2026-12-17: "because
  the runtime state of the program isn't corrupt (e.g. we're still the
  right user) we can do this by returning all the way up to and from
  main(). So no _Exit or exit() call. Only a chain of failed Status.").
- The third-party `abort` and `exit` paths in
  the shipped binary (Abseil's raw logging, symbolizer, fatal log message
  and flag parsing; libfuse's high-level API, signal, io_uring and mount
  helpers; libnuma) are `allow` lines in `tools/banned_symbols.txt`, each
  naming the object, why dcfs does not reach it, and russ's approval
  (2026-10-17).
