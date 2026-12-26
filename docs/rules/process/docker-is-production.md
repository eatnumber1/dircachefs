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
index_text: Docker on this machine is production: an agent uses only a container, image, volume or network that an agent made, never prunes and leaves the daemon alone (russ, 2026-10-06).
---

An agent must not use a foreign container. An agent must not change a foreign
Docker image, Docker volume or Docker network. An agent must not run a Docker
prune. An agent must not change the configuration of the Docker daemon.

<!-- background -->

A foreign container is one that no agent started, and a foreign image, volume or
network one that no agent made. A prune deletes what it finds unused, whoever
made it. russ, 2026-10-06; the
maintainer's `AGENTS.local.md`, which is not in the repository, has the
machine's particulars.
