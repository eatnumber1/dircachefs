---
id: rule-no-backcompat
kind: local
mechanized: none
audience: [author, correctness]
strength: rule
section: no-backcompat
order: 10
layout: bullet
title: No backcompat
index: code
index_order: 80
index_text: No backward compatibility until the first deployment (russ, 2026-10-10/11: "we've never shipped dcfs").
---

Before the first deployment, code must not contain a shim for an old option,
an old format or an old behaviour. When a commit changes the schema of the
database, the commit must add a schema step.

<!-- background -->

**No backward compatibility until the first deployment** (russ, several
times, 2026-10-10/11: "we've never shipped dcfs", "we haven't shipped. No
need for back-compat"): a removed option, format or behaviour is simply
gone, with no shim, deprecation message, migration or test of the old
spelling. Not so the cache database's schema from v0.3 on (russ,
2026-12-24, asked whether updates should keep the cache: "Yes after
v0.3"): a change of it after that release raises `kSchemaVersion` and adds
a step from the version before (`kSchemaSteps`, `dcfs/migrate.h`);
`//dcfs:schema_steps_test` fails without one. A cache from before v0.3
starts fresh. For part of 2026-12-25 an update was to delete the cache; russ
took that back the same day, as
[losing the cache has to be rare](/docs/rules/design/pay-on-the-rare-day.md).
