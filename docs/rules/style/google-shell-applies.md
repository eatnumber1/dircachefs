---
id: rule-google-shell-applies
kind: local
mechanized: none
audience: [author, style-review]
strength: rule
section: 4
order: 20
layout: block
title: Google's shell guide applies
index: style
index_order: 830
index_text: Shell, split out of larger rules:
index_note: (russ, 2026-10-17)
---

A script must follow the Google shell style guide. `shfmt -i 2 -ci -bn` must
format each script.

<!-- background -->

Google's shell guide applies: bash, 2-space indent (no tabs), `[[ ]]`,
`local`, `lower_snake` functions, `UPPER_SNAKE` constants, a file header
comment, `$(...)`, quoted expansions, and a `main` function in a script that
defines any other function. shfmt enforces the layout:
`shfmt -i 2 -ci -bn` (2 spaces, indented `case` alternatives, a pipe or
`&&` that wraps starts the next line, as the guide's pipeline and `case`
sections show; check the flags against the guide's examples when 7.6 pins
shfmt), run by `//tools:format_test`; shellcheck is pinned in the same step
(7.6). The two-space indent applies to guest scripts too, with no "match the
file" exception (russ, 2026-10-17: "the Google Shell Style Guide says two
spaces."). A tab-indented file is converted, in one commit, by
`shfmt -i 2` in 7.6b. Our additions and narrowings:
