---
id: rule-adl-hooks-hidden-friends
kind: local
mechanized: none
audience: [author, style-review]
strength: rule
section: 1.2
order: 140
layout: bullet
title: ADL hooks are hidden friends
---

**ADL hooks** (`AbslStringify`, `AbslHashValue`, `operator<<`, `swap`)
are hidden friends: defined inside the class they belong to, in that
class's namespace, never in another namespace or file
(`FileHandle::AbslHashValue`, `file_handle.h:33`).
