---
id: rule-docker-is-production
kind: local
mechanized: none
audience: [author, orchestrator]
strength: rule
purpose: The machine runs russ's own services in Docker (russ, 2026-10-06).
who: [everyone]
applies_when: You are about to run a Docker command.
section: docker-is-production
order: 10
layout: bullet
title: Docker is production
index: process
index_order: 295
index_text: Docker on this machine is production: an agent uses only a container that an agent started (russ, 2026-10-06).
---

An agent must not use a foreign container.

<!-- background -->

A foreign container is one that no agent started. russ, 2026-10-06; the
maintainer's `AGENTS.local.md`, which is not in the repository, has the
machine's particulars.
