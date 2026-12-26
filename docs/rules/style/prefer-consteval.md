---
id: rule-prefer-consteval
kind: overrides
mechanized: none
audience: [author, style-review]
strength: rule
section: 1.1
order: 120
layout: bullet
title: Prefer consteval or constexpr
index: style
index_order: 100
index_text: Prefer `consteval`, or `constexpr`, whenever feasible, so bugs are emitted at compile time instead of needing a test; overrides Google's "avoid complexifying function definitions" only where the design is not distorted (russ, 2026-10-19).
---

When a function fits `consteval`, the function should be `consteval`. An
author must not distort a design for `constexpr`.

<!-- background -->

**Prefer `consteval`, or `constexpr` where the function must also run at
runtime, whenever feasible** (russ, 2026-10-19: "consteval (or constexpr)
is preferred when feasible, as that moves bugs that must be tested for to
being deterministically emitted at compile time."). A bug a test would
have to catch is instead a compile error, every time. It enables
`static_assert` tests of `constexpr` code and `consteval` constructors
that reject a bad constant (the cases under
[types over comments](/docs/rules/style/types-over-comments.md)). Google's C++ guide
says to "avoid complexifying function definitions to enable their use
with `constexpr`"; this rule overrides that where the function can be
made constant-evaluable without distorting the design: the same
straightforward code, no contortions to satisfy the evaluator, no
weakening of an interface. Where only a contortion would do, leave the
function runtime and test it. Google's ban on using `constexpr` or
`consteval` to force inlining stands. See also
[move logic to compile time](/docs/rules/style/compile-time-logic.md).
