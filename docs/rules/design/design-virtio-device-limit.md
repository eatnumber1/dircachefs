---
id: rule-design-virtio-device-limit
kind: local
mechanized: none
audience: [author]
strength: rule
section: design-virtio-device-limit
order: 10
layout: block
title: A guest has four virtio devices
index: tests
index_order: 41
index_with: tests-in-qemu
---

A guest must not have a fifth virtio device.

<!-- background -->

A guest has four usable virtio-mmio slots: a fifth device collides with the
RTC on IRQ 8 and the kernel panics with `genirq: Flags mismatch irq 8`, and
every target must leave one slot free for the coverage disk
(`@bedrock//test/qemu:coverage.bzl`). `qemu_test` and `qemu_cc_test`
count the devices of each call (`virtio_devices` of its `refusals.bzl`) and
refuse a fifth (`device_refusal`) unless the target is on the shrink-only
list `@bedrock//test/qemu:device_limit.bzl`; put disks behind the virtio-scsi
controller instead.
