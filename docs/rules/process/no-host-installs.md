---
id: rule-no-host-installs
kind: local
mechanized: none
audience: [author, orchestrator]
strength: rule
section: no-host-installs
order: 10
layout: block
title: Host installs
index: process
index_order: 755
index_text: Repository tooling is hermetic: every dependency, Python packages included, comes in through Bazel. One-off runs may use software already on the host, or software installed fully self-contained under ~/.cache/dcfs and deleted when the one-off ends; any other new host software needs russ's OK first (russ, 2026-10-24: "the repository needs to be hermetic (sans bazel dependencies). So if you need pip, it comes in via bazel"; "one-off runs of something is ok to use the host. But don't install new software without talking to me").
---

The repository must fetch each dependency through Bazel. An agent must not
install host software without the approval of russ. An agent may install
self-contained software in `~/.cache/dcfs` for a one-off run. After the one-off
run, the agent must delete the self-contained software.

<!-- background -->

The repository is hermetic. Its tooling takes every dependency through Bazel,
Python packages included (`rules_python` `pip.parse` from a hashed lock), so
no repository command needs software the build did not fetch. russ,
2026-10-24: "the repository needs to be hermetic (sans bazel dependencies).
So if you need pip, it comes in via bazel".

A one-off run, outside the build, may use software already on the host. russ,
2026-10-24: "one-off runs of something is ok to use the host. But don't
install new software without talking to me".

A one-off may also install software fully self-contained under
`~/.cache/dcfs` (a venv, an unpacked binary). russ, 2026-10-24: "fully
self-contained software installation in ~/.cache/dcfs for one-offs is
allowed". The install is deleted when the one-off ends, and the agent's report
says it was deleted. russ, 2026-10-24: "... but make sure to clean it up after
the one-off!"

Any other new host software needs russ's OK first: a system `pip install`, an
`apt` package, anything under `~/.local`, a global binary. Stop and ask
russ.
