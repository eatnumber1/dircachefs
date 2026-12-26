---
id: rule-comments-self-explanatory
kind: local
mechanized: none
audience: [author, style-review]
strength: rule
section: 1.9
order: 20
layout: bullet
title: Self-explanatory code first
index: style
index_order: 450
index_text: Comments say the non-obvious why, never the obvious what.
---

Code should express a precondition with a type instead of a comment. A
comment must not repeat a type or a name.

<!-- background -->

**Self-explanatory code first.** Express preconditions, valid states, and
argument order through the type system (`SourceIdentity` in dcfs/device_id.h,
`FileHandle` in dcfs/file_handle.h), RAII wrappers (`FileDescriptor` in
bedrock/fd.h), `static_assert`, and C++20 `requires` concepts. Zero comments
on obvious accessors, getters, setters, or standard operators (`operator==` on
`FileHandle` needs none). If a comment merely restates what the types, names,
or compiler checks say, delete the comment.
