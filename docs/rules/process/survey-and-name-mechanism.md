---
id: rule-survey-and-name-mechanism
kind: local
mechanized: none
audience: [orchestrator]
strength: rule
section: survey-and-name-mechanism
order: 10
layout: bullet
title: Survey and name mechanism
index: process
index_order: 670
index_text: A new tool or check starts with a survey of prior art, and its brief and plan entry name the mechanism and why more authoritative options do not fit (russ, 2026-10-19: "If you want to come up with fewer rules that are more broad, that's ok too").
---

Before an author writes a new tool or a new check, the author must survey the
prior art. The brief of a new tool must name the mechanism and the reason for
the mechanism.

<!-- background -->

**A new tool or check starts with a survey of prior art** (russ,
2026-10-19: "If you want to come up with fewer rules that are more broad,
that's ok too"): native checks, upstream tools and the authoritative
model's own extension points. Its brief and plan entry name the chosen
mechanism and why the more authoritative options do not fit
([`rule-authoritative-model`](/docs/rules/style/authoritative-model.md)).
Reviewers check both; a sign of re-deriving the model sends the step back
to design, not to a patch.
