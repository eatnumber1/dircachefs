---
id: rule-measure-dont-estimate
kind: local
mechanized: none
audience: [author, style-review, correctness, orchestrator]
strength: rule
section: 1.12
order: 25
layout: bullet
title: Measure, do not estimate
index: code
index_order: 265
index_text: Do not estimate what can be measured directly; before saying a thing has no meter, read the provider's documentation and try it (russ, 2026-11-01).
---

When a value has a meter, an agent must measure the value. An estimate must
cite the evidence that no meter exists.

<!-- background -->

**Do not estimate what can be measured directly** (russ, 2026-11-01, on
Cloudflare Workers AI: "I'd rather we add a quota measurement tool that
checks against Cloudflare, only estimating the spend if you can't measure
it. (We have a rule about not estimating that which can be measured
directly)"). A claim that something "has no meter" is checked against the
provider's documentation, and a test run, before anyone designs around it;
estimate only with recorded evidence that measuring is impossible, and say
so where the estimate is used. The rule above is the same principle for a
system with no documentation or source; this one covers the measurement
that exists but nobody has looked for (a usage API, a counter, a profile).
