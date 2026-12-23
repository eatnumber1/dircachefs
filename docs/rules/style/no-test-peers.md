---
id: rule-no-test-peers
kind: local
mechanized: [style_matcher:friend_of_testonly, repo_shape:no_testonly_friends]
audience: [author, style-review, correctness]
strength: rule
section: 8
order: 20
layout: bullet
title: No test peers
index: style
index_order: 710
index_with: no-test-only-things
---

No production class declares a `friend` of anything in a `testonly` namespace;
expose what a test or check reads as a feature of the class (a view, a fake).

<!-- background -->

**No test peers** (russ, 2026-10-09: "A test peer allows test code to
reach into the private internals of a class. Don't do that."): no
production class declares a `friend` of anything in a `testonly`
namespace, and a test never reaches a private member. What a check or a
test reads is a feature of the class: `DirCacheFS::bookkeeping()` hands
the invariant checks' hooks a `Bookkeeping` view
(`protocol_events.h`), and a test that needs a state the class never
reaches edits a copy (`FakeBookkeeping` (dcfs/testonly),
`InvariantChecker::TamperBookkeeping`).
`tools/style_matchers/friend_of_testonly.query` fails the build on such a
`friend` of a class, and `repo_shape:no_testonly_friends` on one of a class
template or a free function, by name.
