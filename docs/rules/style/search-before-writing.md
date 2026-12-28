---
id: rule-search-before-writing
kind: local
mechanized: none
audience: [author, style-review]
strength: rule
purpose: russ, 2026-10-24: "let's generate a catalogue of helpers".
who: [everyone]
applies_when: You are about to write a function, type or macro that others may use.
section: 7
order: 11
layout: bullet
title: Search before you write a helper
index: code
index_order: 309
index_text: Before you write a function, type or macro for others to use, search `//tools/helpers` for the one that is there.
---

Before an author adds a helper, the author must search the helper catalogue.

<!-- background -->

A helper is a function, type or macro that a header gives to others. The
catalogue has those of dcfs, of its tests and tools, and of the libraries in
bedrock, fusewire and groundrules, each with its signature and the target to
depend on:

    tools/bazel build --remote_download_outputs=toplevel //tools/helpers
    bazel-bin/tools/helpers/helpers search "run a program and get its output"

([tools/helpers/README.md](/tools/helpers/README.md)). For strings, containers,
functions and status, look in `docs/abseil-utilities.md` too: Abseil's helpers
are not in the catalogue. No program can tell that a search was not made; what
finds the copies afterwards is `//tools/dedup:similar_functions_all`.

Why: russ, 2026-10-24: "let's generate a catalogue of helpers. I guess the
embedding can help to do the selection of helpers to put in a coding agent's
context? Remember we're trying to save on tokens too!" A search costs less than
the catalogue in every agent's context.
