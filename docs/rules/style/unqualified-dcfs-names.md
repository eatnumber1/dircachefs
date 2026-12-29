---
id: rule-unqualified-dcfs-names
kind: local
mechanized: style_matcher:dcfs_qualified_inside_dcfs
audience: [author, style-review]
strength: rule
section: 1.3
order: 20
layout: block
title: dcfs names are not qualified inside dcfs
index: style
index_order: 300
index_with: flat-namespaces
---

Code must not qualify a dcfs name inside `namespace dcfs`. A macro body must
qualify a dcfs name with `::dcfs::`.

<!-- background -->

The same holds for `bedrock` inside `namespace bedrock`.

**Inside `namespace dcfs`, names of `dcfs` are not qualified** (russ,
2026-10-10, on `dcfs::DcfsErrnoToStatus(...)` in `backing.cc`: "We're already
inside the dcfs namespace, so unless ambiguous, you should not name it").
`ErrnoToStatus(errno, "...")`, not `dcfs::ErrnoToStatus(...)`. The two
exceptions: a macro body, which expands anywhere and so qualifies fully
(`::dcfs::ErrnoToStatus`, as `status_macros.h` does), and a real ambiguity,
which is named in a comment at the call. Unqualified lookup inside `dcfs` finds
`dcfs::ErrnoToStatus` before `absl::ErrnoToStatus` regardless, so the qualifier
never did anything there. Mechanically:
`@bedrock//tools/style_matchers:dcfs_qualified_inside_dcfs.query` (25.21) finds
a `dcfs::` qualifier with no leading `::` inside `namespace dcfs` in `dcfs/`,
`bench/` and `tools/`, from the AST (it replaced the regex of
`//tools/repo_shape`, which guessed the namespace from brace depth; today 0
sites).
