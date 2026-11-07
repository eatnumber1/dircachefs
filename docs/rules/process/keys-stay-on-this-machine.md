---
id: rule-keys-stay-on-this-machine
kind: local
mechanized: none
audience: [orchestrator, author, correctness]
strength: rule
section: no-trust-gate-bypass
order: 30
layout: bullet
title: Keys stay on this machine and go through their tool
index: process
index_order: 421
index_text: Keys stay on this machine: the credentials a cold boot needs and the screen answer keys alike (russ, 2026-11-04: "The keys MUST NOT leave this machine."); a credential russ installs under `~/.config/dcfs/` is used only through the tool built for it, read at each use, never printed, logged, copied or committed (russ, 2026-11-07, of the Console cookies; widened by Main the same day).
---

**Keys stay on this machine** (russ, 2026-11-04, asked by Main where the
cold-boot state and the screen answer keys may live and whether the keys may
leave this machine at all: "The keys MUST NOT leave this machine. That part
can live outside the machine. A cold-boot will require providing its own
keys. For where the screen answer keys live, treat those as keys as well.
They stay on this machine, for now. I'll probably move them to a separate
repo at some point, but not now. Keep this noted though so we don't
forget."). It covers the credentials a cold boot needs and the screen answer
keys under `~/.cache/dcfs/screen-keys/` alike (Main's reading, 2026-11-07).
The cold-boot state may live outside the machine; a cold boot is given its
own keys. Moving the answer keys to a separate repository is a noted future
row, F635, not a decision. (Reading, not russ's or Main's words:) a key is
never committed, pushed, uploaded or copied off this machine; a credential
sent by its tool to the service it authenticates to is its use, not its
leaving.

**A credential russ installs under `~/.config/dcfs/` is used only through
the tool built for it** (russ, 2026-11-07, of his Claude Console cookies:
"Make a tool that I can put my cookies in to read it. This won't be
bypassing any rules since it's my cookies and I'll be installing them.").
(Main's decision, 2026-11-07, widening it from the cookies to every such
credential:) a credential russ installs under `~/.config/dcfs/`, such as the
API key `~/.config/dcfs/anthropic.key` or the Console cookies
`~/.config/dcfs/anthropic-console.cookies`, is used only through the tool
built for it, which reads it at each use; it is never printed, logged,
copied or committed. Today the tools are Erlang's API forwarder (the key,
read per request) and Erlang's meter for the API credit balance on the
Console billing page (the cookies, sent only to the Console). (Reading, not
russ's or Main's words:) no other code in this repository reads those
files.
