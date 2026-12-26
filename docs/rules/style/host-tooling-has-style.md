---
id: rule-host-tooling-has-style
kind: local
mechanized: none
audience: [author, style-review]
strength: rule
section: 5
order: 50
layout: bullet
title: Host tooling has a style
index: style
index_order: 630
index_text: Host tooling has a style and is reviewed (russ, 2026-10-17: "I want *some* style. I just don't care what it is."); Python follows Google's guide.
---

Host tooling must follow the Google style guide of the language. When the
Google style guide lacks an answer, the reviewer must decide a style question
on host tooling. When the Google style guide lacks an answer on C++, russ
must decide the style question.

<!-- background -->

**Host tooling has a style, and it is reviewed; where the guides are
silent, the reviewer decides instead of asking russ** (`tools/`,
`.github/ci`, the harness scripts). russ, 2026-10-17: "I don't care at
all about pure style questions in host tooling", and, correcting a
reading of that as "no style": "Just because I don't care about style in
tools doesn't mean you shouldn't. I want *some* style. I just don't care
what it is. That's why I adopted the Google shell style guide!" So the
Google Python and Shell guides and this section apply to host tools as
to everything else, and reviewers check them. A question the guides do
not settle is decided by the reviewer, consistently with the code around
it, and recorded here if it will recur; it is not put to russ. The
exception is C++ in tools, tests and harnesses: russ, 2026-10-17, "I
don't care about style in tools *except* for C++. Because C++ style
applies to our entire C++ codebase, if there's a style question it might
benefit our prod code too!" A C++ style question the guides leave open
goes to russ wherever the code lives.
Correctness rules apply as always: a Claude Code hook always exits 0,
for instance, since exit 2 blocks a prompt or a Stop (the hooks reference,
https://code.claude.com/docs/en/hooks, "Exit code 2 behavior"), but for
an `asyncRewake` hook's exit 2, which is how it wakes the session ("Run
hooks in the background").
