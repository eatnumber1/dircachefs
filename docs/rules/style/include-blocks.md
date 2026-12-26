---
id: rule-include-blocks
kind: local
mechanized: //tools:format_test
audience: [author, style-review]
strength: rule
section: 1.1
order: 90
layout: bullet
title: Include blocks
index: style
index_order: 920
index_with: adl-hooks-hidden-friends
---

An include block must follow the order of clang-format.

<!-- background -->

Include blocks are what clang-format's Google style produces: own header,
C headers, C++ headers, then every other header in one sorted block
(`"absl/..."`, `"dcfs/..."`, `"fuse_lowlevel.h"`).
