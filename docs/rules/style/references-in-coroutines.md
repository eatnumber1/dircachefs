---
id: rule-references-in-coroutines
kind: local
mechanized: style_matcher:coroutine_reference
audience: [author, style-review]
strength: rule
section: 1.5
order: 70
layout: block
title: References in coroutines
index: code
index_order: 1100
index_text: A coroutine that takes a reference returns a lifetime-bound type.
---

When a coroutine takes a reference, the return type must be lifetime-bound.

<!-- background -->

Code must not store a lifetime-bound coroutine in a class, in a static variable
or on the heap.

**A reference is fine where the caller waits.** The C++ Core Guidelines (CP.53)
refuse every reference parameter of a coroutine, because most coroutines can go
on after their caller has, and then the reference is to something gone.
clang-tidy's `cppcoreguidelines-avoid-reference-coroutine-parameters` does the
same and does not look at what the coroutine returns.

ringwork's `co::Co` cannot be moved, so it is awaited in the expression that
calls it, and `co::Generator` stays in the variable that the call made. Both
have Clang's attribute `coro_lifetimebound`, with which the compiler refuses to
keep one that was given a temporary. russ chose on 2026-12-27 to let such
coroutines take references, and to go on refusing the others. A type says that
it is one by that attribute, and not by its name.

What the compiler does not see is a coroutine that is kept in a class, in a
static, thread-local or global variable, or on the heap, so the matcher
`@bedrock//tools/style_matchers:coroutine_reference.query` reports that too.
Neither sees an array of coroutines there, or a `co::Request` in a class: what
its coroutine refers to must be declared before it there, or live longer.
