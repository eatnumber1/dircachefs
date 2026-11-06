---
id: rule-comments-name-source
kind: local
mechanized: none
audience: [author, style-review]
strength: rule
section: 1.9
order: 60
layout: bullet
title: Code added for a reason names its source
slice: [facts]
index: style
index_order: 490
index_with: comments-self-explanatory
---

**Code added for a reason names its source**: the code that needs it
(`dir_cache_fs.cc:532`), the audit finding (`audit-tristate F1`,
`context.h:37`), the conformance case ("found via pjdfstest's chmod/02.t:
a name one byte past NAME_MAX got ENOENT ... instead of ENAMETOOLONG",
`backing.cc:1185`), the model step (`// Model: UnlinkPhase1's ENOENT
branch`, `dir_cache_fs.cc:836`), the follow-up row whose decision it carries
out (a bare id such as `F207`, whose row stays in
`docs/plan/followups.tsv`; Church, the rules foreman, 2026-11-06) or the
commit (`fuse_request_channel_
test.cc:1`: "Regression test for 0795d12").
