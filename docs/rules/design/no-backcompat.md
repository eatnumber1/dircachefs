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

**No backward compatibility until the first deployment** (russ, several
times, 2026-10-10/11: "we've never shipped dcfs", "we haven't shipped. No
need for back-compat"): a removed option, format or behaviour is simply
gone, with no shim, deprecation message, migration or test of the old
spelling. That includes the cache database schema: a schema change before
the first deployment bumps the version and starts fresh, no migration
(russ, 2026-10-11: "I don't own trial databases. I don't care about
migration until we ship ... back-compat is *irrelevant* right now"). The
migration machinery (`migrate.cc`) stays in place for the day it matters
and stays tested (russ: "The migration machinery should still be
tested though"): `migrate_test.cc` (18 cases today) keeps exercising it
against synthetic older-schema databases built by the test, and keeps
passing under the coverage gate; what pre-ship schema changes skip is
writing a migration for the real previous version, not the tests of the
mechanism.
