---
id: rule-never-push
kind: local
mechanized: none
audience: [author, orchestrator]
strength: rule
purpose: Not stated.
who: [everyone]
applies_when: You are about to push, open a pull request, send mail or publish anything.
section: never-push
order: 10
layout: bullet
title: Only Integration pushes and publishes
index: process
index_order: 280
index_text: Only the Integration session pushes and publishes (russ, 2026-12-22); confirm destructive actions first.
---

Only Integration may push main. Only Integration may publish. Integration
must push main by fast-forward. Only Integration or a cloud thread may push a
branch. Integration must not push a branch by force. Integration must not push
a tag without the approval of russ. A cloud thread must not push the branch of
another session. A cloud thread must not open a pull request.

<!-- background -->

**Only the Integration session pushes and publishes** (russ, 2026-12-22, on
the older ban on all pushing: "that's a stale rule. Main can now push and
publish"). Main is the name that Integration had until russ renamed the role
on 2026-12-26. Workers and every other session on this machine do not push:
they hand Integration what is ready.

Integration pushes `main` to `origin` by fast-forward, never with force, and
no tag but a release's, on russ's word. It may push any other branch as well
(russ, 2026-12-26, asked whether it may push branches for cloud threads to
go on with: "yes, Integration can push any branch. amend the rule"; until
then it was `main` alone). It reads such a branch first, never pushes it
with force, and pushes to no other remote. It uses the repository's deploy
key, named on the command, so no configuration changes and russ's own pushes
keep his key:

```bash
GIT_SSH_COMMAND='ssh -i ~/.ssh/dcfs_deploy -o IdentitiesOnly=yes' \
    git push origin main
```

A cloud thread pushes too, but only branches of its own whose names begin
with `claude/`: never `main`, and it opens no pull request (russ, 2026-12-26,
asked "Let cloud threads push their own branches to GitHub?", chose "Yes,
branches only"). It has no lane to hand its work over in. Integration fetches
such a branch by its name into a lane; there it is reviewed, gated and landed
like any other. The repository is public, so what must not be in a push to
`main` must not be in such a branch either.

Nothing on GitHub enforces the limits (russ chose no ruleset, 2026-12-20), so
they hold only as this rule: before a push, Integration checks that
`origin/main` is an ancestor of `main`.
