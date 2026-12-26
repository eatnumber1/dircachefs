---
id: rule-bazel-target-names
kind: local
mechanized: none
audience: [author, style-review]
strength: rule
section: 3
order: 30
layout: bullet
title: Bazel target names
index: style
index_order: 990
index_with: adl-hooks-hidden-friends
---

The name of a Bazel target must use snake case. The name of a matrix test
must name the filesystem. A BUILD file must load each build rule. A test-only
library must carry `testonly`.

<!-- background -->

Targets are `snake_case` after the file stem (`metadata_cache`,
`metadata_cache_test`); a matrix test generates `<name>_ext4`, `_xfs`,
`_btrfs`. Load rules explicitly (`dcfs/BUILD.bazel:1-3`). `testonly = 1`
on test-only libraries.
