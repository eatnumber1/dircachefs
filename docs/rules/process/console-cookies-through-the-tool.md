---
id: rule-console-cookies-through-the-tool
kind: local
mechanized: none
audience: [orchestrator, author, correctness]
strength: rule
section: no-trust-gate-bypass
order: 30
layout: bullet
title: russ's Console cookies only through their tool
index: process
index_order: 421
index_text: russ's Claude Console cookies are read only by the tool made for them (russ, 2026-11-07: "Make a tool that I can put my cookies in to read it. This won't be bypassing any rules since it's my cookies and I'll be installing them."); agents never print or copy them.
---

**russ's Claude Console cookies are read only through the tool made for
them** (russ, 2026-11-07: "Make a tool that I can put my cookies in to read
it. This won't be bypassing any rules since it's my cookies and I'll be
installing them."). The tool is Erlang's meter for the API credit balance on
the Claude Console billing page; russ installs the cookies himself, at
`~/.config/dcfs/anthropic-console.cookies`. An agent uses those cookies only
by running that tool. It never prints, copies, logs or sends them, and no
other program reads that file.
