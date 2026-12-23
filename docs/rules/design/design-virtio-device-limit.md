---
id: rule-design-virtio-device-limit
kind: local
mechanized: [//test/qemu:refusals_test_device_limit, //test/qemu:refusals_test_devices]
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

A guest has four virtio-mmio slots (a fifth collides with the RTC on IRQ 8 and
panics the kernel), so a test target needing a fifth device is refused: put
disks behind the virtio-scsi controller.

<!-- background -->

A guest has four usable virtio-mmio slots: a fifth device collides with the
RTC on IRQ 8 and the kernel panics with `genirq: Flags mismatch irq 8`, and
every target must leave one slot free for the coverage disk
(`test/qemu/coverage.bzl:coverage_args`). `qemu_test` and `qemu_cc_test`
count the devices of each call (`test/qemu/refusals.bzl:virtio_devices`) and
refuse a fifth (`device_refusal`) unless the target is on the shrink-only
list `test/qemu/device_limit.bzl`; put disks behind the virtio-scsi
controller instead.
