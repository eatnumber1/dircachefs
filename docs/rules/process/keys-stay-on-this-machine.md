---
id: rule-keys-stay-on-this-machine
kind: local
mechanized: none
audience: [orchestrator, author, correctness]
strength: rule
purpose: A leaked key cannot be taken back (russ, 2026-12-22, on that reason: "correct").
who: [everyone]
applies_when: You handle a key, a cookie or any other credential, or output that may hold one.
section: no-trust-gate-bypass
order: 30
layout: bullet
title: Keys stay on this machine
index: process
index_order: 421
index_text: Keys stay on this machine: the credentials a cold boot needs and the screen answer keys alike (russ, 2026-11-04: "The keys MUST NOT leave this machine."); a credential russ installs under `~/.config/dcfs/` is used only through the tool built for it, read at each use, never printed, logged, copied or committed (russ, 2026-11-07, of the Console cookies; widened by Main the same day).
---

An agent must not print, log, copy or commit a credential. An agent must not
send a credential. A tool may send a credential to the service of the
credential. Only the tool of an installed credential may read the installed
credential.

<!-- background -->

**Keys stay on this machine** (russ, 2026-11-04, asked by Main where the
cold-boot state and the screen answer keys may live and whether the keys may
leave this machine at all: "The keys MUST NOT leave this machine. That part
can live outside the machine. A cold-boot will require providing its own
keys. For where the screen answer keys live, treat those as keys as well.
They stay on this machine, for now. I'll probably move them to a separate
repo at some point, but not now. Keep this noted though so we don't
forget."). It covers the credentials a cold boot needs and the screen answer
keys alike (Main's reading, 2026-11-07).
The cold-boot state may live outside the machine; a cold boot is given its
own keys. (Reading, not russ's or Main's words:) a key file
is never committed, pushed or stored off this machine (no remote, no backup
elsewhere). Reading a key is its use, not its leaving: an agent or scorer
may read it, and a tool may send a credential to the service it
authenticates to.

**russ's Console cookies are used only through the tool built for them**
(russ, 2026-11-07, of his Claude Console cookies:
"Make a tool that I can put my cookies in to read it. This won't be
bypassing any rules since it's my cookies and I'll be installing them.").
(Main's decision, 2026-11-07, widening it from the cookies to every such
credential:) a credential russ installs under `~/.config/dcfs/`, such as the
API key `~/.config/dcfs/anthropic.key` or the Console cookies
`~/.config/dcfs/anthropic-console.cookies`, is used only through the tool
built for it, which reads it at each use; it is never printed, logged,
committed or written to another file; sending it in a request to the
service it authenticates to is its use, and a test's fake credential is not
one. Today that is
`//tools:buildbuddy_log` (the BuildBuddy API key, which it reads from the
`--remote_header` or `--bes_header` option of `~/.bazelrc` at each run and
sends only to app.buildbuddy.io, in curl's configuration on curl's standard
input: never in an argument, an environment variable or a file). (Reading,
not russ's or Main's words:) no other code in this repository reads a
credential file under `~/.config/dcfs/`.
