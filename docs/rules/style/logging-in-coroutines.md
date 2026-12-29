---
id: rule-logging-in-coroutines
kind: local
mechanized: [style_matcher:awaits_in_log, style_matcher:errno_in_coroutine]
audience: [author, style-review]
strength: rule
section: 1.5
order: 65
layout: block
title: Logging in a coroutine
index: code
index_order: 1085
index_text: A log line in a coroutine has no co_await, and a coroutine does not read errno.
---

A log line must not contain `co_await`. A coroutine must not read `errno`.

<!-- background -->

**`LOG` works in a coroutine as it does elsewhere**, but for two things (russ,
2026-12-28: "How will absl logging macros work within coroutines?", and then
"build analyzers that enforce the rules you just listed"):

- The message exists from its `LOG` on, with the time of then. With a `co_await`
  among what it prints, the coroutine would keep it while others run.
- Other coroutines run on the thread during a wait, and each may set `errno`. So
  `PLOG` behind a `co_await` prints another's error. A coroutine never needs
  `errno`: what sets it is a syscall, which `co::syscalls` awaits and
  `co::Blocking` calls elsewhere, and both give a status.

Each line is also written at once, to a pipe or a disk that may be slow. A
program whose threads run coroutines has a `bedrock::BackgroundLog`
(`bedrock/background_log.h`), with which a `LOG` only copies its line.
