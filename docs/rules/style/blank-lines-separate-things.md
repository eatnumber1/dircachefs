---
id: rule-blank-lines-separate-things
kind: local
mechanized: none
audience: [author, style-review]
strength: rule
section: 1.6a
order: 40
layout: bullet
title: Blank lines separate a function's things
index: style
index_order: 790
index_with: do-thing-handle-return
index_note: (russ, 2026-10-11)
---

A blank line must separate the blocks of a function. A blank line must not
separate a call and the error handling of the call.

<!-- background -->

**Blank lines separate the things a function does; error handling is
part of its thing** (russ, 2026-10-11): "use empty lines between
different 'things' that the function does (not error handling, that's
part of the 'thing'). If you have a hard time teasing out the things the
function does into logical blocks, you've maybe got them too coupled
together like in RaiseFileLimit today." A block is a call and its
handling; the next block starts after a blank line; a block with no
name that could be written above it as a one-line comment is a sign the
function's things are tangled, and a function whose blocks are many is
a function to split along those blank lines.
