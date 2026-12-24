---
id: rule-adl-hooks-hidden-friends
kind: local
mechanized: style_matcher:adl_hook_not_hidden
audience: [author, style-review]
strength: rule
section: 1.2
order: 140
layout: bullet
title: ADL hooks are hidden friends
index: style
index_order: 880
index_text: Conventions derived from the tree, not ratified rules (the style guide's introduction calls them that): these texts had no marker, date or ruling before the split, so none is russ's ratified wording:
---

ADL hooks (`AbslStringify`, `AbslHashValue`, `operator<<`, `swap`) are hidden
friends: defined inside their class, in its namespace.

<!-- background -->

**ADL hooks** (`AbslStringify`, `AbslHashValue`, `operator<<`, `swap`)
are hidden friends: defined inside the class they belong to, in that
class's namespace, never in another namespace or file
(`FileHandle::AbslHashValue`, `file_handle.h:33`).
