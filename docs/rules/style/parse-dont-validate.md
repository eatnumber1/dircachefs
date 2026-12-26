---
id: rule-parse-dont-validate
kind: local
mechanized: none
audience: [author, style-review]
strength: rule
section: 1.4
order: 25
layout: block
title: Parse, don't validate
index: style
index_order: 325
index_text: Parse, don't validate: raw input becomes a typed value at the boundary, through a factory that returns StatusOr, so the code inside never sees unchecked data (russ, 2026-10-24: "I like your fourth measure of parse, don't validate. Let's get that one in too.").
---

Code must convert external input into a typed value at the boundary. Code
inside the boundary must not read an external input.

<!-- background -->

Raw input becomes a typed value at the boundary. Input from outside the
program (FUSE request fields, `statx` results, SQL rows, paths and names,
flags, environment and command-line values) is converted once, by a
constructor or factory that rejects bad input and returns `absl::StatusOr<T>`.
The code inside the boundary takes only the typed value, so it never sees
unchecked data. This is `rule-types-over-comments` applied to inputs. russ,
2026-10-24: "I like your fourth measure of parse, don't validate. Let's get
that one in too."
