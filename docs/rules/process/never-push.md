---
id: rule-never-push
kind: local
mechanized: none
audience: [author, orchestrator]
strength: rule
purpose: Not stated for the ban; Main's exception is there because each push runs CI's sanitizer and coverage jobs.
who: [everyone]
applies_when: You are about to push, open a pull request, send mail or publish anything.
section: never-push
order: 10
layout: bullet
title: Never push
index: process
index_order: 280
index_text: Never push, open pull requests, publish or send anything outside the repository (russ, 2026-10-05), except Main's fast-forward push of main to origin (russ, 2026-12-20); confirm destructive actions first.
---

Never push, open pull requests or send email; russ does that, with one
standing exception: the Main session pushes `main` to `origin`, by
fast-forward only, never with force, and never another branch, a tag or
another remote (russ, 2026-12-20, asked "fast-forward pushes of main to
origin only, never force, never other branches or tags. Do you want
that?", answered "Yes I agree"). Every push runs CI's sanitizer and
coverage jobs on the pushed commit, which is why the exception exists.
Workers, Product and Mechanization never push.

Main pushes with the repository's deploy key, named on the command, so
no configuration changes and russ's own pushes keep his key:

```bash
GIT_SSH_COMMAND='ssh -i ~/.ssh/dcfs_deploy -o IdentitiesOnly=yes' \
    git push origin main
```

Nothing on GitHub enforces the limits (russ chose no ruleset,
2026-12-20), so they hold only as this rule: before a push, Main checks
that `origin/main` is an ancestor of `main`.
