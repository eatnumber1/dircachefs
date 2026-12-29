---
id: rule-exhaustive-switches
kind: local
mechanized: style_matcher:switch_exhaustive
audience: [author, style-review]
strength: rule
section: 1.2
order: 225
layout: bullet
title: Switches over our enums are exhaustive; the rest have a default
index: style
index_order: 237
index_with: std-optional-string-view
---

A switch over a dcfs enum must name each enumerator. A switch over a dcfs
enum must not have a `default`. A switch over a foreign type must have a
`default`.

<!-- background -->

**A switch over an enum defined in our code names every enumerator and has no
`default`; every other switch has one** (russ, 2026-12-22: "I want all switches
of dcfs-defined types to be required to be exhaustive. All switches of
definitions from outside of dcfs (e.g. from Linux) require a default.").
`-Wswitch` (on, an error) refuses a missing enumerator once there is no
`default` to hide it. clang's own `-Wswitch-default`, `-Wswitch-enum` and
`-Wcovered-switch-default` cannot tell our enums from the others, so they stay
off and `@bedrock//tools/style_matchers:switch_exhaustive.query` says the rule.
A switch inside a macro of a library is not ours.
