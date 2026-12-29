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
title: Who pushes and publishes
index: process
index_order: 280
index_text: Only the merge queue moves main; every agent pushes its own branches and opens pull requests; any agent publishes a release once russ approves it; confirm destructive actions first.
---

Only the merge queue may move main. An agent must not push main by force. An
agent may push a branch. An agent must not push the branch of another session.
An agent may open a pull request. An agent may publish a release only with the
approval of russ. An agent must not push a tag without the approval of russ.

<!-- background -->

**Nobody pushes `main`: the merge queue moves it** ([how a range
is submitted](/docs/rules/process/landing.md)). russ approved this rule and
that one on 2026-12-26: to "Approve these landing rules for when Mergify is on?", russ
chose "Approve as written", and then opened pushing, pull requests and the
queue to every agent (below). Until then Integration pushed `main` by
fast-forward (russ, 2026-12-22: "that's a stale rule. Main can now push and
publish"; Main was Integration's name then).

A ruleset on GitHub enforces it: it lets through only the queue, and only what
passed the check `//:presubmit` (`docs/ci.md`, "The presubmit"). russ had
chosen no ruleset on 2026-12-20, when nothing but Integration moved `main`; the queue
needs one, which russ adds when turning the queue on. Nothing on GitHub
checks that a reviewer accepted a pull request before it was queued, since
every agent writes there as russ: that holds only as a rule.

Every agent, on russ's machine or in the cloud, pushes its own branches, by
force too, and opens the pull requests for them (russ, 2026-12-26, on a draft
that kept this to Integration and the cloud threads: "I don't think we have to
restrict it to integration or a cloud thread. Local ones can too"; "Nobody may
push main by force. Other branches are ok"; "anyone can open a PR"). A cloud
thread's branches begin with `claude/`.

The branch of another session is not yours to push, since a push there can
drop that session's commits; to go on with its work, start a branch of your
own from it. Integration is no exception (russ, 2026-12-26: "a session may
push its own branch. Why would Integration need to push it?"). Nobody pushes
to another remote. A push from russ's machine uses the repository's deploy
key, named on the command, so no configuration changes and russ's own pushes
keep russ's key:

```bash
GIT_SSH_COMMAND='ssh -i ~/.ssh/dcfs_deploy -o IdentitiesOnly=yes' \
    git push origin BRANCH
```

The repository is public, so what must not be on `main` must not be in a
branch or a pull request either. Any agent may publish a release once russ
has approved that release, which covers its tag (russ, 2026-12-29: "ok", and
"ok to your suggestion"; until then only Integration published a release).
No tag is pushed but a release's, on russ's word. To publish a release is to
push its tag and put its files on GitHub's releases page.
