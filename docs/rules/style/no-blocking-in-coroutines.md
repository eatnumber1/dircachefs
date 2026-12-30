---
id: rule-no-blocking-in-coroutines
kind: local
mechanized: [style_matcher:blocking_in_coroutine, repo_shape:blocking_steps]
audience: [author, style-review]
strength: rule
section: 1.5
order: 50
layout: block
title: No blocking call in a coroutine
index: code
index_order: 1080
index_text: A coroutine makes no blocking call: it awaits the wrapper of co::syscalls, or hands the call to co::Blocking.
---

A coroutine must not make a blocking call.

<!-- background -->

When a coroutine needs a syscall, the coroutine must await the syscall wrapper
of `co::syscalls`. When a coroutine needs a blocking call, the coroutine must
pass the blocking call to `co::Blocking`. When a coroutine makes a blocking call
on purpose, the coroutine must pass a reason to `bedrock::BlockOnPurpose`.
 **A coroutine does not block its thread** (russ, 2026-12-27: "We're going to
need a lot of tooling built around the coroutines library, e.g. to enforce that
co::syscalls is used instead of bedrock::syscalls. ... and also as much tooling
as possible to detect blocking calls"). One thread runs the coroutines of many
requests, so a call that waits in one of them stops them all, and nothing shows
it but the time that they take.

Three checks look for such calls, and each sees what the others cannot:

- The matcher `@bedrock//tools/style_matchers:blocking_in_coroutine.query` reads
  the body of each coroutine, tests included: a function of a namespace
  `syscalls` other than `co::syscalls`, a libc function that waits, a sleep, a
  lock. It judges a lambda in the body too, unless it is the call that
  `co::Blocking` or `co::OnRing` is given. - `blocking_calls_test`
  (`@bedrock//tools/blocking:blocking_calls.bzl`) follows what the coroutines of
  a library call, through every function that is built with it, and gives the
  path. A pointer that was stored elsewhere hides a call from it. -
  `misc-coroutine-hostile-raii` of clang-tidy refuses a lock that is held where
  a coroutine waits. A module adds its own types to the check's `RAIITypesList`:
  whatever the thread holds that the next coroutine must not find.

`bedrock::BlockOnPurpose("why", call)` (`bedrock/blocking.h`) is the one
exemption, for a call that is known to be short. All three know it, and it turns
RealtimeSanitizer off for the call. There is no allowlist to add a line to.

In dcfs, `co::Blocking` is for a step that has to stay on one thread, such as a
call with the credentials of the caller. russ, 2026-12-30: "We should be
creating coroutine syscall wrappers in ringwork and calling those instead of
writing them in dcfs". `repo_shape:blocking_steps` refuses any other use:
`tools/repo_shape_blocking_steps.txt` has the functions that may, each with its
reason.
